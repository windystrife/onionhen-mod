/* Copyright (C) 2026 OnionHEN Mod contributors — GPL-3.0-or-later.
 *
 * Internal 3D render-resolution probe (RENDER overlay field).
 *
 * The daemon reads, read-only, the command buffers the running title submits —
 * the same dwords the GPU command processor consumes — and recovers the 3D
 * render extent before any upscale from the viewport-scale and screen-scissor
 * registers in effect at each draw (the figure Digital Foundry counts by eye).
 * It issues no ioctl and never writes the game process.
 *
 * Where the submitted buffers are found (libSceAgcDriver, FW 10.40):
 *  - The driver maps a 2 MiB direct-memory block at the fixed VA 0xFE0000000
 *    (its global +0x10) and carves two command rings out of it: ring 0 at
 *    +0x8000 and ring 1 at +0x21000, 0x19000 bytes each (layout table at
 *    .rodata 0x101c0; ring structs {ptr, size, ...} at .bss 0x22a70 / 0x22a98).
 *  - Each submit (sceAgcDriverSubmitDcb → SubmitCommandBuffer → default
 *    backend 0x10a0 → 0x13e0 for graphics) turns the DCB descriptor
 *    {va, size_dw} into an INDIRECT_BUFFER packet {0xC0023F00, va_lo, va_hi16,
 *    size20} built on the stack and handed to the kernel by ioctl 0xC0108102.
 *    12-02b hardware log: no IB packet anywhere in the 4 MiB fixed window; the
 *    +0x8000 / +0x21000 areas are register-shadow memory that the preamble at
 *    +0x800 loads with LOAD_CONFIG_REG / LOAD_UCONFIG_REG. Only compute queues
 *    (ids 0x20..0x57) keep user-memory rings.
 * So graphics DCB addresses are not readable from user memory. The ring scan
 * below stays as a cheap check; the discovery dumps look for render-extent
 * state in the window. The fixed-VA ring 0xFE03B72EC that the FPS path reads
 * only holds per-submit counters, not DCB addresses (12-02 log).
 *
 * Until it picks a mode, the probe logs ring statistics, the driver's own ring
 * structs, a survey of the fixed-VA block and the PM4 opcode histogram
 * ("render-probe:" lines), so the next build can be calibrated from the log.
 */
#include "daemon_render_res.hpp"

#include <onion/log.h>
#include <onion/pm4_scan.hpp>
#include <onion/proc_dmap.h>

#include <ps5/kernel.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <unistd.h>
#include <vector>

namespace onion::daemon::render_res {
namespace {

/* ---- libSceAgcDriver layout (FW 10.40 sprx) ------------------------------ */
constexpr uint64_t kAgcBlockVa = 0xFE0000000ULL;
constexpr uint32_t kAgcRingBytes = 0x19000u;
constexpr uint64_t kAgcRingVa[2] = {kAgcBlockVa + 0x8000u,
                                    kAgcBlockVa + 0x21000u};
/* .bss offsets from the module base: global block and the two ring structs. */
constexpr uint64_t kDrvGlobalOff = 0x22908u;
constexpr uint64_t kDrvRingStructOff[2] = {0x22a70u, 0x22a98u};
constexpr uint32_t kMaxRingBytes = 0x80000u;

/* Survey window for the calibration log: the driver block and the next 2 MiB
 * (the FPS ring 0xFE03B72EC lives there), in 64 KiB blocks. */
constexpr uint64_t kSurveyVa = kAgcBlockVa;
constexpr uint32_t kSurveyBytes = 0x400000u;
constexpr uint32_t kSurveyBlock = 0x10000u;

/* ---- walk budget --------------------------------------------------------- */
constexpr uint32_t kScanCapDwords = 384u * 1024u; /* ~1.5 MiB per probe */
constexpr uint32_t kPerRootCapDwords = 96u * 1024u;
constexpr size_t kMaxIbsPerRing = 4096;
constexpr size_t kMaxRoots = 24;
constexpr uint32_t kPageSize = 0x1000u;

/* ---- diagnostics --------------------------------------------------------- */
constexpr int kDiagMaxLogs = 4;
constexpr int kDiagIbs = 4;
constexpr int kPickLogMax = 12;
constexpr uint64_t kNsPerSec = 1000000000ull;
constexpr uint64_t kDiagFirstNs = 15ull * kNsPerSec; /* let the title boot */
constexpr uint64_t kDiagGapNs = 20ull * kNsPerSec;

/* Discovery dumps (12-02b): graphics IBs never touch user memory (they go to
 * the kernel by ioctl 0xC0108102), and the "rings" at +0x8000/+0x21000 are the
 * register-shadow areas the preamble at +0x800 LOADs from. Dump the window in
 * gameplay and look for state that encodes the render extent. */
constexpr uint64_t kDumpFirstNs = 90ull * kNsPerSec;
constexpr uint64_t kDumpGapNs = 60ull * kNsPerSec;
constexpr int kDumpMax = 2;
constexpr uint32_t kHitLogMax = 24;

struct RingSnap {
  uint64_t va = 0;
  uint32_t bytes = 0;
  std::vector<uint32_t> cur;
  std::vector<uint32_t> prev;
  bool have_prev = false;
  /* last probe's statistics (for the log) */
  uint32_t pages_ok = 0;
  uint32_t nonzero = 0;
  uint32_t changed = 0;
  uint32_t chg_first = 0;
  uint32_t chg_last = 0;
  std::vector<pm4::IbRef> ibs;
  uint32_t fresh_ibs = 0;
};

struct State {
  pid_t pid = -1;
  uint64_t first_ns = 0;
  uint64_t next_diag_ns = 0;
  int diag_logs = 0;
  int pick_logs = 0;
  uint16_t last_w = 0, last_h = 0;
  bool drv_logged = false;
  int dumps = 0;
  uint64_t drv_base = 0;
  uint64_t drv_next_try_ns = 0;
  RingSnap ring[2];
};

State g_st;

uint64_t mono_ns() {
  timespec ts{};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<uint64_t>(ts.tv_sec) * kNsPerSec +
         static_cast<uint64_t>(ts.tv_nsec);
}

/* Copies dwords out of the game process one page at a time (every copy stays
 * inside a page, so each translation's physical run is always contiguous). */
struct DmapReader {
  onion_proc_dmap_ctx *ctx;

  bool operator()(uint64_t va, uint32_t *out, uint32_t n) const {
    auto *dst = reinterpret_cast<uint8_t *>(out);
    size_t remaining = static_cast<size_t>(n) * 4u;
    while (remaining > 0) {
      uint64_t phys = 0;
      if (onion_proc_translate(ctx, va, &phys, nullptr) != 0)
        return false;
      size_t run = kPageSize - static_cast<size_t>(va & (kPageSize - 1));
      if (run > remaining)
        run = remaining;
      if (onion_proc_copyout_phys(ctx, phys, dst, run) != 0)
        return false;
      dst += run;
      va += run;
      remaining -= run;
    }
    return true;
  }
};

/* Reads [va, va+bytes) page by page into out (zero-filled where a page cannot
 * be read); returns the number of readable pages. */
uint32_t read_pages(const DmapReader &rdr, uint64_t va, uint32_t bytes,
                    uint32_t *out) {
  uint32_t ok = 0;
  const uint32_t per = kPageSize / 4u;
  for (uint32_t off = 0; off < bytes; off += kPageSize) {
    uint32_t *dst = out + off / 4u;
    if (rdr(va + off, dst, per))
      ++ok;
    else
      std::memset(dst, 0, kPageSize);
  }
  return ok;
}

/* Driver module base in the game process (0 if not loaded). */
uint64_t driver_base(pid_t pid) {
  uint32_t handle = 0;
  if (kernel_dynlib_handle(pid, "libSceAgcDriver.sprx", &handle) != 0 ||
      handle == 0)
    return 0;
  const intptr_t base = kernel_dynlib_mapbase_addr(pid, handle);
  return base > 0 ? static_cast<uint64_t>(base) : 0;
}

/* Ring VA/size from the driver's ring struct when it reads back sane (inside
 * the fixed block, plausible size); the FW 10.40 constants otherwise. */
void resolve_rings(const DmapReader &rdr, uint64_t base) {
  for (int r = 0; r < 2; ++r) {
    uint64_t va = kAgcRingVa[r];
    uint32_t bytes = kAgcRingBytes;
    if (base != 0) {
      uint32_t s[4] = {};
      if (rdr(base + kDrvRingStructOff[r], s, 4)) {
        const uint64_t p = (static_cast<uint64_t>(s[1]) << 32) | s[0];
        const uint32_t sz = s[2];
        if (p >= kAgcBlockVa && p < kAgcBlockVa + kSurveyBytes &&
            (p & (kPageSize - 1)) == 0 && sz >= kPageSize &&
            sz <= kMaxRingBytes && (sz & (kPageSize - 1)) == 0) {
          va = p;
          bytes = sz;
        }
      }
    }
    RingSnap &rs = g_st.ring[r];
    if (rs.va != va || rs.bytes != bytes) {
      rs.va = va;
      rs.bytes = bytes;
      rs.cur.assign(bytes / 4u, 0u);
      rs.prev.assign(bytes / 4u, 0u);
      rs.have_prev = false;
    }
  }
}

/* Snapshot one ring and collect its INDIRECT_BUFFER packets, newest first:
 * packets overlapping dwords that changed since the last snapshot come first
 * (ordered back from the end of the changed span), then the rest. */
void snapshot_ring(const DmapReader &rdr, RingSnap &rs) {
  const uint32_t n = rs.bytes / 4u;
  rs.pages_ok = read_pages(rdr, rs.va, rs.bytes, rs.cur.data());
  rs.nonzero = 0;
  rs.changed = 0;
  rs.chg_first = 0;
  rs.chg_last = 0;
  for (uint32_t i = 0; i < n; ++i) {
    if (rs.cur[i] != 0)
      ++rs.nonzero;
    if (rs.have_prev && rs.cur[i] != rs.prev[i]) {
      if (rs.changed == 0)
        rs.chg_first = i;
      rs.chg_last = i;
      ++rs.changed;
    }
  }

  std::vector<pm4::IbRef> all;
  pm4::find_ibs(rs.cur.data(), n, all, kMaxIbsPerRing);

  auto is_fresh = [&](const pm4::IbRef &r) {
    if (!rs.have_prev || rs.changed == 0)
      return false;
    for (uint32_t k = 0; k < 4 && r.pos + k < n; ++k)
      if (rs.cur[r.pos + k] != rs.prev[r.pos + k])
        return true;
    return false;
  };
  /* Changed dwords may wrap around the ring end; "newest" is the last fresh
   * packet before the first unchanged gap after the write cursor. Without a
   * wptr, approximate by distance back from chg_last (mod ring size). */
  std::vector<pm4::IbRef> fresh, stale;
  for (const auto &r : all)
    (is_fresh(r) ? fresh : stale).push_back(r);
  const uint32_t anchor = rs.chg_last;
  std::sort(fresh.begin(), fresh.end(),
            [&](const pm4::IbRef &a, const pm4::IbRef &b) {
              const uint32_t da = (anchor + n - a.pos) % n;
              const uint32_t db = (anchor + n - b.pos) % n;
              return da < db;
            });
  std::sort(stale.begin(), stale.end(),
            [](const pm4::IbRef &a, const pm4::IbRef &b) {
              return a.pos > b.pos;
            });
  rs.fresh_ibs = static_cast<uint32_t>(fresh.size());
  rs.ibs = std::move(fresh);
  rs.ibs.insert(rs.ibs.end(), stale.begin(), stale.end());

  rs.prev.swap(rs.cur);
  rs.have_prev = true;
}

void log_driver(const DmapReader &rdr, uint64_t base) {
  if (base == 0) {
    LOG_INFO("render-probe: libSceAgcDriver.sprx not found in title");
    return;
  }
  uint32_t g[0x48] = {}; /* global +0x00..+0x120 */
  const bool g_ok = rdr(base + kDrvGlobalOff, g, 0x48);
  uint64_t seq = 0;
  const bool seq_ok =
      rdr(base + kDrvGlobalOff + 0x1b8, reinterpret_cast<uint32_t *>(&seq), 2);
  LOG_INFO("render-probe: agcdrv base=0x%llx global_ok=%d fd=%u mode=%u "
           "block=0x%08x%08x backend=%u hooks=%u seq_ok=%d seq=%llu",
           static_cast<unsigned long long>(base), g_ok ? 1 : 0, g[1], g[2],
           g[5], g[4], g[0x11c / 4], g[0x118 / 4], seq_ok ? 1 : 0,
           static_cast<unsigned long long>(seq));
  for (int r = 0; r < 2; ++r) {
    uint32_t s[10] = {};
    if (rdr(base + kDrvRingStructOff[r], s, 10))
      LOG_INFO("render-probe: agcdrv ring%d struct %08x %08x %08x %08x %08x "
               "%08x %08x %08x %08x %08x",
               r, s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7], s[8], s[9]);
    else
      LOG_INFO("render-probe: agcdrv ring%d struct unreadable", r);
  }
  /* Block header pages and the two small regions after the rings (rptr/wptr
   * candidates): first 8 dwords each. */
  const uint64_t heads[] = {kAgcBlockVa, kAgcBlockVa + 0x400, kAgcBlockVa + 0x800,
                            kAgcBlockVa + 0x3a000, kAgcBlockVa + 0x3a200};
  for (uint64_t va : heads) {
    uint32_t d[8] = {};
    if (rdr(va, d, 8))
      LOG_INFO("render-probe: blk 0x%llx: %08x %08x %08x %08x %08x %08x %08x "
               "%08x",
               static_cast<unsigned long long>(va), d[0], d[1], d[2], d[3],
               d[4], d[5], d[6], d[7]);
    else
      LOG_INFO("render-probe: blk 0x%llx: unreadable",
               static_cast<unsigned long long>(va));
  }
}

/* Which 64 KiB blocks of the fixed-VA window are mapped, and which hold
 * INDIRECT_BUFFER packets (only those are listed). */
void log_survey(const DmapReader &rdr) {
  std::vector<uint32_t> blk(kSurveyBlock / 4u);
  uint32_t pages_total = 0, blocks_mapped = 0, listed = 0;
  for (uint32_t off = 0; off < kSurveyBytes; off += kSurveyBlock) {
    const uint32_t ok =
        read_pages(rdr, kSurveyVa + off, kSurveyBlock, blk.data());
    pages_total += ok;
    if (ok == 0)
      continue;
    ++blocks_mapped;
    uint32_t nz = 0;
    for (uint32_t v : blk)
      nz += v != 0;
    std::vector<pm4::IbRef> ibs;
    pm4::find_ibs(blk.data(), static_cast<uint32_t>(blk.size()), ibs, 512);
    if (!ibs.empty() && listed < 16) {
      ++listed;
      LOG_INFO("render-probe: survey 0x%llx pages=%u nz=%u ib=%u first=+0x%x "
               "va=0x%llx size=%u",
               static_cast<unsigned long long>(kSurveyVa + off), ok, nz,
               static_cast<unsigned>(ibs.size()), ibs.front().pos * 4u,
               static_cast<unsigned long long>(ibs.front().va),
               ibs.front().size);
    }
  }
  LOG_INFO("render-probe: survey 0x%llx+0x%x mapped_blocks=%u pages=%u "
           "ib_blocks=%u",
           static_cast<unsigned long long>(kSurveyVa), kSurveyBytes,
           blocks_mapped, pages_total, listed);
}

/* w:h within 2 % of 16:9. */
bool ratio_16x9(uint32_t w, uint32_t h) {
  const int64_t a = static_cast<int64_t>(w) * 9;
  const int64_t b = static_cast<int64_t>(h) * 16;
  const int64_t d = a > b ? a - b : b - a;
  return d * 50 <= b;
}

float as_f32(uint32_t v) {
  float f;
  std::memcpy(&f, &v, sizeof(f));
  return f;
}

/* Writes the fixed-VA window to /data/OnionHEN/rdump-<idx>.bin (unmapped pages
 * zero-filled) and logs dwords that look like a screen-scissor BR (h<<16 | w)
 * or a viewport XSCALE/YSCALE pair (w/2 at +0, ±h/2 at +8) of a 16:9 extent. */
void dump_window(const DmapReader &rdr, int idx) {
  char path[64];
  std::snprintf(path, sizeof(path), "/data/OnionHEN/rdump-%d.bin", idx);
  const int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  std::vector<uint32_t> blk(kSurveyBlock / 4u);
  const uint32_t n = static_cast<uint32_t>(blk.size());
  uint32_t pages = 0, sc_hits = 0, vp_hits = 0, sc_logged = 0, vp_logged = 0;
  bool write_ok = fd >= 0;
  for (uint32_t off = 0; off < kSurveyBytes; off += kSurveyBlock) {
    const uint32_t ok = read_pages(rdr, kSurveyVa + off, kSurveyBlock, blk.data());
    pages += ok;
    if (write_ok) {
      const auto *p = reinterpret_cast<const uint8_t *>(blk.data());
      size_t left = kSurveyBlock;
      while (left > 0) {
        const ssize_t w = write(fd, p, left);
        if (w <= 0) {
          write_ok = false;
          break;
        }
        p += w;
        left -= static_cast<size_t>(w);
      }
    }
    if (ok == 0)
      continue;
    for (uint32_t i = 0; i < n; ++i) {
      const uint32_t v = blk[i];
      if (v == 0)
        continue;
      const uint64_t va = kSurveyVa + off + i * 4u;
      const uint32_t sw = v & 0xFFFFu, sh = v >> 16;
      if (sw >= 640 && sw <= 3840 && sh >= 360 && sh <= 2160 &&
          ratio_16x9(sw, sh)) {
        ++sc_hits;
        if (sc_logged < kHitLogMax) {
          ++sc_logged;
          LOG_INFO("render-probe:   scissor-like 0x%llx = %08x (%ux%u)",
                   static_cast<unsigned long long>(va), v, sw, sh);
        }
      }
      if (i + 2 < n) {
        const float fx = as_f32(v);
        float fy = as_f32(blk[i + 2]);
        if (fy < 0.f)
          fy = -fy;
        if (fx >= 320.f && fx <= 1920.f && fy >= 180.f && fy <= 1080.f) {
          const uint32_t vw = static_cast<uint32_t>(2.f * fx + 0.5f);
          const uint32_t vh = static_cast<uint32_t>(2.f * fy + 0.5f);
          if (ratio_16x9(vw, vh)) {
            ++vp_hits;
            if (vp_logged < kHitLogMax) {
              ++vp_logged;
              LOG_INFO("render-probe:   viewport-like 0x%llx = %08x .. %08x "
                       "(%ux%u)",
                       static_cast<unsigned long long>(va), v, blk[i + 2], vw,
                       vh);
            }
          }
        }
      }
    }
  }
  if (fd >= 0)
    close(fd);
  LOG_INFO("render-probe: dump%d %s write=%d pages=%u scissor_like=%u "
           "viewport_like=%u",
           idx, path, write_ok ? 1 : 0, pages, sc_hits, vp_hits);
}

void log_hist(const pm4::ScanResult &res) {
  struct Op {
    uint32_t op, n;
  };
  Op top[10] = {};
  for (uint32_t op = 0; op < 256; ++op) {
    const uint32_t n = res.op_hist[op];
    if (n == 0)
      continue;
    for (int k = 0; k < 10; ++k) {
      if (n > top[k].n) {
        for (int j = 9; j > k; --j)
          top[j] = top[j - 1];
        top[k] = Op{op, n};
        break;
      }
    }
  }
  LOG_INFO("render-probe: ops %02x:%u %02x:%u %02x:%u %02x:%u %02x:%u %02x:%u "
           "%02x:%u %02x:%u %02x:%u %02x:%u",
           top[0].op, top[0].n, top[1].op, top[1].n, top[2].op, top[2].n,
           top[3].op, top[3].n, top[4].op, top[4].n, top[5].op, top[5].n,
           top[6].op, top[6].n, top[7].op, top[7].n, top[8].op, top[8].n,
           top[9].op, top[9].n);
}

} // namespace

bool probe(pid_t pid, uint16_t out_w, uint16_t out_h, uint16_t *rw,
           uint16_t *rh) {
  if (pid <= 0 || rw == nullptr || rh == nullptr)
    return false;

  const uint64_t now = mono_ns();
  if (pid != g_st.pid) {
    g_st = State{};
    g_st.pid = pid;
    g_st.first_ns = now;
    g_st.next_diag_ns = now + kDiagFirstNs;
  }

  onion_proc_dmap_ctx ctx{};
  if (onion_proc_dmap_init(pid, &ctx) != 0)
    return false;
  DmapReader rdr{&ctx};

  if (g_st.drv_base == 0 && now >= g_st.drv_next_try_ns) {
    g_st.drv_base = driver_base(pid);
    g_st.drv_next_try_ns = now + 10ull * kNsPerSec;
  }
  const uint64_t base = g_st.drv_base;
  resolve_rings(rdr, base);

  pm4::ScanConfig cfg;
  cfg.max_dwords = kScanCapDwords;
  pm4::ScanResult res;

  /* Interleave the two rings' newest packets; walk each distinct DCB once. */
  std::vector<uint64_t> walked;
  uint32_t roots = 0;
  for (int r = 0; r < 2; ++r)
    snapshot_ring(rdr, g_st.ring[r]);
  const size_t n0 = g_st.ring[0].ibs.size(), n1 = g_st.ring[1].ibs.size();
  for (size_t k = 0; k < std::max(n0, n1) && roots < kMaxRoots &&
                     res.dwords_walked < cfg.max_dwords;
       ++k) {
    for (int r = 0; r < 2; ++r) {
      const auto &ibs = g_st.ring[r].ibs;
      if (k >= ibs.size() || roots >= kMaxRoots)
        continue;
      const pm4::IbRef &ib = ibs[k];
      if (std::find(walked.begin(), walked.end(), ib.va) != walked.end())
        continue;
      walked.push_back(ib.va);
      ++roots;
      pm4::scan(ib.va, std::min(ib.size, kPerRootCapDwords), cfg, res, rdr);
    }
  }

  if (g_st.dumps < kDumpMax &&
      now >= g_st.first_ns + kDumpFirstNs +
                 static_cast<uint64_t>(g_st.dumps) * kDumpGapNs) {
    ++g_st.dumps;
    dump_window(rdr, g_st.dumps);
  }

  uint16_t w = 0, h = 0;
  const bool picked = res.draws > 0 && pm4::pick_mode(res, out_w, out_h, &w, &h);

  /* Calibration log: a few full dumps while nothing is picked; then one line
   * each time the picked mode changes (bounded). */
  const bool log_fail = !picked && g_st.diag_logs < kDiagMaxLogs &&
                        now >= g_st.next_diag_ns;
  const bool log_pick = picked && (w != g_st.last_w || h != g_st.last_h) &&
                        g_st.pick_logs < kPickLogMax;
  if (log_fail || log_pick) {
    if (log_fail) {
      ++g_st.diag_logs;
      g_st.next_diag_ns = now + kDiagGapNs;
    }
    const bool full = log_fail || g_st.pick_logs == 0;
    if (log_pick)
      ++g_st.pick_logs;
    for (int r = 0; r < 2; ++r) {
      const RingSnap &rs = g_st.ring[r];
      LOG_INFO("render-probe: ring%d va=0x%llx bytes=0x%x pages=%u/%u nz=%u "
               "chg=%u [0x%x..0x%x] ib=%u fresh=%u",
               r, static_cast<unsigned long long>(rs.va), rs.bytes, rs.pages_ok,
               rs.bytes / kPageSize, rs.nonzero, rs.changed, rs.chg_first * 4u,
               rs.chg_last * 4u, static_cast<unsigned>(rs.ibs.size()),
               rs.fresh_ibs);
      if (!full)
        continue;
      for (int k = 0; k < kDiagIbs && k < static_cast<int>(rs.ibs.size());
           ++k) {
        const pm4::IbRef &ib = rs.ibs[k];
        uint32_t head[4] = {};
        const bool ok = rdr(ib.va, head, 4);
        LOG_INFO("render-probe:   ib +0x%x va=0x%llx size=%u chain=%d -> %s "
                 "%08x %08x %08x %08x",
                 ib.pos * 4u, static_cast<unsigned long long>(ib.va), ib.size,
                 ib.chain ? 1 : 0, ok ? "ok" : "unreadable", head[0], head[1],
                 head[2], head[3]);
      }
    }
    LOG_INFO("render-probe: roots=%u ok=%u draws=%u regw=%u ib=%u chain=%u "
             "walked=%u",
             roots, res.roots_ok, res.draws, res.reg_writes, res.ib_follows,
             res.ib_chains, res.dwords_walked);
    if (full) {
      int shown = 0;
      for (const auto &v : res.votes) {
        LOG_INFO("render-probe: vote %ux%u x%u src=%u", v.w, v.h, v.count,
                 v.src);
        if (++shown >= 8)
          break;
      }
      log_hist(res);
    }
    /* Driver structs + block survey once, on the 2nd failing dump (~35 s in,
     * when the rings hold steady-state work). */
    if (log_fail && !g_st.drv_logged && g_st.diag_logs >= 2) {
      g_st.drv_logged = true;
      log_driver(rdr, base);
      log_survey(rdr);
    }
    LOG_INFO("render-probe: pick=%d %ux%u (out %ux%u)", picked ? 1 : 0, w, h,
             out_w, out_h);
  }

  if (!picked || w == 0 || h == 0)
    return false;
  g_st.last_w = w;
  g_st.last_h = h;
  *rw = w;
  *rh = h;
  return true;
}

} // namespace onion::daemon::render_res

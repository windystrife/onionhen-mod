/* Copyright (C) 2026 OnionHEN Mod contributors — GPL-3.0-or-later.
 *
 * Internal 3D render-resolution probe (RENDER overlay field).
 *
 * The daemon reads, read-only, the DCB command buffers the running title
 * submits — the same dwords the GPU command processor consumes — and recovers
 * the 3D render extent before any upscale from the viewport-scale and
 * screen-scissor registers in effect at each draw (the figure Digital Foundry
 * counts by eye). It issues no ioctl and never writes the game process; it only
 * follows the DCB ring the FPS DCB path already reads (PHU Games Tools by
 * ArkSama, https://github.com/ArkSama) and walks the PM4 stream with pm4_scan.
 *
 * The console-specific numbers (ring layout, register offsets) come from
 * libSceAgcDriver / libSceAgc, but which slot field carries the DCB address is
 * only known once seen on hardware. So the probe tries several readings of each
 * slot (raw address, address with the top 16 bits cleared, one level of
 * indirection) and, while nothing parses as PM4, logs raw slot words and what
 * each candidate points at ("render-probe:" lines) so the next build can be
 * calibrated from the log alone.
 */
#include "daemon_render_res.hpp"

#include <onion/log.h>
#include <onion/pm4_scan.hpp>
#include <onion/proc_dmap.h>

#include <cstdint>
#include <cstring>
#include <ctime>

namespace onion::daemon::render_res {
namespace {

/* DCB ring: fixed VA and 32-byte slot layout, identical to the FPS DCB path
 * (PHU videoout_dcb_ring). ring_size @+0, write_idx @+4, slot[0] @+0xC. */
constexpr uint64_t kRingVa = 0xFE03B72ECULL;
constexpr uint32_t kRingOffSize = 0;
constexpr uint32_t kRingOffIdx = 4;
constexpr uint32_t kRingOffWord8 = 8;
constexpr uint32_t kRingOffEntries = 0xC;
constexpr uint32_t kSlotBytes = 32;
constexpr uint32_t kMaxRing = 0x1000;

/* Byte offsets inside a slot that may carry the DCB GPU address. */
constexpr uint32_t kPtrCandidates[] = {0, 8, 0x10, 0x18};
constexpr int kNumCandidates =
    static_cast<int>(sizeof(kPtrCandidates) / sizeof(kPtrCandidates[0]));
/* Slot dword that may carry the DCB size in dwords (best effort). */
constexpr uint32_t kSlotSizeDwordIdx = 0x14 / 4;

constexpr uint32_t kScanCapDwords = 256u * 1024u; /* ~1 MiB walked per probe */
constexpr uint32_t kValidateDwords = 4096u;       /* cheap PM4 sanity pass */
constexpr uint32_t kMaxDcbSizeDwords = 4u * 1024u * 1024u;
constexpr int kSlotsToTry = 6;
constexpr uint32_t kPageSize = 0x1000u;
constexpr uint64_t kVaMask48 = 0x0000FFFFFFFFFFFFULL;
constexpr int kIndirectQwords = 4; /* descriptor qwords tried as DCB pointers */

/* Diagnostics: raw dumps of the most recent slots, a few times per game
 * process while the probe finds nothing, plus one summary on first success. */
constexpr int kDiagSlots = 3;
constexpr int kDiagMaxLogs = 4;
constexpr uint64_t kNsPerSec = 1000000000ull;
constexpr uint64_t kDiagGapNs = 20ull * kNsPerSec;
constexpr uint64_t kDiagNoSubmitNs = 30ull * kNsPerSec;

enum class Via : uint8_t { Raw, Mask48, Indirect };

const char *via_name(Via v) {
  switch (v) {
  case Via::Raw: return "raw";
  case Via::Mask48: return "mask48";
  case Via::Indirect: return "indirect";
  }
  return "?";
}

struct CandDiag {
  uint64_t value = 0;
  bool readable = false;
  uint32_t head[4] = {};
};

struct SlotDiag {
  uint32_t slot = 0;
  bool read_ok = false;
  uint32_t raw[8] = {};
  CandDiag cand[kNumCandidates];
};

struct Hit {
  uint32_t slot = 0;
  uint32_t off = 0;
  Via via = Via::Raw;
  int ind_k = 0;
  uint64_t va = 0;
  uint32_t size = 0;
};

struct DiagState {
  pid_t pid = -1;
  int fail_logs = 0;
  uint64_t first_ns = 0;
  uint64_t next_ns = 0;
  bool ok_logged = false;
};

DiagState g_diag;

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

bool read_u32(onion_proc_dmap_ctx *ctx, uint64_t va, uint32_t *v) {
  return DmapReader{ctx}(va, v, 1);
}

/* A PM4 stream starts with a type-3 header or type-2 filler. */
bool head_plausible(uint32_t dw) {
  const uint32_t t = pm4::packet_type(dw);
  return t == pm4::kType3 || t == pm4::kType2;
}

void log_diag(const SlotDiag *diag, int count) {
  for (int s = 0; s < count; ++s) {
    const SlotDiag &d = diag[s];
    if (!d.read_ok) {
      LOG_INFO("render-probe: slot %u unreadable", d.slot);
      continue;
    }
    uint64_t q[4] = {};
    std::memcpy(q, d.raw, sizeof(q));
    LOG_INFO("render-probe: slot %u raw %016llx %016llx %016llx %016llx", d.slot,
             static_cast<unsigned long long>(q[0]),
             static_cast<unsigned long long>(q[1]),
             static_cast<unsigned long long>(q[2]),
             static_cast<unsigned long long>(q[3]));
    for (int c = 0; c < kNumCandidates; ++c) {
      const CandDiag &cd = d.cand[c];
      if (cd.readable)
        LOG_INFO("render-probe:   +0x%02x -> %08x %08x %08x %08x",
                 kPtrCandidates[c], cd.head[0], cd.head[1], cd.head[2],
                 cd.head[3]);
      else
        LOG_INFO("render-probe:   +0x%02x -> unreadable", kPtrCandidates[c]);
    }
  }
}

} // namespace

bool probe(pid_t pid, uint16_t out_w, uint16_t out_h, uint16_t *rw,
           uint16_t *rh) {
  if (pid <= 0 || rw == nullptr || rh == nullptr)
    return false;

  const uint64_t now = mono_ns();
  if (pid != g_diag.pid) {
    g_diag = DiagState{};
    g_diag.pid = pid;
    g_diag.first_ns = now;
  }

  onion_proc_dmap_ctx ctx{};
  if (onion_proc_dmap_init(pid, &ctx) != 0)
    return false;

  uint32_t ring_size = 0, write_idx = 0, word8 = 0;
  if (!read_u32(&ctx, kRingVa + kRingOffSize, &ring_size) ||
      !read_u32(&ctx, kRingVa + kRingOffIdx, &write_idx))
    return false;
  (void)read_u32(&ctx, kRingVa + kRingOffWord8, &word8);
  if (ring_size == 0 || ring_size > kMaxRing)
    return false;

  pm4::ScanConfig cfg;
  cfg.max_dwords = kScanCapDwords;
  pm4::ScanResult res;

  const uint64_t entries = kRingVa + kRingOffEntries;
  DmapReader rdr{&ctx};

  /* Accepts va when its first dword looks like PM4 and a short pass over it
   * parses as PM4 (pm4_scan reads page by page, so an overlong size guess
   * still validates the readable prefix). */
  auto try_va = [&](uint64_t va, uint32_t size_dwords) -> bool {
    if (va < kPageSize)
      return false;
    uint32_t first = 0;
    if (!rdr(va, &first, 1) || !head_plausible(first))
      return false;
    pm4::ScanResult validate;
    pm4::ScanConfig vcfg = cfg;
    vcfg.max_dwords = kValidateDwords;
    pm4::scan(va, size_dwords, vcfg, validate, rdr);
    return validate.valid_pm4;
  };

  SlotDiag diag[kDiagSlots];
  int diag_count = 0;
  Hit hitv[kSlotsToTry];
  int hits = 0;

  for (int n = 0; n < kSlotsToTry && res.draws == 0; ++n) {
    const uint32_t slot =
        (write_idx + ring_size - 1u - static_cast<uint32_t>(n)) % ring_size;
    uint32_t sd[8] = {};
    const bool slot_ok =
        rdr(entries + static_cast<uint64_t>(slot) * kSlotBytes, sd, 8);
    SlotDiag *dg = n < kDiagSlots ? &diag[n] : nullptr;
    if (dg != nullptr) {
      dg->slot = slot;
      dg->read_ok = slot_ok;
      std::memcpy(dg->raw, sd, sizeof(sd));
      diag_count = n + 1;
    }
    if (!slot_ok)
      continue;

    uint32_t size_dwords = sd[kSlotSizeDwordIdx];
    if (size_dwords == 0 || size_dwords > kMaxDcbSizeDwords)
      size_dwords = cfg.max_dwords;

    uint64_t vals[kNumCandidates] = {};
    for (int c = 0; c < kNumCandidates; ++c) {
      std::memcpy(&vals[c], reinterpret_cast<const uint8_t *>(sd) +
                                kPtrCandidates[c],
                  sizeof(vals[c]));
      if (dg != nullptr) {
        dg->cand[c].value = vals[c];
        const uint64_t v = vals[c] & kVaMask48;
        dg->cand[c].readable = v >= kPageSize && rdr(v, dg->cand[c].head, 4);
      }
    }

    bool found = false;
    Hit h;
    /* Pass 1: the slot field is the DCB address (as is, or tagged above bit
     * 47). */
    for (int c = 0; c < kNumCandidates && !found; ++c) {
      const uint64_t variants[2] = {vals[c], vals[c] & kVaMask48};
      for (int k = 0; k < 2 && !found; ++k) {
        if (k == 1 && variants[1] == variants[0])
          break;
        if (try_va(variants[k], size_dwords)) {
          found = true;
          h.slot = slot;
          h.off = kPtrCandidates[c];
          h.via = k == 0 ? Via::Raw : Via::Mask48;
          h.va = variants[k];
          h.size = size_dwords;
        }
      }
    }
    /* Pass 2: the slot field points at a submit descriptor that holds the DCB
     * address. */
    for (int c = 0; c < kNumCandidates && !found; ++c) {
      const uint64_t v = vals[c] & kVaMask48;
      if (v < kPageSize)
        continue;
      uint64_t q[kIndirectQwords] = {};
      if (!rdr(v, reinterpret_cast<uint32_t *>(q), kIndirectQwords * 2))
        continue;
      for (int k = 0; k < kIndirectQwords && !found; ++k) {
        const uint64_t p = q[k] & kVaMask48;
        if (p == v)
          continue;
        if (try_va(p, cfg.max_dwords)) {
          found = true;
          h.slot = slot;
          h.off = kPtrCandidates[c];
          h.via = Via::Indirect;
          h.ind_k = k;
          h.va = p;
          h.size = cfg.max_dwords;
        }
      }
    }
    if (!found)
      continue;

    if (hits < kSlotsToTry)
      hitv[hits] = h;
    ++hits;
    pm4::scan(h.va, h.size, cfg, res, rdr);
  }

  uint16_t w = 0, h = 0;
  const bool picked = pm4::pick_mode(res, out_w, out_h, &w, &h);

  /* Log once on the first success, and a few raw dumps while failing — only
   * once the title has submitted work (or after a grace period), so an early
   * probe at game boot does not use up the log. */
  const bool submitted =
      write_idx != 0 || now >= g_diag.first_ns + kDiagNoSubmitNs;
  const bool log_ok = picked && !g_diag.ok_logged;
  const bool log_fail = !picked && submitted &&
                        g_diag.fail_logs < kDiagMaxLogs &&
                        now >= g_diag.next_ns;
  if (log_ok || log_fail) {
    if (log_ok)
      g_diag.ok_logged = true;
    if (log_fail) {
      ++g_diag.fail_logs;
      g_diag.next_ns = now + kDiagGapNs;
    }
    LOG_INFO("render-probe: ring_size=%u write_idx=%u word8=0x%x hits=%d "
             "draws=%u regw=%u ib=%u walked=%u valid=%d",
             ring_size, write_idx, word8, hits, res.draws, res.reg_writes,
             res.ib_follows, res.dwords_walked, res.valid_pm4 ? 1 : 0);
    for (int n = 0; n < hits && n < kSlotsToTry; ++n)
      LOG_INFO("render-probe: dcb[%d] slot=%u off=0x%x via=%s/%d va=0x%llx "
               "size_dw=%u",
               n, hitv[n].slot, hitv[n].off, via_name(hitv[n].via),
               hitv[n].ind_k, static_cast<unsigned long long>(hitv[n].va),
               hitv[n].size);
    int shown = 0;
    for (const auto &v : res.votes) {
      LOG_INFO("render-probe: vote %ux%u x%u src=%u", v.w, v.h, v.count, v.src);
      if (++shown >= 8)
        break;
    }
    if (log_fail)
      log_diag(diag, diag_count);
    LOG_INFO("render-probe: pick=%d %ux%u (out %ux%u)", picked ? 1 : 0, w, h,
             out_w, out_h);
  }

  if (!picked || w == 0 || h == 0)
    return false;
  *rw = w;
  *rh = h;
  return true;
}

} // namespace onion::daemon::render_res

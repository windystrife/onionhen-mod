/* Copyright (C) 2026 OnionHEN Mod contributors — GPL-3.0-or-later.
 *
 * DRAWS: draw calls per frame, read by the daemon from the title's own
 * command stream. Owner 12-07: "lấy drawcall đủ đúng như game chứ ko liên
 * quan đến fsr4" — the count must not depend on the FG tool.
 *
 * Why it works from outside the title: the kick of a frame (a ~28-dword
 * buffer whose last packet is an INDIRECT_BUFFER with CHAIN) and every
 * segment it chains through live in the title's memory; only the address of
 * the kick never does (libSceAgcDriver builds that IB on the stack and
 * ioctls it). onion/draw_scan.hpp finds the chain heads instead, and
 * onion_pm4_count walks them through DMAP reads.
 *
 * Phases per title process:
 *   Wait     30 s after the title is first seen (let it boot).
 *   Enum     one walk of its page tables: phys-contiguous runs of mapped
 *            pages, skipping uncached pages (PCD) and anything above
 *            kPhysTop so no device memory is ever read.
 *   Sample   512 bytes at the start of every 64 KiB block of those runs:
 *            does it parse as PM4 (onion/draw_scan.hpp looks_pm4)? DMAP reads
 *            run at ~45 MiB/s on the console (first run 12-07: 0.6 of
 *            9.9 GiB in two minutes), so reading everything is out.
 *   Scan     the PM4 blocks and their two neighbours, for CHAIN links.
 *   Analyze  heads = links no other link leads into; walk them (~40 ms a
 *            tick), keep the ones with the most draws.
 *   Track    every tick: re-walk those heads and look for new kicks in the
 *            64 KiB blocks around them; the most draws of the tick is the
 *            last fully recorded frame (a frame still being recorded, or
 *            one whose kick slot was reused, walks shorter).
 *
 * Page tables are read only in Enum (~40 ms per scan). Every later read goes
 * through the page map Enum kept (g.map: writable, cached leaves below
 * kPhysTop), never through a fresh walk: a table page the title frees while
 * it is being walked can be reused and read back as garbage addresses, and a
 * DMAP read of device memory or a protected range takes the whole console
 * down (the PS5 rebooted on 12-07 with 20261207e + the FSR4 tool loaded;
 * cause unknown, this route removes the risk). A page in g.map that the title
 * has since released is still RAM, so reading it is harmless; it only gives
 * a wrong walk until the next scan. Table pointers are checked against
 * kPhysTop before they are read.
 * Ten quiet seconds in Track (no chain with a draw) start a new scan, at most
 * every two minutes.
 *
 * First hardware run of this route is ohmod-debug-20261207c: the "draw-scan:"
 * lines answer what only the console can — how much the title maps, how fast
 * DMAP reads are, how many links/heads there are, what a kick looks like and
 * whether the best head reaches a full frame (FG tool's first full walk on
 * 12-07: 250 links, 177716 dwords, 4407 draws).
 */
#include "daemon_draw_scan.hpp"

#include <onion/draw_scan.hpp>
#include <onion/log.h>
#include <onion/pm4_count.h>
#include <onion/proc_dmap.h>

#include <ps5/kernel.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <vector>

namespace onion::daemon::draw_scan {
namespace {

namespace ds = onion::draw_scan;

constexpr uint64_t kNsPerSec = 1000000000ull;
constexpr uint64_t kNsPerMs = 1000000ull;

constexpr uint64_t kStartDelayNs = 30ull * kNsPerSec;
constexpr uint64_t kScanBudgetNs = 150ull * kNsPerMs;
constexpr uint64_t kWalkBudgetNs = 40ull * kNsPerMs;
constexpr uint64_t kRescanQuietNs = 10ull * kNsPerSec;
constexpr uint64_t kRescanMinGapNs = 60ull * kNsPerSec;
constexpr uint64_t kEnumRetryNs = 60ull * kNsPerSec;
constexpr uint64_t kSampleFreshNs = 5ull * kNsPerSec;
constexpr uint64_t kProgressGapNs = 15ull * kNsPerSec;
constexpr uint64_t kMinuteNs = 60ull * kNsPerSec;
constexpr int kMaxMinuteLogs = 90;

constexpr size_t kChunkBytes = 1u << 20;
constexpr size_t kMaxRuns = 1u << 18;
constexpr uint64_t kMaxRunBytes = 4ull << 20;
constexpr size_t kMaxLinks = 1u << 16;
constexpr uint64_t kBlockBytes = 64ull << 10;
constexpr size_t kSampleDwords = 128; /* 512 bytes per block */
constexpr size_t kMaxBlocks = 1u << 16;
constexpr size_t kMaxHeadWalks = 2048;
constexpr size_t kWatchMax = 8;
constexpr size_t kWindowMax = 4;
constexpr uint64_t kWindowBytes = 64ull << 10;
constexpr size_t kWindowWalks = 12;
constexpr uint32_t kWalkMaxDwords = 1u << 21;
constexpr uint32_t kScratchDwords = 1u << 18; /* 1 MiB: larger IBs truncate */

constexpr uint64_t kPtePresent = 1ull;
constexpr uint64_t kPteRw = 1ull << 1;
constexpr uint64_t kPtePcd = 1ull << 4;
constexpr uint64_t kPteLarge = 1ull << 7;
constexpr uint64_t kAddrMask = 0x000FFFFFFFFFF000ull;
/* 20 GiB: above the console's RAM. Pages mapped from higher are device
 * memory and are never read. */
constexpr uint64_t kPhysTop = 0x500000000ull;
constexpr uint64_t kPage = 4096u;

enum class Phase : uint8_t { Wait, Enum, Sample, Scan, Analyze, Track };

struct Run {
  uint64_t va;
  uint64_t pa;
  uint64_t len;
};

struct Walk {
  uint64_t src = 0;
  uint64_t target = 0;
  uint32_t dwords = 0;
  onion_pm4_counts c{};
};

struct State {
  pid_t pid = -1;
  uint64_t first_ns = 0;
  Phase phase = Phase::Wait;
  onion_proc_dmap_ctx ctx{};
  uint64_t retry_ns = 0;

  std::vector<Run> runs;
  /* VA -> PA map of the last Enum, sorted by VA: the only way reads after
   * Enum find a physical page. */
  std::vector<Run> map;
  uint64_t per_gib[20] = {};
  uint64_t skip_table = 0;
  bool runs_overflow = false;
  size_t run_i = 0;
  uint64_t run_off = 0;
  uint64_t mapped = 0, skip_pcd = 0, skip_phys = 0, skip_ro = 0, read_fail = 0;
  uint64_t scanned = 0, scan_total = 0;
  std::vector<Run> blocks;
  bool blocks_overflow = false, push_next = false;
  uint64_t sampled = 0, flagged = 0, sample_work_ns = 0;
  uint64_t scan_start_ns = 0, scan_work_ns = 0, next_progress_ns = 0;
  int scans = 0;

  std::vector<ds::Link> links;
  ds::TargetIndex idx;
  std::vector<ds::Link> heads;
  size_t head_i = 0;
  uint32_t head_walks = 0, head_valid = 0;
  std::vector<Walk> top;
  std::vector<uint64_t> watch;
  std::vector<uint64_t> windows;

  uint32_t samples[3] = {0, 0, 0};
  int nsamp = 0, samp_pos = 0;
  Walk best_walk{};
  uint64_t last_ok_ns = 0, last_scan_ns = 0;

  /* minute summary */
  uint64_t next_minute_ns = 0;
  int minute_logs = 0;
  uint32_t m_ticks = 0, m_ok = 0, m_walks = 0, m_cands = 0;
  uint32_t m_min = 0, m_max = 0;
  uint64_t m_walk_ns = 0;
  uint64_t m_best_src = 0;
  uint32_t m_fg_n = 0, m_fg_min = 0, m_fg_max = 0;

  std::vector<uint8_t> chunk;
  std::vector<uint32_t> scratch;
  std::vector<uint32_t> win;
};

State g;

uint64_t now_ns() {
  timespec ts{};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<uint64_t>(ts.tv_sec) * kNsPerSec +
         static_cast<uint64_t>(ts.tv_nsec);
}

double gib(uint64_t b) { return static_cast<double>(b) / (1024.0 * 1024.0 * 1024.0); }
double mib(uint64_t b) { return static_cast<double>(b) / (1024.0 * 1024.0); }

template <class T> void release(std::vector<T> &v) { std::vector<T>().swap(v); }

void reset_state() {
  release(g.runs);
  release(g.map);
  release(g.blocks);
  release(g.links);
  release(g.heads);
  release(g.top);
  release(g.watch);
  release(g.windows);
  release(g.chunk);
  release(g.scratch);
  release(g.win);
  g.idx = ds::TargetIndex{};
  g = State{};
}

/* ---- page tables ---------------------------------------------------------- */

/* Reads one page-table page. The pointer must lie in RAM (below kPhysTop):
 * never read a DMAP address made from a garbage entry. */
bool read_table(uint64_t entry, uint64_t *t) {
  const uint64_t pa = entry & kAddrMask;
  if (pa == 0 || pa + kPage > kPhysTop) {
    ++g.skip_table;
    return false;
  }
  return kernel_copyout(static_cast<intptr_t>(g.ctx.dmap + pa), t,
                        512 * sizeof(uint64_t)) == 0;
}

/* VA -> PA through the map of the last Enum (no page-table read);
 * *lim = end of that phys-contiguous run. */
bool translate(uint64_t va, uint64_t *pa, uint64_t *lim) {
  const auto it = std::upper_bound(
      g.map.begin(), g.map.end(), va,
      [](uint64_t v, const Run &r) { return v < r.va; });
  if (it == g.map.begin())
    return false;
  const Run &r = *(it - 1);
  if (va >= r.va + r.len)
    return false;
  *pa = r.pa + (va - r.va);
  *lim = r.pa + r.len;
  return true;
}

/* Copies up to n bytes at va, page by page, stopping at the first page that
 * is not readable. Returns the bytes copied. */
size_t read_va(uint64_t va, void *dst, size_t n) {
  auto *p = static_cast<uint8_t *>(dst);
  size_t got = 0;
  while (got < n) {
    uint64_t pa = 0, lim = 0;
    if (!translate(va + got, &pa, &lim))
      break;
    const size_t k = static_cast<size_t>(std::min<uint64_t>(lim - pa, n - got));
    if (onion_proc_copyout_phys(&g.ctx, pa, p + got, k) != 0)
      break;
    got += k;
  }
  return got;
}

void add_leaf(uint64_t va, uint64_t pte, uint64_t size) {
  if ((pte & kPtePcd) != 0) {
    g.skip_pcd += size;
    return;
  }
  /* The title writes its command buffers, so pages it cannot write hold
   * none (read-only assets, code). */
  if ((pte & kPteRw) == 0) {
    g.skip_ro += size;
    return;
  }
  const uint64_t pa = pte & kAddrMask & ~(size - 1u);
  if (pa + size > kPhysTop) {
    g.skip_phys += size;
    return;
  }
  g.mapped += size;
  {
    const uint64_t gi = pa >> 30;
    if (gi < sizeof(g.per_gib) / sizeof(g.per_gib[0]))
      g.per_gib[gi] += size;
  }
  if (!g.runs.empty()) {
    Run &r = g.runs.back();
    if (r.va + r.len == va && r.pa + r.len == pa &&
        r.len + size <= kMaxRunBytes) {
      r.len += size;
      return;
    }
  }
  if (g.runs.size() >= kMaxRuns) {
    g.runs_overflow = true;
    return;
  }
  g.runs.push_back({va, pa, size});
}

bool enumerate() {
  static uint64_t l4[512], l3[512], l2[512], l1[512];
  if (!read_table(g.ctx.cr3, l4))
    return false;
  for (uint64_t i4 = 0; i4 < 256; ++i4) { /* user half only */
    if ((l4[i4] & kPtePresent) == 0 || !read_table(l4[i4], l3))
      continue;
    for (uint64_t i3 = 0; i3 < 512; ++i3) {
      const uint64_t e3 = l3[i3];
      if ((e3 & kPtePresent) == 0)
        continue;
      const uint64_t va3 = (i4 << 39) | (i3 << 30);
      if ((e3 & kPteLarge) != 0) {
        add_leaf(va3, e3, 1ull << 30);
        continue;
      }
      if (!read_table(e3, l2))
        continue;
      for (uint64_t i2 = 0; i2 < 512; ++i2) {
        const uint64_t e2 = l2[i2];
        if ((e2 & kPtePresent) == 0)
          continue;
        const uint64_t va2 = va3 | (i2 << 21);
        if ((e2 & kPteLarge) != 0) {
          add_leaf(va2, e2, 1ull << 21);
          continue;
        }
        if (!read_table(e2, l1))
          continue;
        for (uint64_t i1 = 0; i1 < 512; ++i1) {
          if ((l1[i1] & kPtePresent) != 0)
            add_leaf(va2 | (i1 << 12), l1[i1], kPage);
        }
      }
    }
  }
  return true;
}

/* ---- walking -------------------------------------------------------------- */

const uint32_t *resolve(void *, uint64_t va, uint32_t want, uint32_t *avail) {
  if (want > kScratchDwords)
    want = kScratchDwords;
  if (g.scratch.size() < kScratchDwords)
    g.scratch.resize(kScratchDwords);
  const size_t got = read_va(va, g.scratch.data(), static_cast<size_t>(want) * 4u);
  *avail = static_cast<uint32_t>(got / 4u);
  return *avail != 0 ? g.scratch.data() : nullptr;
}

bool walk_link(uint64_t src, uint64_t target, uint32_t dwords, Walk *w) {
  w->src = src;
  w->target = target;
  w->dwords = dwords;
  return onion_pm4_count(target, dwords, kWalkMaxDwords, resolve, nullptr,
                         &w->c) == 1;
}

/* Re-reads the CHAIN packet at src (the kick may have been rewritten since)
 * and walks where it leads now. */
bool rewalk(uint64_t src, Walk *w) {
  uint32_t p[4] = {0, 0, 0, 0};
  if (read_va(src, p, sizeof(p)) != sizeof(p))
    return false;
  uint64_t t = 0;
  uint32_t d = 0;
  if (!ds::decode_chain(p, &t, &d))
    return false;
  return walk_link(src, t, d, w);
}

void keep_top(std::vector<Walk> &top, const Walk &w, size_t cap) {
  for (Walk &t : top) {
    if (t.src == w.src) {
      if (w.c.draws > t.c.draws)
        t = w;
      return;
    }
  }
  if (top.size() < cap) {
    top.push_back(w);
  } else {
    auto it = std::min_element(top.begin(), top.end(), [](const Walk &a, const Walk &b) {
      return a.c.draws < b.c.draws;
    });
    if (it->c.draws >= w.c.draws)
      return;
    *it = w;
  }
}

void log_walk(const char *tag, int n, const Walk &w) {
  LOG_INFO("draw-scan: %s #%d src=0x%llx -> 0x%llx x%u: %u draws (%u multi), "
           "%u dispatches, %u links, %u nested, %u dwords, trunc %u, unread %u",
           tag, n, static_cast<unsigned long long>(w.src),
           static_cast<unsigned long long>(w.target), w.dwords, w.c.draws,
           w.c.multi, w.c.dispatches, w.c.ib_chains, w.c.ib_follows, w.c.dwords,
           w.c.truncated, w.c.unreadable);
}

/* The dwords around a head's CHAIN packet: what a kick looks like. */
void log_kick(const Walk &w) {
  uint32_t d[40] = {};
  const uint64_t from = (w.src >= 32u * 4u) ? w.src - 32u * 4u : w.src;
  const size_t got = read_va(from, d, sizeof(d)) / 4u;
  char line[40 * 9 + 1];
  for (size_t half = 0; half < 2; ++half) {
    size_t len = 0;
    for (size_t i = half * 20; i < std::min<size_t>(got, half * 20 + 20); ++i)
      len += static_cast<size_t>(std::snprintf(line + len, sizeof(line) - len,
                                               "%08x ", d[i]));
    line[len] = '\0';
    LOG_INFO("draw-scan: kick 0x%llx +%zu: %s",
             static_cast<unsigned long long>(from + half * 80u), half * 20,
             len ? line : "(unreadable)");
  }
}

/* ---- phases --------------------------------------------------------------- */

void start_scan(uint64_t now) {
  release(g.runs);
  release(g.map);
  std::memset(g.per_gib, 0, sizeof(g.per_gib));
  g.skip_table = 0;
  release(g.links);
  release(g.heads);
  g.runs_overflow = false;
  g.run_i = 0;
  g.run_off = 0;
  g.mapped = g.skip_pcd = g.skip_phys = g.skip_ro = g.read_fail = 0;
  g.scanned = g.scan_total = 0;
  g.scan_work_ns = 0;
  release(g.blocks);
  g.blocks_overflow = g.push_next = false;
  g.sampled = g.flagged = g.sample_work_ns = 0;
  g.last_scan_ns = now;
  ++g.scans;
  g.phase = Phase::Enum;
}

void tick_enum(uint64_t now) {
  if (onion_proc_dmap_init(g.pid, &g.ctx) != 0) {
    LOG_INFO("draw-scan: pid=%d page tables not reachable; retry in 60 s", g.pid);
    g.retry_ns = now + kEnumRetryNs;
    g.phase = Phase::Wait;
    return;
  }
  const uint64_t t0 = now_ns();
  g.runs.reserve(4096);
  const bool ok = enumerate();
  const uint64_t ms = (now_ns() - t0) / kNsPerMs;
  for (const Run &r : g.runs)
    g.scan_total += r.len;
  LOG_INFO("draw-scan: pid=%d scan %d: page tables %s in %llu ms: %zu runs, "
           "%.2f GiB to scan (skipped read-only %.2f GiB, uncached %.1f MiB, above "
           "RAM %.1f MiB)%s",
           g.pid, g.scans, ok ? "read" : "NOT read",
           static_cast<unsigned long long>(ms), g.runs.size(), gib(g.mapped),
           gib(g.skip_ro), mib(g.skip_pcd), mib(g.skip_phys),
           g.runs_overflow ? ", run list FULL (rest not scanned)" : "");
  {
    /* Where the title's pages sit in physical memory, per GiB (MiB). */
    char line[20 * 12 + 1];
    size_t len = 0;
    for (size_t i = 0; i < sizeof(g.per_gib) / sizeof(g.per_gib[0]); ++i) {
      if (g.per_gib[i] == 0)
        continue;
      len += static_cast<size_t>(std::snprintf(
          line + len, sizeof(line) - len, "%zu:%.0f ", i, mib(g.per_gib[i])));
      if (len >= sizeof(line))
        break;
    }
    line[std::min(len, sizeof(line) - 1)] = '\0';
    LOG_INFO("draw-scan: phys map (GiB:MiB) %s; table pointers refused %llu",
             len ? line : "(none)",
             static_cast<unsigned long long>(g.skip_table));
  }
  if (!ok || g.runs.empty()) {
    g.retry_ns = now + kEnumRetryNs;
    g.phase = Phase::Wait;
    return;
  }
  g.scan_start_ns = now;
  g.next_progress_ns = now + kProgressGapNs;
  g.phase = Phase::Sample;
}

void push_block(uint64_t va, uint64_t pa, uint64_t len) {
  if (!g.blocks.empty()) {
    Run &b = g.blocks.back();
    if (va < b.va + b.len)
      return; /* already queued */
    if (b.va + b.len == va && b.pa + b.len == pa &&
        b.len + len <= kMaxRunBytes) {
      b.len += len;
      return;
    }
  }
  if (g.blocks.size() >= kMaxBlocks) {
    g.blocks_overflow = true;
    return;
  }
  g.blocks.push_back({va, pa, len});
}

void tick_sample(uint64_t now) {
  const uint64_t t0 = now_ns();
  uint32_t buf[kSampleDwords];
  while (g.run_i < g.runs.size() && now_ns() - t0 < kScanBudgetNs) {
    const Run &r = g.runs[g.run_i];
    const uint64_t off = g.run_off;
    const uint64_t len = std::min<uint64_t>(kBlockBytes, r.len - off);
    const size_t n = static_cast<size_t>(std::min<uint64_t>(sizeof(buf), len));
    bool hit = false;
    if (onion_proc_copyout_phys(&g.ctx, r.pa + off, buf, n) == 0)
      hit = ds::looks_pm4(buf, n / 4u);
    else
      g.read_fail += n;
    ++g.sampled;
    if (hit) {
      ++g.flagged;
      if (off >= kBlockBytes)
        push_block(r.va + off - kBlockBytes, r.pa + off - kBlockBytes,
                   kBlockBytes);
      push_block(r.va + off, r.pa + off, len);
      g.push_next = true;
    } else if (g.push_next) {
      push_block(r.va + off, r.pa + off, len);
      g.push_next = false;
    }
    g.run_off += len;
    if (g.run_off >= r.len) {
      ++g.run_i;
      g.run_off = 0;
      g.push_next = false;
    }
  }
  g.sample_work_ns += now_ns() - t0;
  if (g.run_i < g.runs.size()) {
    if (now >= g.next_progress_ns) {
      g.next_progress_ns = now + kProgressGapNs;
      LOG_INFO("draw-scan: sampling run %zu / %zu, %llu blocks, %llu look like "
               "PM4", g.run_i, g.runs.size(),
               static_cast<unsigned long long>(g.sampled),
               static_cast<unsigned long long>(g.flagged));
    }
    return;
  }
  uint64_t total = 0;
  for (const Run &b : g.blocks)
    total += b.len;
  LOG_INFO("draw-scan: sampled %llu blocks in %.1f s of work (%llu us each) "
           "over %llu s: %llu look like PM4 -> %.1f MiB to read in %zu pieces%s",
           static_cast<unsigned long long>(g.sampled),
           static_cast<double>(g.sample_work_ns) / 1e9,
           static_cast<unsigned long long>(
               g.sampled ? g.sample_work_ns / g.sampled / 1000u : 0u),
           static_cast<unsigned long long>((now - g.scan_start_ns) / kNsPerSec),
           static_cast<unsigned long long>(g.flagged), mib(total),
           g.blocks.size(), g.blocks_overflow ? " (list FULL)" : "");
  /* Keep the whole page map for walks; scan only the PM4 blocks. */
  g.map.swap(g.runs);
  g.runs.swap(g.blocks);
  release(g.blocks);
  g.run_i = 0;
  g.run_off = 0;
  g.scanned = 0;
  g.scan_total = total;
  g.scan_work_ns = 0;
  g.links.reserve(4096);
  g.phase = Phase::Scan;
}

void tick_scan(uint64_t now) {
  const uint64_t t0 = now_ns();
  if (g.chunk.size() < kChunkBytes)
    g.chunk.resize(kChunkBytes);
  while (g.run_i < g.runs.size() && now_ns() - t0 < kScanBudgetNs) {
    const Run &r = g.runs[g.run_i];
    const uint64_t n = std::min<uint64_t>(kChunkBytes, r.len - g.run_off);
    if (onion_proc_copyout_phys(&g.ctx, r.pa + g.run_off, g.chunk.data(),
                                static_cast<size_t>(n)) == 0) {
      ds::find_links(r.va + g.run_off,
                     reinterpret_cast<const uint32_t *>(g.chunk.data()),
                     static_cast<size_t>(n / 4u), g.links, kMaxLinks);
    } else {
      g.read_fail += n;
    }
    g.scanned += n;
    g.run_off += n;
    if (g.run_off >= r.len) {
      ++g.run_i;
      g.run_off = 0;
    }
  }
  g.scan_work_ns += now_ns() - t0;
  if (g.run_i < g.runs.size()) {
    if (now >= g.next_progress_ns) {
      g.next_progress_ns = now + kProgressGapNs;
      LOG_INFO("draw-scan: scanning %.2f / %.2f GiB, %zu links so far",
               gib(g.scanned), gib(g.scan_total), g.links.size());
    }
    return;
  }
  const double secs = static_cast<double>(g.scan_work_ns) / 1e9;
  LOG_INFO("draw-scan: scan %d done: %.2f GiB in %.1f s of work over %llu s "
           "(%.0f MiB/s), %zu CHAIN links%s, read failures %.1f MiB",
           g.scans, gib(g.scanned), secs,
           static_cast<unsigned long long>((now - g.scan_start_ns) / kNsPerSec),
           secs > 0 ? mib(g.scanned) / secs : 0.0, g.links.size(),
           g.links.size() >= kMaxLinks ? " (list FULL)" : "", mib(g.read_fail));
  release(g.runs);
  release(g.chunk);
  g.idx.build(g.links);
  g.heads = ds::find_heads(g.links, g.idx);
  release(g.links);
  LOG_INFO("draw-scan: %zu heads (links no other chain leads into)", g.heads.size());
  g.head_i = 0;
  g.head_walks = g.head_valid = 0;
  g.top.clear();
  g.phase = Phase::Analyze;
}

void tick_analyze(uint64_t now) {
  const uint64_t t0 = now_ns();
  while (g.head_i < g.heads.size() && g.head_walks < kMaxHeadWalks &&
         now_ns() - t0 < kWalkBudgetNs) {
    const ds::Link &h = g.heads[g.head_i++];
    Walk w;
    ++g.head_walks;
    if (walk_link(h.src, h.target, h.dwords, &w)) {
      ++g.head_valid;
      if (w.c.draws > 0)
        keep_top(g.top, w, kWatchMax);
    }
  }
  if (g.head_i < g.heads.size() && g.head_walks < kMaxHeadWalks)
    return;
  std::sort(g.top.begin(), g.top.end(),
            [](const Walk &a, const Walk &b) { return a.c.draws > b.c.draws; });
  LOG_INFO("draw-scan: walked %u of %zu heads, %u parse as PM4, %zu carry draws",
           g.head_walks, g.heads.size(), g.head_valid, g.top.size());
  int n = 0;
  for (const Walk &w : g.top)
    log_walk("head", ++n, w);
  for (size_t i = 0; i < g.top.size() && i < 3; ++i)
    log_kick(g.top[i]);
  release(g.heads);
  g.watch.clear();
  g.windows.clear();
  for (const Walk &w : g.top) {
    g.watch.push_back(w.src);
    const uint64_t blk = w.src & ~(kWindowBytes - 1u);
    if (g.windows.size() < kWindowMax &&
        std::find(g.windows.begin(), g.windows.end(), blk) == g.windows.end())
      g.windows.push_back(blk);
  }
  g.last_ok_ns = now; /* the quiet clock starts here */
  g.next_minute_ns = now + kMinuteNs;
  g.phase = Phase::Track;
}

void minute_log(uint64_t now) {
  if (now < g.next_minute_ns)
    return;
  g.next_minute_ns = now + kMinuteNs;
  if (g.minute_logs < kMaxMinuteLogs) {
    ++g.minute_logs;
    LOG_INFO("draw-scan: a minute - ticks %u, with draws %u, draws min %u max "
             "%u (shown %u), best head 0x%llx, walks %u avg %llu us, window "
             "candidates %u, watching %zu, windows %zu | FG tool draws= "
             "%u ticks, min %u max %u",
             g.m_ticks, g.m_ok, g.m_min, g.m_max,
             ds::median3(g.samples, g.nsamp),
             static_cast<unsigned long long>(g.m_best_src), g.m_walks,
             static_cast<unsigned long long>(
                 g.m_walks ? g.m_walk_ns / g.m_walks / 1000u : 0u),
             g.m_cands, g.watch.size(), g.windows.size(), g.m_fg_n,
             g.m_fg_min, g.m_fg_max);
  }
  g.m_ticks = g.m_ok = g.m_walks = g.m_cands = 0;
  g.m_min = g.m_max = 0;
  g.m_walk_ns = 0;
  g.m_best_src = 0;
  g.m_fg_n = g.m_fg_min = g.m_fg_max = 0;
}

void tick_track(uint64_t now) {
  const uint64_t t0 = now_ns();
  std::vector<Walk> seen;
  seen.reserve(kWatchMax + kWindowWalks);
  uint32_t walks = 0;

  for (const uint64_t src : g.watch) {
    if (now_ns() - t0 >= kWalkBudgetNs)
      break;
    Walk w;
    ++walks;
    if (rewalk(src, &w) && w.c.draws > 0)
      seen.push_back(w);
  }

  /* New kicks near the old ones: links in the windows that no chain we know
   * of leads into. */
  if (!g.windows.empty() && now_ns() - t0 < kWalkBudgetNs) {
    const size_t wd = static_cast<size_t>(kWindowBytes / 4u);
    if (g.win.size() < wd)
      g.win.resize(wd);
    std::vector<ds::Link> wl;
    for (const uint64_t blk : g.windows) {
      for (uint64_t off = 0; off < kWindowBytes; off += kPage) {
        uint32_t *dst = g.win.data() + off / 4u;
        if (read_va(blk + off, dst, kPage) != kPage)
          std::memset(dst, 0, kPage);
      }
      ds::find_links(blk, g.win.data(), wd, wl, 4096);
    }
    ds::TargetIndex local;
    local.build(wl);
    size_t cands = 0;
    for (const ds::Link &l : wl) {
      if (cands >= kWindowWalks || now_ns() - t0 >= kWalkBudgetNs)
        break;
      if (g.idx.contains(l.src) || local.contains(l.src))
        continue;
      if (std::find(g.watch.begin(), g.watch.end(), l.src) != g.watch.end())
        continue;
      ++cands;
      Walk w;
      ++walks;
      if (walk_link(l.src, l.target, l.dwords, &w) && w.c.draws > 0)
        seen.push_back(w);
    }
    g.m_cands += static_cast<uint32_t>(cands);
  }

  ++g.m_ticks;
  g.m_walks += walks;
  g.m_walk_ns += now_ns() - t0;

  if (!seen.empty()) {
    std::vector<Walk> top;
    for (const Walk &w : seen)
      keep_top(top, w, kWatchMax);
    std::sort(top.begin(), top.end(),
              [](const Walk &a, const Walk &b) { return a.c.draws > b.c.draws; });
    g.watch.clear();
    for (const Walk &w : top)
      g.watch.push_back(w.src);
    const Walk &b = top.front();
    g.best_walk = b;
    g.samples[g.samp_pos] = b.c.draws;
    g.samp_pos = (g.samp_pos + 1) % 3;
    if (g.nsamp < 3)
      ++g.nsamp;
    g.last_ok_ns = now;
    ++g.m_ok;
    g.m_min = g.m_min ? std::min(g.m_min, b.c.draws) : b.c.draws;
    if (b.c.draws > g.m_max) {
      g.m_max = b.c.draws;
      g.m_best_src = b.src;
    }
  }
  minute_log(now);

  if (now - g.last_ok_ns >= kRescanQuietNs &&
      now - g.last_scan_ns >= kRescanMinGapNs) {
    LOG_INFO("draw-scan: no chain with a draw for %llu s - scanning again",
             static_cast<unsigned long long>((now - g.last_ok_ns) / kNsPerSec));
    g.nsamp = 0;
    start_scan(now);
  }
}

} // namespace

bool probe(pid_t pid, OnionSysStats *rec) { return probe(pid, 0, rec); }

bool probe(pid_t pid, uint32_t fg_draws, OnionSysStats *rec) {
  if (pid <= 0 || rec == nullptr)
    return false;
  if (fg_draws != 0 && pid == g.pid) {
    ++g.m_fg_n;
    g.m_fg_min = g.m_fg_min ? std::min(g.m_fg_min, fg_draws) : fg_draws;
    g.m_fg_max = std::max(g.m_fg_max, fg_draws);
  }
  const uint64_t now = now_ns();
  if (pid != g.pid) {
    reset_state();
    g.pid = pid;
    g.first_ns = now;
    g.retry_ns = now + kStartDelayNs;
    g.phase = Phase::Wait;
  }

  switch (g.phase) {
  case Phase::Wait:
    if (now >= g.retry_ns)
      start_scan(now);
    break;
  case Phase::Enum:
    tick_enum(now);
    break;
  case Phase::Sample:
    tick_sample(now);
    break;
  case Phase::Scan:
    tick_scan(now);
    break;
  case Phase::Analyze:
    tick_analyze(now);
    break;
  case Phase::Track:
    tick_track(now);
    break;
  }

  if (g.phase != Phase::Track || g.nsamp == 0 ||
      now - g.last_ok_ns > kSampleFreshNs)
    return false;
  const Walk &b = g.best_walk;
  rec->draw_calls = ds::median3(g.samples, g.nsamp);
  rec->draw_multi_pct = static_cast<uint8_t>(
      b.c.draws ? std::min<uint32_t>(100u, b.c.multi * 100u / b.c.draws) : 0u);
  rec->draw_submits =
      static_cast<uint16_t>(std::min<uint32_t>(b.c.ib_chains, 0xFFFFu));
  rec->draw_state = ds::kDrawStateOwn;
  return true;
}

void field_off() {
  if (g.pid != -1)
    reset_state();
}

} // namespace onion::daemon::draw_scan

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
 * The console-specific numbers (ring layout, register offsets) are confirmed
 * against libSceAgcDriver / libSceAgc, but the result is only trustworthy once
 * calibrated on hardware, so the first successful probe logs its raw votes.
 */
#include "daemon_render_res.hpp"

#include <onion/log.h>
#include <onion/pm4_scan.hpp>
#include <onion/proc_dmap.h>

#include <cstdint>
#include <cstring>

namespace onion::daemon::render_res {
namespace {

/* DCB ring: fixed VA and 32-byte slot layout, identical to the FPS DCB path
 * (PHU videoout_dcb_ring). ring_size @+0, write_idx @+4, slot[0] @+0xC. */
constexpr uint64_t kRingVa = 0xFE03B72ECULL;
constexpr uint32_t kRingOffSize = 0;
constexpr uint32_t kRingOffIdx = 4;
constexpr uint32_t kRingOffEntries = 0xC;
constexpr uint32_t kSlotBytes = 32;
constexpr uint32_t kMaxRing = 0x1000;

/* Byte offsets inside a slot that may carry the DCB GPU address; the probe
 * accepts whichever one points at bytes that parse as PM4. */
constexpr uint32_t kPtrCandidates[] = {0, 8, 0x10, 0x18};
/* Slot dword that may carry the DCB size in dwords (best effort). */
constexpr uint32_t kSlotSizeDwordIdx = 0x14 / 4;

constexpr uint32_t kScanCapDwords = 256u * 1024u; /* ~1 MiB walked per probe */
constexpr uint32_t kValidateDwords = 4096u;       /* cheap PM4 sanity pass */
constexpr uint32_t kMaxDcbSizeDwords = 4u * 1024u * 1024u;
constexpr int kSlotsToTry = 6;
constexpr uint32_t kPageSize = 0x1000u;

bool g_logged_once = false;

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

} // namespace

bool probe(pid_t pid, uint16_t out_w, uint16_t out_h, uint16_t *rw,
           uint16_t *rh) {
  if (pid <= 0 || rw == nullptr || rh == nullptr)
    return false;

  onion_proc_dmap_ctx ctx{};
  if (onion_proc_dmap_init(pid, &ctx) != 0)
    return false;

  uint32_t ring_size = 0, write_idx = 0;
  if (!read_u32(&ctx, kRingVa + kRingOffSize, &ring_size) ||
      !read_u32(&ctx, kRingVa + kRingOffIdx, &write_idx))
    return false;
  if (ring_size == 0 || ring_size > kMaxRing)
    return false;

  pm4::ScanConfig cfg;
  cfg.max_dwords = kScanCapDwords;
  pm4::ScanResult res;

  uint64_t dbg_va[kSlotsToTry] = {};
  uint32_t dbg_size[kSlotsToTry] = {};
  uint32_t dbg_slot[kSlotsToTry] = {};
  int hits = 0;

  const uint64_t entries = kRingVa + kRingOffEntries;
  DmapReader rdr{&ctx};

  for (int n = 0; n < kSlotsToTry && res.draws == 0; ++n) {
    const uint32_t slot =
        (write_idx + ring_size - 1u - static_cast<uint32_t>(n)) % ring_size;
    uint32_t sd[8] = {};
    if (!rdr(entries + static_cast<uint64_t>(slot) * kSlotBytes, sd, 8))
      continue;

    uint32_t size_dwords = sd[kSlotSizeDwordIdx];
    if (size_dwords == 0 || size_dwords > kMaxDcbSizeDwords)
      size_dwords = cfg.max_dwords;

    for (uint32_t off : kPtrCandidates) {
      uint64_t cand = 0;
      std::memcpy(&cand, reinterpret_cast<const uint8_t *>(sd) + off,
                  sizeof(cand));
      if (cand < kPageSize)
        continue;

      pm4::ScanResult validate;
      pm4::ScanConfig vcfg = cfg;
      vcfg.max_dwords = kValidateDwords;
      pm4::scan(cand, size_dwords, vcfg, validate, rdr);
      if (!validate.valid_pm4)
        continue;

      if (hits < kSlotsToTry) {
        dbg_va[hits] = cand;
        dbg_size[hits] = size_dwords;
        dbg_slot[hits] = slot;
      }
      ++hits;
      pm4::scan(cand, size_dwords, cfg, res, rdr);
      break; /* this slot resolved; move to the next slot */
    }
  }

  uint16_t w = 0, h = 0;
  const bool picked = pm4::pick_mode(res, out_w, out_h, &w, &h);

  if (!g_logged_once) {
    g_logged_once = true;
    LOG_INFO("render-probe: ring_size=%u write_idx=%u hits=%d draws=%u regw=%u "
             "ib=%u walked=%u valid=%d",
             ring_size, write_idx, hits, res.draws, res.reg_writes,
             res.ib_follows, res.dwords_walked, res.valid_pm4 ? 1 : 0);
    for (int n = 0; n < hits && n < kSlotsToTry; ++n)
      LOG_INFO("render-probe: dcb[%d] slot=%u va=0x%llx size_dw=%u", n,
               dbg_slot[n], static_cast<unsigned long long>(dbg_va[n]),
               dbg_size[n]);
    int shown = 0;
    for (const auto &v : res.votes) {
      LOG_INFO("render-probe: vote %ux%u x%u src=%u", v.w, v.h, v.count, v.src);
      if (++shown >= 8)
        break;
    }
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

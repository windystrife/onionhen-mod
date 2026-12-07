/* Copyright (C) 2026 OnionHEN Mod contributors — GPL-3.0-or-later.
 *
 * Pure logic of the DRAWS counter that reads the title's command stream from
 * outside the title (daemon_draw_scan.cpp). Header-only and allocation-light
 * so the host tests run the same code on synthetic memory.
 *
 * A frame of an Agc title is one logical command buffer: a short "kick" the
 * flip thread submits, whose last packet is an INDIRECT_BUFFER with the CHAIN
 * bit, then segment after segment, each ending in the next CHAIN link
 * (THIET-KE-STAT-UNIT-GTAVI.md §1, checked on GTA VI). The kick's address
 * only ever reaches the kernel (the IB packet is built on the stack and
 * ioctl'd), so the daemon finds kicks the other way round: every CHAIN link
 * in the title's memory whose own address lies in no other link's target is
 * the head of a chain, and the kick of a frame is such a head. Walking each
 * head and keeping the most draws gives the last frame that was fully
 * recorded; a frame still being recorded, or one whose kick slot was reused,
 * walks shorter.
 */
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace onion::draw_scan {

/** INDIRECT_BUFFER, type 3, three body dwords. Bit 1 (shader type) may be
 *  set on compute queues and is ignored. */
inline constexpr uint32_t kIbHeader = 0xC0023F00u;
inline constexpr uint32_t kIbHeaderMask = 0xFFFFFFFDu;
inline constexpr uint32_t kChainBit = 1u << 20;
inline constexpr uint32_t kSizeMask = 0xFFFFFu;
/** OnionSysStats::draw_state of a count the daemon read itself (the FG
 *  tool's line used 0x80, onion::fg_status::kDrawStateFgTool). */
inline constexpr uint8_t kDrawStateOwn = 0x40;
/** Lowest target taken as an address (the walker refuses below 0x1000). */
inline constexpr uint64_t kMinTarget = 0x10000u;

/** One CHAIN link found in memory: the IB packet at `src` continues the
 *  buffer at `target` for `dwords` dwords. */
struct Link {
  uint64_t src;
  uint64_t target;
  uint32_t dwords;
};

/** Decodes an INDIRECT_BUFFER with the CHAIN bit at w[0..3]. */
inline bool decode_chain(const uint32_t *w, uint64_t *target,
                         uint32_t *dwords) {
  if ((w[0] & kIbHeaderMask) != kIbHeader)
    return false;
  const uint32_t lo = w[1];
  const uint32_t hi = w[2];
  const uint32_t ctrl = w[3];
  if ((lo & 3u) != 0u || hi > 0xFFFFu || (ctrl & kChainBit) == 0u)
    return false;
  const uint32_t n = ctrl & kSizeMask;
  const uint64_t t = (static_cast<uint64_t>(hi) << 32) | lo;
  if (n == 0u || t < kMinTarget)
    return false;
  *target = t;
  *dwords = n;
  return true;
}

/**
 * Appends every CHAIN link in the `nd` dwords at `va` (dword-aligned) to
 * `out`, stopping once `out` holds `cap` links. A packet that would run past
 * the end of the block is not taken. Returns how many were added.
 */
inline size_t find_links(uint64_t va, const uint32_t *w, size_t nd,
                         std::vector<Link> &out, size_t cap) {
  size_t added = 0;
  for (size_t i = 0; i + 3 < nd; ++i) {
    if ((w[i] & kIbHeaderMask) != kIbHeader)
      continue;
    uint64_t t = 0;
    uint32_t d = 0;
    if (!decode_chain(w + i, &t, &d))
      continue;
    if (out.size() >= cap)
      break;
    out.push_back({va + static_cast<uint64_t>(i) * 4u, t, d});
    ++added;
  }
  return added;
}

/**
 * Target ranges of a set of links, for "is this address inside some chained
 * segment?" in O(log n): sorted by start with a running maximum of the ends,
 * so overlapping and nested ranges answer exactly.
 */
class TargetIndex {
public:
  void build(const std::vector<Link> &links) {
    starts_.clear();
    max_end_.clear();
    std::vector<std::pair<uint64_t, uint64_t>> r;
    r.reserve(links.size());
    for (const Link &l : links)
      r.emplace_back(l.target, l.target + static_cast<uint64_t>(l.dwords) * 4u);
    std::sort(r.begin(), r.end());
    starts_.reserve(r.size());
    max_end_.reserve(r.size());
    uint64_t m = 0;
    for (const auto &p : r) {
      m = std::max(m, p.second);
      starts_.push_back(p.first);
      max_end_.push_back(m);
    }
  }

  /** True when `a` lies in [target, target + 4*dwords) of some link. */
  bool contains(uint64_t a) const {
    const auto it = std::upper_bound(starts_.begin(), starts_.end(), a);
    if (it == starts_.begin())
      return false;
    const size_t k = static_cast<size_t>(it - starts_.begin()) - 1u;
    return max_end_[k] > a;
  }

  size_t size() const { return starts_.size(); }

private:
  std::vector<uint64_t> starts_;
  std::vector<uint64_t> max_end_;
};

/**
 * Heads: the links no other chain leads into (a link inside its own target,
 * a loop, is not one), one per target. In `links` order.
 */
inline std::vector<Link> find_heads(const std::vector<Link> &links,
                                    const TargetIndex &idx) {
  std::vector<Link> out;
  std::vector<uint64_t> seen;
  for (const Link &l : links) {
    if (idx.contains(l.src))
      continue;
    if (std::find(seen.begin(), seen.end(), l.target) != seen.end())
      continue;
    seen.push_back(l.target);
    out.push_back(l);
  }
  return out;
}

/** Median of the last up-to-three samples (0 when there are none). */
inline uint32_t median3(const uint32_t *s, int n) {
  if (n <= 0)
    return 0;
  if (n == 1)
    return s[0];
  if (n == 2)
    return std::max(s[0], s[1]);
  const uint32_t a = s[0], b = s[1], c = s[2];
  return std::max(std::min(a, b), std::min(std::max(a, b), c));
}

/**
 * Cheap test for "this sample is a PM4 command stream", used to pick the few
 * blocks worth a full read: reading all of a title's memory through DMAP runs
 * at ~45 MiB/s on the console (first run 12-07: 0.6 of 9.9 GiB in two
 * minutes), so the daemon reads a small sample of each 64 KiB block first.
 *
 * From some start in the first 16 dwords, at least kPm4MinPackets type-3
 * packets must follow back to back: header bits 7:2 clear, opcode not 0x00 or
 * 0xFF, body at most 256 dwords (type-2 fillers allowed between them). Random
 * data, textures and vertices almost never do that.
 */
inline constexpr int kPm4MinPackets = 6;

inline bool looks_pm4(const uint32_t *w, size_t n) {
  for (size_t start = 0; start < 16 && start < n; ++start) {
    size_t i = start;
    int packets = 0;
    while (i < n && packets < kPm4MinPackets) {
      const uint32_t h = w[i];
      const uint32_t type = h >> 30;
      if (type == 2u) {
        ++i;
        continue;
      }
      if (type != 3u || (h & 0xFCu) != 0u)
        break;
      const uint32_t op = (h >> 8) & 0xFFu;
      const uint32_t body = ((h >> 16) & 0x3FFFu) + 1u;
      if (op == 0x00u || op == 0xFFu || body > 256u)
        break;
      ++packets;
      i += 1u + body;
    }
    if (packets >= kPm4MinPackets)
      return true;
  }
  return false;
}

} // namespace onion::draw_scan

/* Copyright (C) 2026 OnionHEN Mod contributors — GPL-3.0-or-later.
 *
 * Draw calls per frame from the monotonic counters the onion_drawstat PRX keeps
 * in the title's process.
 *
 * The PRX counts; it never divides. It only knows how many draw packets it has
 * seen and how many command buffers they came in, both monotonic since it was
 * loaded. The daemon already polls the title's flip counter for FPS, so a
 * frame here is one flip: draws per frame = Δdraws / Δflips. That keeps all the
 * arithmetic out of the title's submit path and in a header the host tests can
 * drive with a synthetic timeline.
 *
 * Pure logic, header-only, no PS5 headers.
 */
#pragma once

#include <cstdint>

namespace onion::draws {

class Rate {
public:
  /* Enough flips for the ratio to mean something (a third of a second at
   * 30 fps). Below this the published value is held, not recomputed. */
  static constexpr uint64_t kMinFlips = 10;
  /* A poll gap this long means the title was suspended or the probe stopped:
   * take new marks instead of dividing across the gap. */
  static constexpr uint64_t kResyncNs = 10ull * 1000000000ull;
  /* How long a published value survives with no new flips (pause menu, load
   * screen) before it is dropped. */
  static constexpr uint64_t kHoldNs = 8ull * 1000000000ull;

  struct Out {
    bool valid = false;
    uint32_t per_frame = 0;     /* draw packets per flip */
    uint16_t submits = 0;       /* command buffers per flip */
    uint8_t multi_pct = 0;      /* share of draws whose count is in GPU memory */
  };

  void reset() { *this = Rate{}; }

  /**
   * One poll of the PRX counters plus the flip counter.
   *
   * Returns true when *out holds a value to publish — a freshly computed one,
   * or the last one while it is still inside kHoldNs.
   */
  bool on_poll(uint64_t now_ns, uint64_t draws, uint64_t multi,
               uint64_t submits, uint64_t flips, Out *out) {
    if (out == nullptr)
      return false;

    const bool went_back =
        have_ && (draws < draws_ || submits < submits_ || flips < flips_ ||
                  multi < multi_);
    const bool stale = have_ && now_ns > last_ns_ &&
                       now_ns - last_ns_ >= kResyncNs;
    if (!have_ || went_back || stale) {
      /* A reload of the PRX or a title restart invalidates the shown value. */
      if (went_back)
        last_ = Out{};
      mark(now_ns, draws, multi, submits, flips);
      *out = last_;
      return last_.valid && !expired(now_ns);
    }

    const uint64_t d_flips = flips - flips_;
    if (d_flips >= kMinFlips) {
      const uint64_t d_draws = draws - draws_;
      const uint64_t d_multi = multi - multi_;
      const uint64_t d_subs = submits - submits_;
      Out o;
      o.valid = true;
      o.per_frame = clamp_u32((d_draws + d_flips / 2) / d_flips);
      o.submits = clamp_u16((d_subs + d_flips / 2) / d_flips);
      o.multi_pct =
          d_draws > 0 ? static_cast<uint8_t>((d_multi * 100 + d_draws / 2) /
                                             d_draws)
                      : 0;
      last_ = o;
      last_pub_ns_ = now_ns;
      mark(now_ns, draws, multi, submits, flips);
      *out = last_;
      return true;
    }

    /* Not enough flips yet: keep the marks, hold what is on screen. */
    last_ns_ = now_ns;
    *out = last_;
    return last_.valid && !expired(now_ns);
  }

private:
  void mark(uint64_t now_ns, uint64_t draws, uint64_t multi, uint64_t submits,
            uint64_t flips) {
    have_ = true;
    draws_ = draws;
    multi_ = multi;
    submits_ = submits;
    flips_ = flips;
    last_ns_ = now_ns;
  }

  bool expired(uint64_t now_ns) const {
    return last_pub_ns_ == 0 ||
           (now_ns > last_pub_ns_ && now_ns - last_pub_ns_ > kHoldNs);
  }

  static uint32_t clamp_u32(uint64_t v) {
    return v > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(v);
  }
  static uint16_t clamp_u16(uint64_t v) {
    return v > 0xFFFFull ? static_cast<uint16_t>(0xFFFF)
                         : static_cast<uint16_t>(v);
  }

  bool have_ = false;
  uint64_t draws_ = 0, multi_ = 0, submits_ = 0, flips_ = 0;
  uint64_t last_ns_ = 0;
  uint64_t last_pub_ns_ = 0;
  Out last_{};
};

} // namespace onion::draws

/* Copyright (C) 2026 OnionHEN Mod contributors — GPL-3.0-or-later.
 *
 * Frame-time statistics from flip-counter polls. Pure logic, header-only, so
 * the host tests can drive it with synthetic timelines.
 *
 * The daemon polls the display flip counter every ~1 ms and calls
 * on_poll(now_ns, counter). When the counter advanced by k flips since the
 * last flip, the elapsed time is split evenly over those k intervals.
 */
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

namespace onion::fps {

class FrameStats {
public:
  static constexpr int kRing = 1024;              /* intervals kept */
  static constexpr uint64_t kResyncNs = 1000000000ull; /* gap => resync */
  static constexpr uint64_t kRecentNs = 500000000ull;  /* ft / fps window */
  static constexpr int kMinSamples = 30;

  struct Summary {
    bool valid = false;
    uint32_t samples = 0;
    float ft_ms = 0.f;
    float fps_max = 0.f;
    float low1_fps = 0.f;
    float low01_fps = 0.f;
    float p50_ms = 0.f;
    float p95_ms = 0.f;
    float p99_ms = 0.f;
    uint32_t stutter = 0;
  };

  void reset() { *this = FrameStats{}; }

  /** Feed one poll of the flip counter. */
  void on_poll(uint64_t now_ns, uint64_t counter) {
    if (!have_counter_) {
      have_counter_ = true;
      last_counter_ = counter;
      last_flip_ns_ = now_ns;
      return;
    }
    if (counter < last_counter_) { /* counter reset (display re-open) */
      last_counter_ = counter;
      last_flip_ns_ = now_ns;
      return;
    }
    const uint64_t frames = counter - last_counter_;
    if (frames == 0)
      return;
    last_counter_ = counter;
    const uint64_t elapsed = now_ns > last_flip_ns_ ? now_ns - last_flip_ns_ : 0;
    last_flip_ns_ = now_ns;
    if (elapsed == 0 || elapsed >= kResyncNs || frames > 64) {
      return; /* paused, loading or a stale first sample */
    }
    const float interval_ms =
        static_cast<float>(static_cast<double>(elapsed) / 1.0e6 /
                           static_cast<double>(frames));
    for (uint64_t i = 0; i < frames; ++i)
      push(interval_ms);
  }

  /** Recompute the published numbers; call at ~10 Hz. */
  Summary summarize() {
    Summary s;
    s.samples = static_cast<uint32_t>(count_);
    s.stutter = stutter_;
    if (count_ < kMinSamples) {
      s.fps_max = fps_max_;
      return s;
    }

    /* Mean frame time over the newest ~0.5 s. */
    double recent_sum = 0.0;
    int recent_n = 0;
    for (int i = 0; i < count_; ++i) {
      const float v = at_newest(i);
      recent_sum += v;
      ++recent_n;
      if (recent_sum >= static_cast<double>(kRecentNs) / 1.0e6)
        break;
    }
    s.ft_ms = static_cast<float>(recent_sum / recent_n);
    if (recent_sum >= static_cast<double>(kRecentNs) / 1.0e6 * 0.9) {
      const float fps_recent =
          static_cast<float>(1000.0 * recent_n / recent_sum);
      if (fps_recent > fps_max_)
        fps_max_ = fps_recent;
    }
    s.fps_max = fps_max_;

    std::array<float, kRing> tmp{};
    for (int i = 0; i < count_; ++i)
      tmp[static_cast<std::size_t>(i)] = at_newest(i);
    float *b = tmp.data();
    float *e = tmp.data() + count_;

    s.p50_ms = percentile(b, e, 0.50);
    s.p95_ms = percentile(b, e, 0.95);
    s.p99_ms = percentile(b, e, 0.99);
    median_ms_ = s.p50_ms;

    s.low1_fps = slowest_mean_fps(b, e, 0.01);
    s.low01_fps = slowest_mean_fps(b, e, 0.001);
    s.valid = true;
    return s;
  }

  int count() const { return count_; }

private:
  void push(float interval_ms) {
    if (count_ >= kMinSamples && median_ms_ > 0.f &&
        interval_ms > 2.0f * median_ms_ && interval_ms > median_ms_ + 8.0f)
      ++stutter_;
    ring_[static_cast<std::size_t>(head_)] = interval_ms;
    head_ = (head_ + 1) % kRing;
    if (count_ < kRing)
      ++count_;
  }

  float at_newest(int i) const {
    const int idx = (head_ - 1 - i + kRing * 2) % kRing;
    return ring_[static_cast<std::size_t>(idx)];
  }

  /* Nearest-rank percentile; reorders [b, e). */
  static float percentile(float *b, float *e, double q) {
    const long n = e - b;
    long k = static_cast<long>(q * static_cast<double>(n) + 0.5) - 1;
    k = std::clamp<long>(k, 0, n - 1);
    std::nth_element(b, b + k, e);
    return b[k];
  }

  /* 1000 / mean of the slowest frac of intervals (at least one); reorders. */
  static float slowest_mean_fps(float *b, float *e, double frac) {
    const long n = e - b;
    long k = static_cast<long>(static_cast<double>(n) * frac);
    k = std::clamp<long>(k, 1, n);
    std::nth_element(b, b + (k - 1), e, [](float x, float y) { return x > y; });
    double sum = 0.0;
    for (long i = 0; i < k; ++i)
      sum += b[i];
    const double mean = sum / static_cast<double>(k);
    return mean > 0.0 ? static_cast<float>(1000.0 / mean) : 0.f;
  }

  std::array<float, kRing> ring_{};
  int head_ = 0;
  int count_ = 0;
  bool have_counter_ = false;
  uint64_t last_counter_ = 0;
  uint64_t last_flip_ns_ = 0;
  float median_ms_ = 0.f;
  float fps_max_ = 0.f;
  uint32_t stutter_ = 0;
};

} // namespace onion::fps

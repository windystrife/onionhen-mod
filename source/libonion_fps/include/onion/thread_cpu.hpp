/* Copyright (C) 2026 OnionHEN Mod contributors — GPL-3.0-or-later.
 *
 * Per-thread CPU time of the running title, for the CPU THR / GAME CPU
 * overlay fields: the closest real numbers to Unreal's `stat unit` Game and
 * Draw on a title that is not Unreal (GTA VI is RAGE: it has no "game thread"
 * or "render thread" counter to read, so the Mod measures one).
 *
 * The daemon reads one kinfo_proc per thread of the title (sysctl
 * KERN_PROC_PID | KERN_PROC_INC_THREAD): thread id, name and ki_runtime, the
 * CPU time the thread has run so far, in microseconds. Two reads about a
 * second apart give each thread's share of one core over that second; times
 * the frame time that is the CPU time the thread spent per frame.
 *
 * What the number is, and is not:
 *  - busy time only: time a thread waits (GPU, lock, next frame) is not
 *    counted. Unreal's Game / Draw times also leave waits out, so the two are
 *    comparable in kind;
 *  - not the wall time of a pipeline stage: a thread that does 20 ms of work
 *    spread over a 33 ms frame shows 20 ms;
 *  - which RAGE thread does what is only known from the thread names, so the
 *    overlay shows the name next to the value instead of calling it "Game";
 *  - the kernel adds a running thread's current time slice only when it
 *    switches out, so a single read can lag by one slice. Over ~1 s that is a
 *    few percent at most for threads that block every frame.
 *
 * Pure logic, header-only, so the host tests can drive it.
 */
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace onion::thread_cpu {

/* ki_tdname (16) + ki_moretdname (3) + NUL. */
constexpr size_t kNameLen = 20;

struct ThreadSample {
  int32_t tid = 0;
  uint64_t runtime_us = 0;
  char name[kNameLen] = {};
};

struct ThreadLoad {
  int32_t tid = 0;
  float util = 0.f; /* share of one core over the interval, 0..1 */
  char name[kNameLen] = {};
};

struct Summary {
  bool valid = false;
  float interval_s = 0.f;
  uint32_t threads = 0;   /* threads present in both reads */
  float total_util = 0.f; /* all those threads, in cores */
  std::vector<ThreadLoad> top; /* busiest first */
};

/* Copies a kernel thread name into a NUL-terminated buffer of kNameLen.
 * ki_tdname holds the first 16 characters; a longer name continues in
 * ki_moretdname (FreeBSD fill_kinfo_thread). */
inline void join_name(char *out, const char *tdname, size_t tdname_size,
                      const char *more, size_t more_size) {
  size_t n = 0;
  size_t i = 0;
  for (; i < tdname_size && tdname[i] != '\0' && n + 1 < kNameLen; ++i)
    out[n++] = tdname[i];
  if (more != nullptr && tdname_size > 0 && i + 1 >= tdname_size) {
    for (size_t k = 0; k < more_size && more[k] != '\0' && n + 1 < kNameLen;
         ++k)
      out[n++] = more[k];
  }
  out[n] = '\0';
}

class Tracker {
public:
  static constexpr uint64_t kMinIntervalNs = 200000000ull;   /* 0.2 s */
  static constexpr uint64_t kMaxIntervalNs = 10000000000ull; /* 10 s */

  void reset() {
    prev_.clear();
    prev_ns_ = 0;
  }

  /* Feeds one full read of the title's threads taken at now_ns and returns
   * the loads since the previous read. Not valid on the first read, after a
   * gap longer than kMaxIntervalNs, or when nothing matched. A read sooner
   * than kMinIntervalNs after the previous one is ignored. */
  Summary update(uint64_t now_ns, std::vector<ThreadSample> cur,
                 size_t max_top) {
    Summary s;
    std::sort(cur.begin(), cur.end(),
              [](const ThreadSample &a, const ThreadSample &b) {
                return a.tid < b.tid;
              });
    if (prev_ns_ != 0 && now_ns > prev_ns_ &&
        now_ns - prev_ns_ < kMinIntervalNs)
      return s;
    if (prev_ns_ != 0 && now_ns > prev_ns_ &&
        now_ns - prev_ns_ <= kMaxIntervalNs) {
      const double dt_us = static_cast<double>(now_ns - prev_ns_) / 1000.0;
      std::vector<ThreadLoad> loads;
      loads.reserve(cur.size());
      size_t j = 0;
      for (const ThreadSample &c : cur) {
        while (j < prev_.size() && prev_[j].tid < c.tid)
          ++j;
        if (j == prev_.size() || prev_[j].tid != c.tid)
          continue; /* new thread: no baseline yet */
        if (c.runtime_us < prev_[j].runtime_us)
          continue; /* tid reused by a new thread */
        const double used =
            static_cast<double>(c.runtime_us - prev_[j].runtime_us);
        ThreadLoad l;
        l.tid = c.tid;
        l.util = static_cast<float>(used / dt_us);
        std::memcpy(l.name, c.name, kNameLen);
        l.name[kNameLen - 1] = '\0';
        s.total_util += l.util;
        loads.push_back(l);
      }
      s.threads = static_cast<uint32_t>(loads.size());
      s.interval_s = static_cast<float>(dt_us / 1.0e6);
      if (!loads.empty()) {
        std::stable_sort(loads.begin(), loads.end(),
                         [](const ThreadLoad &a, const ThreadLoad &b) {
                           return a.util > b.util;
                         });
        if (loads.size() > max_top)
          loads.resize(max_top);
        /* One slice of lag can push a busy thread just past one core. */
        for (ThreadLoad &l : loads)
          l.util = std::min(l.util, 1.0f);
        s.top = std::move(loads);
        s.valid = true;
      }
    }
    prev_ = std::move(cur);
    prev_ns_ = now_ns;
    return s;
  }

private:
  std::vector<ThreadSample> prev_;
  uint64_t prev_ns_ = 0;
};

/* Basis points of one core (0..10000), as published to ShellUI. */
inline uint16_t util_bp(float util) {
  if (!(util > 0.f))
    return 0;
  const float bp = util * 10000.f + 0.5f;
  return bp >= 10000.f ? 10000 : static_cast<uint16_t>(bp);
}

} // namespace onion::thread_cpu

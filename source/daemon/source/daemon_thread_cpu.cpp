/* Copyright (C) 2026 OnionHEN Mod contributors — GPL-3.0-or-later.
 *
 * Per-thread CPU time of the running title (CPU THREAD / GAME CPU fields).
 *
 * Source: one kinfo_proc per thread from sysctl KERN_PROC_PID |
 * KERN_PROC_INC_THREAD, the same sysctl the THREADS / RSS fields already read
 * for the whole process (daemon_stats.cpp), so no new privilege and nothing
 * written to the title. The PS5 kernel's kinfo_proc is 1096 bytes, the SDK's
 * 1088 (log 1202e); ki_numthreads and ki_rssize read correctly through the
 * SDK layout, so every field up to ki_tid does too. Records are walked with
 * the kernel's own ki_structsize.
 *
 * ki_runtime is what FreeBSD fills per thread for INC_THREAD reads
 * (fill_kinfo_thread, preferthread). If a firmware leaves it zero for every
 * thread, the per-thread rusage (user + system time) is used instead and the
 * log says so.
 */
#include "daemon_thread_cpu.hpp"

#include <onion/log.h>
#include <onion/overlay_stats.h>
#include <onion/thread_cpu.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <sys/user.h>
#include <vector>

namespace onion::daemon::thread_cpu {
namespace {

namespace tc = onion::thread_cpu;

constexpr uint64_t kNsPerSec = 1000000000ull;
constexpr size_t kLogTop = 6;
/* Full thread lists (names for calibration): menu, early and later play. */
constexpr uint64_t kFullDumpAtNs[] = {30ull * kNsPerSec, 180ull * kNsPerSec,
                                      600ull * kNsPerSec};
constexpr size_t kFullDumps = sizeof(kFullDumpAtNs) / sizeof(kFullDumpAtNs[0]);
constexpr uint64_t kTopLogGapNs = 60ull * kNsPerSec;
constexpr int kTopLogMax = 30;

struct State {
  pid_t pid = -1;
  uint64_t first_ns = 0;
  tc::Tracker tracker;
  size_t full_dumps = 0;
  uint64_t next_top_log_ns = 0;
  int top_logs = 0;
  bool src_logged = false;
  bool fail_logged = false;
};

State g_st;

uint64_t mono_ns() {
  timespec ts{};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<uint64_t>(ts.tv_sec) * kNsPerSec +
         static_cast<uint64_t>(ts.tv_nsec);
}

uint64_t tv_us(const struct timeval &tv) {
  if (tv.tv_sec < 0 || tv.tv_usec < 0)
    return 0;
  return static_cast<uint64_t>(tv.tv_sec) * 1000000ull +
         static_cast<uint64_t>(tv.tv_usec);
}

/* One read of all threads. *from_rusage: ki_runtime was zero everywhere. */
bool read_threads(pid_t pid, std::vector<tc::ThreadSample> *out,
                  int *structsize, bool *from_rusage) {
  int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID | KERN_PROC_INC_THREAD,
                static_cast<int>(pid)};
  size_t need = 0;
  if (sysctl(mib, 4, nullptr, &need, nullptr, 0) != 0 || need < sizeof(int))
    return false;
  /* Threads may start between the size query and the read. */
  need += need / 4 + 8192;
  std::vector<uint8_t> buf(need);
  size_t len = buf.size();
  if (sysctl(mib, 4, buf.data(), &len, nullptr, 0) != 0 || len < sizeof(int))
    return false;
  int ss = 0;
  std::memcpy(&ss, buf.data(), sizeof(ss));
  constexpr size_t kMinRecord = offsetof(struct kinfo_proc, ki_tid) + sizeof(lwpid_t);
  if (ss < static_cast<int>(kMinRecord) || ss > 16384)
    return false;
  *structsize = ss;
  const size_t stride = static_cast<size_t>(ss);
  const size_t n = len / stride;
  const size_t copy = std::min(stride, sizeof(struct kinfo_proc));

  out->clear();
  out->reserve(n);
  std::vector<uint64_t> ru;
  ru.reserve(n);
  uint64_t runtime_sum = 0;
  struct kinfo_proc ki;
  for (size_t i = 0; i < n; ++i) {
    std::memset(&ki, 0, sizeof(ki));
    std::memcpy(&ki, buf.data() + i * stride, copy);
    if (ki.ki_pid != pid)
      continue;
    tc::ThreadSample t;
    t.tid = static_cast<int32_t>(ki.ki_tid);
    t.runtime_us = ki.ki_runtime;
    tc::join_name(t.name, ki.ki_tdname, sizeof(ki.ki_tdname),
                  ki.ki_moretdname, sizeof(ki.ki_moretdname));
    runtime_sum += t.runtime_us;
    ru.push_back(stride >= sizeof(struct kinfo_proc)
                     ? tv_us(ki.ki_rusage.ru_utime) + tv_us(ki.ki_rusage.ru_stime)
                     : 0);
    out->push_back(t);
  }
  *from_rusage = false;
  if (runtime_sum == 0 && !out->empty()) {
    *from_rusage = true;
    for (size_t i = 0; i < out->size(); ++i)
      (*out)[i].runtime_us = ru[i];
  }
  return !out->empty();
}

/* Mean frame time the frame-stats worker publishes, 0 if none. */
float frame_ms() {
  OnionFrameStats fs{};
  if (onion_frame_stats_read(&fs) == 0 && fs.valid && fs.ft_ms > 0.f)
    return fs.ft_ms;
  return 0.f;
}

const char *name_or_dash(const char *n) { return n[0] ? n : "-"; }

void log_loads(const char *what, const tc::Summary &s, float ft) {
  char buf[512];
  size_t len = 0;
  buf[0] = '\0';
  for (size_t i = 0; i < s.top.size(); ++i) {
    const tc::ThreadLoad &l = s.top[i];
    int k;
    if (ft > 0.f)
      k = std::snprintf(buf + len, sizeof(buf) - len, " %s(%d) %.1f%% %.2fms",
                        name_or_dash(l.name), static_cast<int>(l.tid),
                        static_cast<double>(l.util * 100.f),
                        static_cast<double>(l.util * ft));
    else
      k = std::snprintf(buf + len, sizeof(buf) - len, " %s(%d) %.1f%%",
                        name_or_dash(l.name), static_cast<int>(l.tid),
                        static_cast<double>(l.util * 100.f));
    if (k <= 0 || static_cast<size_t>(k) >= sizeof(buf) - len)
      break;
    len += static_cast<size_t>(k);
    if (len > 380 || (i + 1) % 6 == 0 || i + 1 == s.top.size()) {
      LOG_INFO("thread-cpu: %s%s", what, buf);
      len = 0;
      buf[0] = '\0';
      what = "  ...";
    }
  }
}

} // namespace

bool probe(pid_t pid, OnionSysStats *rec) {
  if (pid <= 0 || rec == nullptr)
    return false;
  const uint64_t now = mono_ns();
  if (pid != g_st.pid) {
    g_st = State{};
    g_st.pid = pid;
    g_st.first_ns = now;
    g_st.next_top_log_ns = now + kTopLogGapNs;
  }

  std::vector<tc::ThreadSample> cur;
  int structsize = 0;
  bool from_rusage = false;
  if (!read_threads(pid, &cur, &structsize, &from_rusage)) {
    if (!g_st.fail_logged) {
      g_st.fail_logged = true;
      LOG_INFO("thread-cpu: per-thread sysctl failed for pid=%d",
               static_cast<int>(pid));
    }
    return false;
  }
  if (!g_st.src_logged) {
    g_st.src_logged = true;
    LOG_INFO("thread-cpu: pid=%d threads=%zu structsize=%d sdk=%zu src=%s",
             static_cast<int>(pid), cur.size(), structsize,
             sizeof(struct kinfo_proc), from_rusage ? "rusage" : "ki_runtime");
  }

  /* Keep every thread for the calibration dumps, publish the top ones. */
  const tc::Summary s = g_st.tracker.update(now, std::move(cur), 64);
  if (!s.valid)
    return false;

  rec->thr_count = static_cast<uint16_t>(std::min<uint32_t>(s.threads, 0xFFFFu));
  rec->thr_total_milli = static_cast<uint32_t>(s.total_util * 1000.f + 0.5f);
  for (size_t i = 0; i < ONION_SYS_THR_TOP; ++i) {
    if (i < s.top.size()) {
      rec->thr_util_bp[i] = tc::util_bp(s.top[i].util);
      std::snprintf(rec->thr_name[i], ONION_SYS_THR_NAME, "%s", s.top[i].name);
    } else {
      rec->thr_util_bp[i] = 0;
      rec->thr_name[i][0] = '\0';
    }
  }

  const uint64_t age = now - g_st.first_ns;
  if (g_st.full_dumps < kFullDumps && age >= kFullDumpAtNs[g_st.full_dumps]) {
    ++g_st.full_dumps;
    const float ft = frame_ms();
    LOG_INFO("thread-cpu: full list at %llus pid=%d n=%u total=%.2f cores "
             "ft=%.2fms interval=%.2fs",
             static_cast<unsigned long long>(age / kNsPerSec),
             static_cast<int>(pid), s.threads,
             static_cast<double>(s.total_util), static_cast<double>(ft),
             static_cast<double>(s.interval_s));
    log_loads("  ", s, ft);
  } else if (g_st.top_logs < kTopLogMax && now >= g_st.next_top_log_ns) {
    ++g_st.top_logs;
    g_st.next_top_log_ns = now + kTopLogGapNs;
    const float ft = frame_ms();
    tc::Summary t = s;
    if (t.top.size() > kLogTop)
      t.top.resize(kLogTop);
    char what[96];
    std::snprintf(what, sizeof(what), "top n=%u total=%.2f cores ft=%.2fms",
                  s.threads, static_cast<double>(s.total_util),
                  static_cast<double>(ft));
    log_loads(what, t, ft);
  }
  return true;
}

} // namespace onion::daemon::thread_cpu

/* OnionHEN Mod: per-thread CPU time of the title (CPU THREAD / GAME CPU).
 *
 * Synthetic thread reads; no PS5 involved. Thread names are made up. */
#include "test_harness.h"

#include <onion/overlay_fields.hpp>
#include <onion/overlay_stats.h>
#include <onion/thread_cpu.hpp>

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <vector>

namespace {

namespace tc = onion::thread_cpu;
namespace of = onion::overlay_fields;

constexpr uint64_t kSec = 1000000000ull;
constexpr uint64_t kMs = 1000000ull;

tc::ThreadSample th(int32_t tid, uint64_t runtime_us, const char *name) {
  tc::ThreadSample t;
  t.tid = tid;
  t.runtime_us = runtime_us;
  std::snprintf(t.name, sizeof(t.name), "%s", name);
  return t;
}

bool near(float a, float b) { return std::fabs(a - b) < 1e-3f; }

int test_first_read_then_loads() {
  tc::Tracker tr;
  std::vector<tc::ThreadSample> a = {th(102, 5000000, "Render"),
                                     th(101, 9000000, "Main"),
                                     th(103, 100, "Audio")};
  TEST_ASSERT_TRUE(!tr.update(10 * kSec, a, 3).valid);
  /* One second later: Main ran 640 ms, Render 540 ms, Audio 30 ms. */
  std::vector<tc::ThreadSample> b = {th(101, 9640000, "Main"),
                                     th(103, 30100, "Audio"),
                                     th(102, 5540000, "Render")};
  const tc::Summary s = tr.update(11 * kSec, b, 2);
  TEST_ASSERT_TRUE(s.valid);
  TEST_ASSERT_EQ_INT(3, static_cast<int>(s.threads));
  TEST_ASSERT_TRUE(near(s.total_util, 1.21f));
  TEST_ASSERT_TRUE(near(s.interval_s, 1.0f));
  TEST_ASSERT_EQ_INT(2, static_cast<int>(s.top.size()));
  TEST_ASSERT_EQ_INT(101, s.top[0].tid);
  TEST_ASSERT_TRUE(std::strcmp(s.top[0].name, "Main") == 0);
  TEST_ASSERT_TRUE(near(s.top[0].util, 0.64f));
  TEST_ASSERT_EQ_INT(102, s.top[1].tid);
  TEST_ASSERT_TRUE(near(s.top[1].util, 0.54f));
  return 0;
}

int test_new_and_reused_threads_skipped() {
  tc::Tracker tr;
  tr.update(0 + kSec, {th(1, 1000000, "A"), th(2, 2000000, "B")}, 8);
  /* tid 2 is now a new thread (runtime went down), tid 3 just started. */
  const tc::Summary s =
      tr.update(2 * kSec, {th(1, 1500000, "A"), th(2, 10, "B2"),
                           th(3, 400000, "C")},
                8);
  TEST_ASSERT_TRUE(s.valid);
  TEST_ASSERT_EQ_INT(1, static_cast<int>(s.threads));
  TEST_ASSERT_EQ_INT(1, s.top[0].tid);
  TEST_ASSERT_TRUE(near(s.top[0].util, 0.5f));
  /* The next read uses the new baselines of 2 and 3. */
  const tc::Summary t =
      tr.update(3 * kSec, {th(1, 1600000, "A"), th(2, 200010, "B2"),
                           th(3, 700000, "C")},
                8);
  TEST_ASSERT_EQ_INT(3, static_cast<int>(t.threads));
  TEST_ASSERT_EQ_INT(3, t.top[0].tid);
  TEST_ASSERT_TRUE(near(t.top[0].util, 0.3f));
  return 0;
}

int test_too_soon_and_gap() {
  tc::Tracker tr;
  tr.update(kSec, {th(1, 0, "A")}, 4);
  /* 100 ms later: ignored, the 1 s baseline stays. */
  TEST_ASSERT_TRUE(!tr.update(kSec + 100 * kMs, {th(1, 90000, "A")}, 4).valid);
  const tc::Summary s = tr.update(2 * kSec, {th(1, 250000, "A")}, 4);
  TEST_ASSERT_TRUE(s.valid);
  TEST_ASSERT_TRUE(near(s.top[0].util, 0.25f));
  /* A 30 s gap (title suspended): no value, the read becomes the baseline. */
  TEST_ASSERT_TRUE(!tr.update(32 * kSec, {th(1, 900000, "A")}, 4).valid);
  const tc::Summary t = tr.update(33 * kSec, {th(1, 1000000, "A")}, 4);
  TEST_ASSERT_TRUE(t.valid);
  TEST_ASSERT_TRUE(near(t.top[0].util, 0.1f));
  return 0;
}

int test_util_clamped_to_one_core() {
  tc::Tracker tr;
  tr.update(kSec, {th(7, 0, "Spin")}, 1);
  /* A slice credited late: 1.03 s of CPU in 1 s. */
  const tc::Summary s = tr.update(2 * kSec, {th(7, 1030000, "Spin")}, 1);
  TEST_ASSERT_TRUE(s.valid);
  TEST_ASSERT_TRUE(near(s.top[0].util, 1.0f));
  TEST_ASSERT_TRUE(near(s.total_util, 1.03f)); /* the total is not clamped */
  TEST_ASSERT_EQ_INT(10000, tc::util_bp(s.top[0].util));
  TEST_ASSERT_EQ_INT(6400, tc::util_bp(0.64f));
  TEST_ASSERT_EQ_INT(0, tc::util_bp(-1.f));
  TEST_ASSERT_EQ_INT(0, tc::util_bp(NAN));
  return 0;
}

int test_join_name() {
  char out[tc::kNameLen];
  char td[17];
  char more[4];

  std::memset(td, 0, sizeof(td));
  std::memcpy(td, "Main", 4);
  std::memcpy(more, "xyz", 4);
  tc::join_name(out, td, sizeof(td), more, sizeof(more));
  TEST_ASSERT_TRUE(std::strcmp(out, "Main") == 0); /* short: more ignored */

  std::memcpy(td, "0123456789abcdef", 17); /* 16 chars + NUL */
  tc::join_name(out, td, sizeof(td), more, sizeof(more));
  TEST_ASSERT_TRUE(std::strcmp(out, "0123456789abcdefxyz") == 0);

  std::memset(td, 'q', sizeof(td)); /* not terminated */
  std::memset(more, 0, sizeof(more));
  tc::join_name(out, td, sizeof(td), more, sizeof(more));
  TEST_ASSERT_EQ_INT(17, static_cast<int>(std::strlen(out)));

  std::memset(td, 0, sizeof(td));
  tc::join_name(out, td, sizeof(td), nullptr, 0);
  TEST_ASSERT_EQ_INT(0, static_cast<int>(std::strlen(out)));
  return 0;
}

int test_fields_registered() {
  const of::FieldInfo *thr = of::field_by_id("thr_cpu");
  const of::FieldInfo *game = of::field_by_id("game_cpu");
  TEST_ASSERT_TRUE(thr != nullptr && thr->field == of::kThrCpu);
  TEST_ASSERT_TRUE(game != nullptr && game->field == of::kGameCpu);
  TEST_ASSERT_TRUE(thr->source == of::Source::Sys);
  /* CPU THREAD needs the frame time, GAME CPU does not. */
  TEST_ASSERT_TRUE(of::mask_needs_frame_stats(of::bit(of::kThrCpu)));
  TEST_ASSERT_TRUE(!of::mask_needs_frame_stats(of::bit(of::kGameCpu)));
  TEST_ASSERT_TRUE(of::mask_needs_sys_stats(of::bit(of::kGameCpu)));
  /* Not on by default: existing configs and defaults stay as they were. */
  TEST_ASSERT_TRUE(!of::has(of::kDefaultDetailMask, of::kThrCpu));
  TEST_ASSERT_TRUE(!of::has(of::kDefaultBarMask, of::kGameCpu));
  /* The record keeps its size; the new fields sit in the old reserve. */
  TEST_ASSERT_EQ_INT(ONION_SYS_STATS_BYTES,
                     static_cast<int>(sizeof(OnionSysStats)));
  TEST_ASSERT_EQ_INT(0, static_cast<int>(offsetof(OnionSysStats,
                                                  thr_total_milli) % 4));
  return 0;
}

} // namespace

extern "C" int test_thread_cpu_suite(void) {
  int failures = 0;
  failures += onion_test_run("thread_cpu.first_read_then_loads",
                             test_first_read_then_loads);
  failures += onion_test_run("thread_cpu.new_and_reused_threads",
                             test_new_and_reused_threads_skipped);
  failures += onion_test_run("thread_cpu.too_soon_and_gap", test_too_soon_and_gap);
  failures += onion_test_run("thread_cpu.util_clamped",
                             test_util_clamped_to_one_core);
  failures += onion_test_run("thread_cpu.join_name", test_join_name);
  failures += onion_test_run("thread_cpu.fields_registered",
                             test_fields_registered);
  return failures;
}

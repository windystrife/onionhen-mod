/* OnionHEN Mod: field registry, [overlay] layout/field keys, frame-time
 * statistics and the stats shm record layouts. */
#include "test_harness.h"

#include <onion/frame_stats.hpp>
#include <onion/overlay_fields.hpp>
#include <onion/overlay_stats.h>
#include <onion/settings.hpp>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

namespace {

namespace of = onion::overlay_fields;

bool near(float a, float b, float eps) { return std::fabs(a - b) <= eps; }

int test_registry_ids_unique_and_ordered() {
  for (int i = 0; i < of::kFieldCount; ++i) {
    TEST_ASSERT_EQ_INT(i, of::kFields[i].field);
    TEST_ASSERT_TRUE(of::field_by_id(of::kFields[i].id) == &of::kFields[i]);
    for (int j = i + 1; j < of::kFieldCount; ++j)
      TEST_ASSERT_TRUE(std::strcmp(of::kFields[i].id, of::kFields[j].id) != 0);
  }
  TEST_ASSERT_TRUE(of::field_by_id("nope") == nullptr);
  TEST_ASSERT_TRUE(of::kFieldCount <= 64);
  return 0;
}

int test_mask_parse_and_serialize() {
  const uint64_t m = of::parse_mask("fps, ft ,bogus,cpu_temp,,net", 0);
  TEST_ASSERT_EQ_U64(of::bit(of::kFps) | of::bit(of::kFt) |
                         of::bit(of::kCpuTemp) | of::bit(of::kNet),
                     m);
  /* The macro keeps a raw pointer, so hold the strings in locals. */
  const std::string csv = of::serialize_mask(m);
  TEST_ASSERT_STREQ("fps,ft,cpu_temp,net", csv.c_str());
  TEST_ASSERT_EQ_U64(0, of::parse_mask("none", 7));
  TEST_ASSERT_EQ_U64(0, of::parse_mask("", 7));
  TEST_ASSERT_EQ_U64(7, of::parse_mask(nullptr, 7));
  const std::string none = of::serialize_mask(0);
  TEST_ASSERT_STREQ("none", none.c_str());
  TEST_ASSERT_EQ_U64(
      of::kDefaultDetailMask,
      of::parse_mask(of::serialize_mask(of::kDefaultDetailMask).c_str(), 0));
  return 0;
}

int test_layout_selects_mask() {
  TEST_ASSERT_EQ_INT(of::kLayoutDetail, of::parse_layout("detail", 0));
  TEST_ASSERT_EQ_INT(of::kLayoutFps, of::parse_layout("fps", 0));
  TEST_ASSERT_EQ_INT(of::kLayoutDetail, of::parse_layout("1", 0));
  TEST_ASSERT_EQ_INT(of::kLayoutBar, of::parse_layout("weird", of::kLayoutBar));
  TEST_ASSERT_EQ_U64(1, of::active_mask(of::kLayoutBar, 1, 2));
  TEST_ASSERT_EQ_U64(2, of::active_mask(of::kLayoutDetail, 1, 2));
  TEST_ASSERT_EQ_U64(of::kFpsLayoutMask, of::active_mask(of::kLayoutFps, 1, 2));
  TEST_ASSERT_TRUE(of::mask_needs_fps(of::bit(of::kFt)));
  TEST_ASSERT_TRUE(of::mask_needs_frame_stats(of::bit(of::kLow1)));
  TEST_ASSERT_TRUE(!of::mask_needs_frame_stats(of::bit(of::kCpuTemp)));
  TEST_ASSERT_TRUE(of::mask_needs_sys_stats(of::bit(of::kPwr)));
  TEST_ASSERT_TRUE(!of::mask_needs_sys_stats(of::bit(of::kFan)));
  return 0;
}

int test_settings_keys_roundtrip() {
  const onion::Settings d{};
  TEST_ASSERT_EQ_INT(of::kLayoutBar, d.overlay_layout);
  TEST_ASSERT_EQ_U64(of::kDefaultBarMask, d.overlay_bar_fields);
  TEST_ASSERT_EQ_U64(of::kDefaultDetailMask, d.overlay_detail_fields);

  onion::Settings s{};
  s.overlay_layout = of::kLayoutDetail;
  s.overlay_bar_fields = of::bit(of::kFps) | of::bit(of::kPwr);
  s.overlay_detail_fields = 0;
  const std::string ini = onion::settings_serialize(s);
  TEST_ASSERT_TRUE(ini.find("layout=detail") != std::string::npos);
  TEST_ASSERT_TRUE(ini.find("bar_fields=fps,pwr") != std::string::npos);
  TEST_ASSERT_TRUE(ini.find("detail_fields=none") != std::string::npos);

  char path[] = "/tmp/onion-overlay-mod-XXXXXX";
  const int fd = mkstemp(path);
  TEST_ASSERT_TRUE(fd >= 0);
  FILE *f = fdopen(fd, "wb");
  TEST_ASSERT_TRUE(f != nullptr);
  std::fwrite(ini.data(), 1, ini.size(), f);
  std::fclose(f);
  onion::Settings back{};
  const bool loaded = onion::settings_load_file(path, &back);
  std::remove(path);
  TEST_ASSERT_TRUE(loaded);
  TEST_ASSERT_EQ_INT(s.overlay_layout, back.overlay_layout);
  TEST_ASSERT_EQ_U64(s.overlay_bar_fields, back.overlay_bar_fields);
  TEST_ASSERT_EQ_U64(s.overlay_detail_fields, back.overlay_detail_fields);

  const auto diff = onion::settings_diff_kv(d, s);
  int hits = 0;
  for (const auto &kv : diff)
    if (kv.key == "overlay.layout" || kv.key == "overlay.bar_fields" ||
        kv.key == "overlay.detail_fields")
      ++hits;
  TEST_ASSERT_EQ_INT(3, hits);
  onion::Settings applied = d;
  TEST_ASSERT_TRUE(onion::settings_apply_kv_pairs(&applied, diff));
  TEST_ASSERT_EQ_INT(s.overlay_layout, applied.overlay_layout);
  TEST_ASSERT_EQ_U64(s.overlay_bar_fields, applied.overlay_bar_fields);
  TEST_ASSERT_EQ_U64(s.overlay_detail_fields, applied.overlay_detail_fields);
  return 0;
}

int test_frame_stats_percentiles_and_stutter() {
  onion::fps::FrameStats fs;
  uint64_t t = 1000000000ull, counter = 100;
  fs.on_poll(t, counter);
  /* 600 frames at 60 fps; every 50th frame takes 50 ms. */
  for (int i = 1; i <= 600; ++i) {
    const double ms = (i % 50 == 0) ? 50.0 : 1000.0 / 60.0;
    t += static_cast<uint64_t>(ms * 1e6);
    fs.on_poll(t, ++counter);
    if (i == 100)
      (void)fs.summarize(); /* learns the median used for stutter */
  }
  const auto s = fs.summarize();
  TEST_ASSERT_TRUE(s.valid);
  TEST_ASSERT_EQ_INT(600, static_cast<int>(s.samples));
  TEST_ASSERT_TRUE(near(s.p50_ms, 16.667f, 0.01f));
  TEST_ASSERT_TRUE(near(s.p99_ms, 50.0f, 0.01f));
  TEST_ASSERT_TRUE(near(s.low1_fps, 20.0f, 0.01f));
  TEST_ASSERT_TRUE(near(s.low01_fps, 20.0f, 0.01f));
  TEST_ASSERT_EQ_INT(10, static_cast<int>(s.stutter));
  TEST_ASSERT_TRUE(s.ft_ms > 16.0f && s.ft_ms < 20.0f);
  TEST_ASSERT_TRUE(s.fps_max > 50.0f && s.fps_max < 61.0f);
  return 0;
}

int test_frame_stats_split_and_resync() {
  onion::fps::FrameStats two;
  two.on_poll(0, 0);
  for (int i = 1; i <= 40; ++i)
    two.on_poll(static_cast<uint64_t>(i) * 33333333ull,
                static_cast<uint64_t>(i) * 2ull);
  const auto s = two.summarize();
  TEST_ASSERT_TRUE(s.valid);
  TEST_ASSERT_TRUE(near(s.p50_ms, 16.667f, 0.01f));

  onion::fps::FrameStats gap;
  gap.on_poll(0, 0);
  gap.on_poll(5000000000ull, 1);
  TEST_ASSERT_EQ_INT(0, gap.count());
  return 0;
}

int test_stats_record_layout() {
  TEST_ASSERT_EQ_INT(128, static_cast<int>(sizeof(OnionFrameStats)));
  TEST_ASSERT_EQ_INT(320, static_cast<int>(sizeof(OnionSysStats)));
  TEST_ASSERT_EQ_INT(0, static_cast<int>(offsetof(OnionSysStats, unix_ns) % 8));
  TEST_ASSERT_EQ_INT(
      0, static_cast<int>(offsetof(OnionSysStats, game_rss_bytes) % 8));
  TEST_ASSERT_EQ_INT(0, static_cast<int>(offsetof(OnionSysStats, uptime_s) % 8));
  return 0;
}

int test_gtavi_only_fields() {
  /* GTA VI is matched by the full title ID, also inside a 16-byte record. */
  TEST_ASSERT_TRUE(of::title_is_gtavi("PPSA38500"));
  const char record_tid[16] = {'P', 'P', 'S', 'A', '3', '8', '5', '0', '0'};
  TEST_ASSERT_TRUE(of::title_is_gtavi(record_tid));
  TEST_ASSERT_TRUE(!of::title_is_gtavi("PPSA38501"));
  TEST_ASSERT_TRUE(!of::title_is_gtavi("PPSA3850"));
  TEST_ASSERT_TRUE(!of::title_is_gtavi("PPSA385000"));
  TEST_ASSERT_TRUE(!of::title_is_gtavi(""));
  TEST_ASSERT_TRUE(!of::title_is_gtavi(nullptr));
  /* Everything from the FG tool's status line is GTA VI only, plus GPU MHz;
   * the fields OnionHEN reads itself are not. */
  TEST_ASSERT_EQ_U64(of::kFgStatusFieldsMask,
                     of::kGtaViOnlyFieldsMask & of::kFgStatusFieldsMask);
  TEST_ASSERT_TRUE(of::gtavi_only(of::kUps));
  /* DRAWS is counted by the daemon in every title since 12-07. */
  TEST_ASSERT_TRUE(!of::gtavi_only(of::kDraws));
  TEST_ASSERT_TRUE(of::gtavi_only(of::kPrims));
  TEST_ASSERT_TRUE(of::gtavi_only(of::kGpuMhz));
  TEST_ASSERT_TRUE(!of::gtavi_only(of::kFps));
  TEST_ASSERT_TRUE(!of::gtavi_only(of::kApuW));
  TEST_ASSERT_TRUE(!of::gtavi_only(of::kRender));
  TEST_ASSERT_TRUE(!of::gtavi_only(of::kCpuTemp));
  return 0;
}

} // namespace

extern "C" int test_overlay_mod_suite(void) {
  int failures = 0;
  failures += onion_test_run("overlay_mod.registry",
                             test_registry_ids_unique_and_ordered);
  failures += onion_test_run("overlay_mod.mask_parse_serialize",
                             test_mask_parse_and_serialize);
  failures += onion_test_run("overlay_mod.layout_mask", test_layout_selects_mask);
  failures += onion_test_run("overlay_mod.settings_roundtrip",
                             test_settings_keys_roundtrip);
  failures += onion_test_run("overlay_mod.frame_stats",
                             test_frame_stats_percentiles_and_stutter);
  failures += onion_test_run("overlay_mod.frame_stats_split_resync",
                             test_frame_stats_split_and_resync);
  failures += onion_test_run("overlay_mod.gtavi_only", test_gtavi_only_fields);
  failures += onion_test_run("overlay_mod.record_layout",
                             test_stats_record_layout);
  return failures;
}

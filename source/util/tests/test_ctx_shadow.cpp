/* OnionHEN Mod: GPU context-register shadow decoder and RENDER picker.
 *
 * Fixtures are the register values read from two GTA VI gameplay dumps of the
 * libSceAgcDriver shadow at 0xFE0008000 (2026-12-02): one 1280x720 pass and
 * one 2560x1440 pass. No PS5 or GPU is involved. */
#include "test_harness.h"

#include <onion/ctx_shadow.hpp>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

namespace {

namespace cs = onion::ctx_shadow;

constexpr uint64_t kSec = 1000000000ull;

uint32_t f32_bits(float f) {
  uint32_t b;
  std::memcpy(&b, &f, sizeof(b));
  return b;
}

struct Regs {
  uint32_t depth_xy, scr_tl, scr_br, vsc_tl, vsc_br;
  uint32_t vport[6];
};

/* rdump-2.bin: 2560x1440 */
constexpr Regs kDump2 = {0x059f09ffu, 0u, 0x05a00a00u, 0x80000000u, 0x05a00a00u,
                         {0x44a00000u, 0x44a00000u, 0xc4340000u, 0x44340000u,
                          0x3f800000u, 0u}};
/* rdump-1.bin: 1280x720 */
constexpr Regs kDump1 = {0x02cf04ffu, 0u, 0x02d00500u, 0x80000000u, 0x02d00500u,
                         {0x44200000u, 0x44200000u, 0xc3b40000u, 0x43b40000u,
                          0x3f800000u, 0u}};

std::vector<uint32_t> shadow(const Regs &r) {
  std::vector<uint32_t> s(cs::kShadowDwords, 0u);
  s[cs::kRegDbDepthSizeXy] = r.depth_xy;
  s[cs::kRegScreenScissorTl] = r.scr_tl;
  s[cs::kRegScreenScissorBr] = r.scr_br;
  s[cs::kRegVportScissor0Tl] = r.vsc_tl;
  s[cs::kRegVportScissor0Br] = r.vsc_br;
  for (uint32_t k = 0; k < 6; ++k)
    s[cs::kRegVportXscale + k] = r.vport[k];
  return s;
}

cs::Sample decode(const std::vector<uint32_t> &s) {
  return cs::decode(s.data(), s.size());
}

/* A valid sample of w x h (depth flag as given). */
cs::Sample sample(uint16_t w, uint16_t h, bool depth) {
  cs::Sample s;
  s.valid = true;
  s.depth = depth;
  s.w = w;
  s.h = h;
  return s;
}

void add_n(cs::Window &win, const cs::Sample &s, int n, uint64_t t) {
  for (int i = 0; i < n; ++i)
    win.add(s, t);
}

int test_decode_dump2() {
  const cs::Sample s = decode(shadow(kDump2));
  TEST_ASSERT_TRUE(s.valid);
  TEST_ASSERT_TRUE(s.depth);
  TEST_ASSERT_EQ_INT(2560, s.w);
  TEST_ASSERT_EQ_INT(1440, s.h);
  return 0;
}

int test_decode_dump1() {
  const cs::Sample s = decode(shadow(kDump1));
  TEST_ASSERT_TRUE(s.valid);
  TEST_ASSERT_TRUE(s.depth);
  TEST_ASSERT_EQ_INT(1280, s.w);
  TEST_ASSERT_EQ_INT(720, s.h);
  return 0;
}

int test_decode_rejects_torn() {
  /* 2560x1440 viewport with both scissors still at 1280x720. */
  Regs r = kDump1;
  std::memcpy(r.vport, kDump2.vport, sizeof(r.vport));
  TEST_ASSERT_TRUE(!decode(shadow(r)).valid);
  return 0;
}

int test_decode_vport_scissor_fallback() {
  /* Screen scissor left at the maximum; viewport scissor 0 agrees. */
  Regs r = kDump2;
  r.scr_br = 0x40004000u;
  const cs::Sample s = decode(shadow(r));
  TEST_ASSERT_TRUE(s.valid);
  TEST_ASSERT_EQ_INT(2560, s.w);
  /* Neither scissor agrees. */
  r.vsc_br = 0x40004000u;
  TEST_ASSERT_TRUE(!decode(shadow(r)).valid);
  return 0;
}

int test_decode_rejects_partial_and_nan() {
  Regs r = kDump2;
  r.vport[1] = f32_bits(1380.0f); /* XOFFSET != XSCALE: not at the origin */
  TEST_ASSERT_TRUE(!decode(shadow(r)).valid);
  r = kDump2;
  r.vport[0] = f32_bits(std::numeric_limits<float>::quiet_NaN());
  TEST_ASSERT_TRUE(!decode(shadow(r)).valid);
  r = kDump2;
  r.vport[0] = r.vport[1] = f32_bits(std::numeric_limits<float>::infinity());
  TEST_ASSERT_TRUE(!decode(shadow(r)).valid);
  /* Short buffer. */
  const std::vector<uint32_t> s = shadow(kDump2);
  TEST_ASSERT_TRUE(!cs::decode(s.data(), cs::kShadowDwords - 1).valid);
  TEST_ASSERT_TRUE(!cs::decode(nullptr, cs::kShadowDwords).valid);
  return 0;
}

int test_decode_depth_mismatch() {
  Regs r = kDump2;
  r.depth_xy = kDump1.depth_xy; /* stale depth size from another pass */
  const cs::Sample s = decode(shadow(r));
  TEST_ASSERT_TRUE(s.valid);
  TEST_ASSERT_TRUE(!s.depth);
  return 0;
}

int test_pick_scene_pass() {
  /* Full, half and quarter resolution passes of one frame. */
  cs::Window win(3 * kSec);
  add_n(win, sample(1280, 720, true), 9, kSec);
  add_n(win, sample(2560, 1440, true), 5, kSec);
  add_n(win, sample(640, 360, true), 3, kSec);
  uint16_t w = 0, h = 0;
  TEST_ASSERT_TRUE(win.pick(3840, 2160, kSec, &w, &h));
  TEST_ASSERT_EQ_INT(2560, w);
  TEST_ASSERT_EQ_INT(1440, h);
  return 0;
}

int test_pick_rejects_other_aspect() {
  /* A square shadow map is larger than the scene pass but not 16:9. */
  cs::Window win(3 * kSec);
  add_n(win, sample(2048, 2048, true), 10, kSec);
  add_n(win, sample(2560, 1440, true), 3, kSec);
  uint16_t w = 0, h = 0;
  TEST_ASSERT_TRUE(win.pick(3840, 2160, kSec, &w, &h));
  TEST_ASSERT_EQ_INT(2560, w);
  /* Output unknown: 16:9 assumed, no cap. */
  TEST_ASSERT_TRUE(win.pick(0, 0, kSec, &w, &h));
  TEST_ASSERT_EQ_INT(2560, w);
  return 0;
}

int test_pick_native_only_when_alone() {
  cs::Window win(3 * kSec);
  add_n(win, sample(3840, 2160, true), 4, kSec);
  uint16_t w = 0, h = 0;
  TEST_ASSERT_TRUE(win.pick(3840, 2160, kSec, &w, &h));
  TEST_ASSERT_EQ_INT(3840, w);
  add_n(win, sample(1920, 1080, true), 4, kSec);
  TEST_ASSERT_TRUE(win.pick(3840, 2160, kSec, &w, &h));
  TEST_ASSERT_EQ_INT(1920, w);
  TEST_ASSERT_EQ_INT(1080, h);
  return 0;
}

int test_pick_prefers_depth() {
  /* A larger pass without a matching depth target (post / upscale step). */
  cs::Window win(3 * kSec);
  add_n(win, sample(3200, 1800, false), 6, kSec);
  add_n(win, sample(2560, 1440, true), 4, kSec);
  uint16_t w = 0, h = 0;
  TEST_ASSERT_TRUE(win.pick(3840, 2160, kSec, &w, &h));
  TEST_ASSERT_EQ_INT(2560, w);
  /* No depth-matched pass at all: the largest one below the output. */
  cs::Window win2(3 * kSec);
  add_n(win2, sample(3200, 1800, false), 6, kSec);
  add_n(win2, sample(1600, 900, false), 6, kSec);
  TEST_ASSERT_TRUE(win2.pick(3840, 2160, kSec, &w, &h));
  TEST_ASSERT_EQ_INT(3200, w);
  return 0;
}

int test_pick_min_hits_and_expiry() {
  cs::Window win(3 * kSec);
  uint16_t w = 0, h = 0;
  win.add(sample(2560, 1440, true), kSec);
  TEST_ASSERT_TRUE(!win.pick(3840, 2160, kSec, &w, &h)); /* one hit */
  win.add(sample(2560, 1440, true), kSec);
  TEST_ASSERT_TRUE(win.pick(3840, 2160, kSec, &w, &h));
  TEST_ASSERT_TRUE(!win.pick(3840, 2160, 5 * kSec, &w, &h)); /* expired */
  /* A new sample drops the expired entry from the window. */
  win.add(sample(1920, 1080, true), 5 * kSec);
  TEST_ASSERT_EQ_INT(1, static_cast<int>(win.size()));
  /* Invalid samples are ignored. */
  win.add(cs::Sample{}, 5 * kSec);
  TEST_ASSERT_EQ_INT(1, static_cast<int>(win.size()));
  return 0;
}

int test_window_keeps_newest() {
  cs::Window win(100 * kSec);
  for (int i = 0; i < 20; ++i)
    add_n(win, sample(static_cast<uint16_t>(160 * (i + 1)),
                      static_cast<uint16_t>(90 * (i + 1)), true),
          2, static_cast<uint64_t>(i + 1) * kSec);
  TEST_ASSERT_EQ_INT(static_cast<int>(cs::Window::kMax),
                     static_cast<int>(win.size()));
  uint16_t w = 0, h = 0;
  /* Largest 16:9 below 3840x2160 among the newest 16 (i = 4..19). */
  TEST_ASSERT_TRUE(win.pick(3840, 2160, 20 * kSec, &w, &h));
  TEST_ASSERT_EQ_INT(3200, w);
  TEST_ASSERT_EQ_INT(1800, h);
  return 0;
}

} // namespace

extern "C" int test_ctx_shadow_suite(void) {
  int failures = 0;
  failures += onion_test_run("ctx_shadow.decode_dump2", test_decode_dump2);
  failures += onion_test_run("ctx_shadow.decode_dump1", test_decode_dump1);
  failures +=
      onion_test_run("ctx_shadow.rejects_torn", test_decode_rejects_torn);
  failures += onion_test_run("ctx_shadow.vport_scissor_fallback",
                             test_decode_vport_scissor_fallback);
  failures += onion_test_run("ctx_shadow.rejects_partial_nan",
                             test_decode_rejects_partial_and_nan);
  failures +=
      onion_test_run("ctx_shadow.depth_mismatch", test_decode_depth_mismatch);
  failures += onion_test_run("ctx_shadow.pick_scene_pass", test_pick_scene_pass);
  failures += onion_test_run("ctx_shadow.pick_other_aspect",
                             test_pick_rejects_other_aspect);
  failures += onion_test_run("ctx_shadow.pick_native",
                             test_pick_native_only_when_alone);
  failures +=
      onion_test_run("ctx_shadow.pick_prefers_depth", test_pick_prefers_depth);
  failures += onion_test_run("ctx_shadow.min_hits_expiry",
                             test_pick_min_hits_and_expiry);
  failures +=
      onion_test_run("ctx_shadow.window_keeps_newest", test_window_keeps_newest);
  return failures;
}

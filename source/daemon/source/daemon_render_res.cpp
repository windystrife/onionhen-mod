/* Copyright (C) 2026 OnionHEN Mod contributors — GPL-3.0-or-later.
 *
 * Internal 3D render-resolution probe (RENDER overlay field).
 *
 * Source: the GPU context-register shadow libSceAgcDriver keeps in the game's
 * user memory at 0xFE0008000 (see onion/ctx_shadow.hpp). The daemon reads it,
 * read-only, through DMAP: it issues no ioctl and never writes the game
 * process.
 *
 * How we got here (FW 10.40, GTA VI PPSA38500, 2026-12-02):
 *  - Graphics DCB addresses never reach user memory: libSceAgcDriver builds
 *    the INDIRECT_BUFFER packet {0xC0023F00, va, size} on the stack and hands
 *    it to the kernel by ioctl 0xC0108102, so scanning the command stream from
 *    outside the game is not possible.
 *  - The +0x8000 area of the driver's fixed 2 MiB block (0xFE0000000) is the
 *    context-register shadow: GFX10 context register R at +R*4. Two dumps of
 *    the 4 MiB window hold exactly one full-screen viewport, there, with the
 *    screen scissor, viewport scissor 0 and depth size agreeing (1280x720 and
 *    2560x1440).
 *
 * The shadow holds the last pass bound, so each probe reads it in a short
 * burst spread over a few frames, a 3 s window picks the 3D scene pass (bound
 * depth target of the same size) and the tracker holds that value through
 * menus and short gaps (first hardware run 1202f: the window-only pick jumped
 * between blur-chain extents in the pause menu).
 */
#include "daemon_render_res.hpp"

#include <onion/ctx_shadow.hpp>
#include <onion/log.h>
#include <onion/proc_dmap.h>

#include <ps5/kernel.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <unistd.h>

namespace onion::daemon::render_res {
namespace {

namespace cs = onion::ctx_shadow;

constexpr uint64_t kNsPerSec = 1000000000ull;

/* Burst per probe (the stats thread calls probe() once a second): 24 reads
 * 4 ms apart, ~100 ms, about three frames at 30 fps. */
constexpr int kBurstSamples = 24;
constexpr useconds_t kBurstGapUs = 4000;
constexpr uint64_t kWindowNs = 3ull * kNsPerSec;
/* A smaller scene pass replaces the shown one only after the shown one has
 * not been seen for this long. */
constexpr uint64_t kHoldNs = 10ull * kNsPerSec;

/* Calibration log. */
constexpr uint64_t kDiagFirstNs = 15ull * kNsPerSec; /* let the title boot */
constexpr uint64_t kDiagGapNs = 30ull * kNsPerSec;
constexpr int kDiagMaxLogs = 4;
constexpr int kPickLogMax = 24;
constexpr uint64_t kSummaryGapNs = 60ull * kNsPerSec;
constexpr int kSummaryMaxLogs = 30;
constexpr size_t kLogCands = 6;

/* libSceAgcDriver global (.bss, FW 10.40) — only logged, for other firmware. */
constexpr uint64_t kDrvGlobalOff = 0x22908u;

constexpr uint32_t kShadowBytes = cs::kShadowDwords * 4u;
static_assert((cs::kShadowVa & 0xFFFu) == 0 && kShadowBytes <= 0x1000u,
              "the shadow registers read must sit in one page");

struct State {
  pid_t pid = -1;
  uint64_t first_ns = 0;
  uint64_t next_diag_ns = 0;
  int diag_logs = 0;
  int pick_logs = 0;
  uint64_t next_summary_ns = 0;
  int summary_logs = 0;
  bool drv_logged = false;
  uint16_t last_w = 0, last_h = 0;
  uint64_t reads = 0, read_fail = 0, valid = 0, depth = 0;
  uint32_t raw[cs::kShadowDwords] = {};
  bool have_raw = false;
  cs::Tracker tr{kWindowNs, kHoldNs};
};

State g_st;

uint64_t mono_ns() {
  timespec ts{};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<uint64_t>(ts.tv_sec) * kNsPerSec +
         static_cast<uint64_t>(ts.tv_nsec);
}

/* Driver module base in the game process (0 if not loaded). */
uint64_t driver_base(pid_t pid) {
  uint32_t handle = 0;
  if (kernel_dynlib_handle(pid, "libSceAgcDriver.sprx", &handle) != 0 ||
      handle == 0)
    return 0;
  const intptr_t base = kernel_dynlib_mapbase_addr(pid, handle);
  return base > 0 ? static_cast<uint64_t>(base) : 0;
}

void log_driver(pid_t pid, onion_proc_dmap_ctx *ctx) {
  const uint64_t base = driver_base(pid);
  if (base == 0) {
    LOG_INFO("render-probe: libSceAgcDriver.sprx not found in title");
    return;
  }
  uint32_t g[0x48] = {}; /* global +0x00..+0x120 */
  uint64_t phys = 0;
  const bool ok =
      onion_proc_translate(ctx, base + kDrvGlobalOff, &phys, nullptr) == 0 &&
      onion_proc_copyout_phys(ctx, phys, g, sizeof(g)) == 0;
  LOG_INFO("render-probe: agcdrv base=0x%llx global_ok=%d mode=%u "
           "block=0x%08x%08x backend=%u hooks=%u",
           static_cast<unsigned long long>(base), ok ? 1 : 0, g[2], g[5], g[4],
           g[0x11c / 4], g[0x118 / 4]);
}

void log_window(const char *what, uint16_t out_w, uint16_t out_h) {
  const cs::Window &win = g_st.tr.window();
  char buf[256];
  size_t len = 0;
  buf[0] = '\0';
  for (size_t i = 0; i < win.size() && i < kLogCands; ++i) {
    const cs::Candidate &c = win.at(i);
    const int n = std::snprintf(buf + len, sizeof(buf) - len, " %ux%u:%u%s",
                                c.w, c.h, c.hits, c.depth ? "d" : "");
    if (n <= 0 || static_cast<size_t>(n) >= sizeof(buf) - len)
      break;
    len += static_cast<size_t>(n);
  }
  LOG_INFO("render-probe: %s (out %ux%u) reads=%llu fail=%llu valid=%llu "
           "depth=%llu window:%s",
           what, out_w, out_h, static_cast<unsigned long long>(g_st.reads),
           static_cast<unsigned long long>(g_st.read_fail),
           static_cast<unsigned long long>(g_st.valid),
           static_cast<unsigned long long>(g_st.depth), buf);
}

void log_raw() {
  if (!g_st.have_raw) {
    LOG_INFO("render-probe: no shadow read yet (0x%llx unmapped?)",
             static_cast<unsigned long long>(cs::kShadowVa));
    return;
  }
  const uint32_t *r = g_st.raw;
  const uint32_t v = cs::kRegVportXscale;
  LOG_INFO("render-probe: raw vport %08x %08x %08x %08x %08x %08x "
           "scr %08x %08x vsc %08x %08x depth %08x zinfo %08x",
           r[v], r[v + 1], r[v + 2], r[v + 3], r[v + 4], r[v + 5],
           r[cs::kRegScreenScissorTl], r[cs::kRegScreenScissorBr],
           r[cs::kRegVportScissor0Tl], r[cs::kRegVportScissor0Br],
           r[cs::kRegDbDepthSizeXy], r[cs::kRegDbZInfo]);
}

} // namespace

bool probe(pid_t pid, uint16_t out_w, uint16_t out_h, uint16_t *rw,
           uint16_t *rh) {
  if (pid <= 0 || rw == nullptr || rh == nullptr)
    return false;

  uint64_t now = mono_ns();
  if (pid != g_st.pid) {
    g_st = State{};
    g_st.pid = pid;
    g_st.first_ns = now;
    g_st.next_diag_ns = now + kDiagFirstNs;
    g_st.next_summary_ns = now + kSummaryGapNs;
  }

  onion_proc_dmap_ctx ctx{};
  if (onion_proc_dmap_init(pid, &ctx) != 0)
    return false;

  /* The shadow page is part of the driver's fixed block: translate once per
   * burst. Every sample is validated, so a stale page only yields rejects. */
  uint64_t phys = 0;
  if (onion_proc_translate(&ctx, cs::kShadowVa, &phys, nullptr) == 0) {
    uint32_t buf[cs::kShadowDwords];
    for (int i = 0; i < kBurstSamples; ++i) {
      if (i > 0)
        usleep(kBurstGapUs);
      ++g_st.reads;
      if (onion_proc_copyout_phys(&ctx, phys, buf, kShadowBytes) != 0) {
        ++g_st.read_fail;
        continue;
      }
      std::memcpy(g_st.raw, buf, sizeof(buf));
      g_st.have_raw = true;
      const cs::Sample s = cs::decode(buf, cs::kShadowDwords);
      if (!s.valid)
        continue;
      ++g_st.valid;
      if (s.depth)
        ++g_st.depth;
      g_st.tr.add(s, mono_ns());
    }
  } else {
    ++g_st.read_fail;
  }
  now = mono_ns();

  uint16_t w = 0, h = 0;
  const bool picked = g_st.tr.pick(out_w, out_h, now, &w, &h);

  if (!picked && g_st.diag_logs < kDiagMaxLogs && now >= g_st.next_diag_ns) {
    ++g_st.diag_logs;
    g_st.next_diag_ns = now + kDiagGapNs;
    log_window("no pick", out_w, out_h);
    log_raw();
    if (!g_st.drv_logged) {
      g_st.drv_logged = true;
      log_driver(pid, &ctx);
    }
  }
  /* Every change of the shown value, plus a steady-state line each minute. */
  const bool changed = picked && (w != g_st.last_w || h != g_st.last_h);
  const bool summary = !changed && g_st.summary_logs < kSummaryMaxLogs &&
                       now >= g_st.next_summary_ns;
  if ((changed && g_st.pick_logs < kPickLogMax) || summary) {
    if (changed)
      ++g_st.pick_logs;
    else
      ++g_st.summary_logs;
    g_st.next_summary_ns = now + kSummaryGapNs;
    char what[48];
    if (picked)
      std::snprintf(what, sizeof(what), "%s %ux%u%s",
                    changed ? "pick" : "steady", w, h,
                    g_st.tr.holding() ? "" : " native");
    else
      std::snprintf(what, sizeof(what), "steady none");
    log_window(what, out_w, out_h);
  }

  if (!picked)
    return false;
  g_st.last_w = w;
  g_st.last_h = h;
  *rw = w;
  *rh = h;
  return true;
}

} // namespace onion::daemon::render_res

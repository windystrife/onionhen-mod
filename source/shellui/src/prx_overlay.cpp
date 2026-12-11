/* Copyright (C) 2025 OnionHEN / LightningMods — P0 split. */

#include "external_symbols.hpp"
#include "hooked_funcs.hpp"
#include "ipc.hpp"
#include "overlay_cpu_usage.hpp"
#include "overlay_mod.hpp"
#include "overlay_runtime.hpp"
#include "overlay_text_metrics.hpp"
#include "plugin_progress.hpp"
#include "shellui_runtime.hpp"
#include "shellui_state.hpp"
#include "startup_guard.hpp"

#include <onion/fps_sample.h>
#include <onion/net.h>
#include <onion/overlay_fields.hpp>
#include <onion/settings.hpp>

#include <cstdio>
#include <cstdlib>
#include <memory>

using OrbisKernelTimespec = onion::overlay::KernelTimespec;
using ProcStats = onion::overlay::ProcStats;
using onion::overlay::calc_cpu_usage;
using onion::overlay::kCpuCores;
using onion::overlay::kMaxProcThreads;
using onion::overlay::ThreadUsageBank;

extern "C" {
int sceKernelGetSocSensorTemperature(int sensorId, int *soctime);
int get_page_table_stats(int vm, int type, int *total, int *free);
int sceKernelGetCpuUsage(ProcStats *out, int32_t *size);
int sceKernelGetThreadName(uint32_t id, char *out);
int sceKernelGetCpuTemperature(int *cputemp);
int sceKernelClockGettime(int clockId, OrbisKernelTimespec *tp);
int sceLncUtilKillAppWithReason(int appId, int reason);
}

int KillAppWithReason_Hook(int appId, int reason) {
  return sceLncUtilKillAppWithReason(appId, reason);
}

namespace {

namespace om = onion::shellui::overlay_mod;
namespace of = onion::overlay_fields;

constexpr int kOverlayInitDelayFrames = 30;
constexpr int kOverlayUpdateIntervalFrames = 60;
constexpr int kFpsUpdateIntervalFrames = 2;

constexpr int kClockIdRealtime = 4;
constexpr int kVmSystem = 1;
constexpr int kPageTableRam = 1;
constexpr int kPageTableVram = 2;

struct PageTableMemory {
  int used = 0;
  int free = 0;
  int total = 0;
};

/**
 * Heap-allocated on demand only while CPU usage monitoring is active; freed as
 * soon as CPU monitoring is disabled or ShellUI tears down (eliminates ~360 KB
 * of permanent static .bss inside SceShellUI).
 */
struct CpuUsageSampler {
  unsigned int idle_tid[kCpuCores] = {};
  bool idle_discovered = false;
  int current_bank = 0;
  ThreadUsageBank banks[2]{};
};

struct OverlaySessionState {
  bool inited = false;
  int frames_until_init = kOverlayInitDelayFrames;
  int frames_until_update = 0;
  int frames_until_fps = 0;
  uint64_t last_gen = 0;
  onion::Settings last_cfg{};
  uint64_t built_gen = 0;
  onion::Settings built_cfg{};
  bool has_built_cfg = false;

  /* OnionHEN Mod: numbers sampled inside ShellUI for overlay_mod::render. */
  om::ShellMetrics metrics{};

  std::unique_ptr<CpuUsageSampler> cpu_sampler;
};

OverlaySessionState g_overlay{};

bool read_page_table_stats(int vm, int type, PageTableMemory *out) {
  int total = 0;
  int free_mem = 0;
  if (get_page_table_stats(vm, type, &total, &free_mem) == -1) {
    LOG_ERROR("get_page_table_stats() Failed.");
    return false;
  }
  if (out) {
    out->total = total;
    out->free = free_mem;
    out->used = total - free_mem;
  }
  return true;
}

/* OnionHEN Mod: RAM shows used = total - free and VRAM used / total of the
 * kernel's page-table stats (VM 1; type 1 = RAM, 2 = VRAM). Log the numbers
 * when a pool size changes and every ~5 minutes, so a log tells what pool the
 * fields measure. */
constexpr int kMemLogEveryUpdates = 300;

void log_memory_pool(const char *name, const PageTableMemory &p, int *last_total,
                     int *updates) {
  /* A pool that resizes by less than 256 MB is not news. */
  const bool resized = *last_total < 0 || p.total > *last_total + 255 ||
                       p.total < *last_total - 255;
  if (resized || ++*updates >= kMemLogEveryUpdates) {
    LOG_INFO("overlay-mod: %s pool used=%dMB free=%dMB total=%dMB", name,
             p.used, p.free, p.total);
    *last_total = p.total;
    *updates = 0;
  }
}

int g_ram_log_total = -1;
int g_ram_log_updates = 0;
int g_vram_log_total = -1;
int g_vram_log_updates = 0;

void discover_idle_thread_ids(CpuUsageSampler &sampler) {
  int32_t count = kMaxProcThreads;
  ProcStats *scratch = sampler.banks[0].threads;
  if (sceKernelGetCpuUsage(scratch, &count) || count <= 0)
    return;

  char thread_name[0x40];
  int core = 0;
  const int limit = count < kMaxProcThreads ? count : kMaxProcThreads;
  for (int i = 0; i < limit; ++i) {
    if (!sceKernelGetThreadName(scratch[i].td_tid, thread_name) &&
        std::sscanf(thread_name, "SceIdleCpu%d", &core) == 1 && core >= 0 &&
        core < kCpuCores) {
      sampler.idle_tid[core] = scratch[i].td_tid;
    }
  }
  sampler.idle_discovered = true;
}

CpuUsageSampler *ensure_cpu_sampler(const onion::Settings &cfg) {
  const uint64_t mask = om::active_fields(cfg);
  const bool need_cpu =
      of::has(mask, of::kCpuUsage) || of::has(mask, of::kCpuAll);
  if (!need_cpu) {
    g_overlay.cpu_sampler.reset();
    return nullptr;
  }
  if (!g_overlay.cpu_sampler)
    g_overlay.cpu_sampler = std::make_unique<CpuUsageSampler>();
  if (!g_overlay.cpu_sampler->idle_discovered)
    discover_idle_thread_ids(*g_overlay.cpu_sampler);
  return g_overlay.cpu_sampler.get();
}

bool init_overlay_once() {
  auto &rt = onion::shellui::runtime();
  if (!rt.mono.pui_img || !rt.game_scene())
    return false;

  MonoObject *root = Get_Property<MonoObject *>(
      rt.mono.pui_img, "Sce.PlayStation.PUI.UI2", "Scene", rt.game_scene(),
      "RootWidget");
  if (!root)
    return false;

  float screen_w = 0.0f;
  float screen_h = 0.0f;
  if (!resolve_root_dimensions(root, &screen_w, &screen_h))
    return false;

  apply_overlay_layout(screen_w, screen_h);
  const ShelluiOverlaySnapshot snap = shellui_overlay_snapshot();
  const onion::Settings &cfg = snap.settings;

  RemoveGameWidget(REMOVE_ALL_OVERLAYS);
  (void)ensure_cpu_sampler(cfg);

  if (!cfg.overlay_enabled) {
    onion::shellui::shellui_overlay_notify_rebuilt(snap);
    return true;
  }

  /* OnionHEN Mod: the field-driven overlay (overlay_mod.cpp) replaces the
   * stock six-segment bar. */
  if (!om::rebuild()) {
    om::remove_all();
    return false;
  }
  onion::shellui::shellui_overlay_notify_rebuilt(shellui_overlay_snapshot());
  return true;
}

/** Per-core usage into the Mod metrics; false if skipped or failed. */
bool sample_cpu_usage(const onion::Settings &cfg, om::ShellMetrics &m) {
  CpuUsageSampler *sampler = ensure_cpu_sampler(cfg);
  if (!sampler) {
    m.cpu_usage_ok = false;
    return false;
  }

  float usage[kCpuCores] = {};
  constexpr int kMaxAttempts = 4;
  for (int attempt = 0; attempt < kMaxAttempts; ++attempt) {
    ThreadUsageBank &bank = sampler->banks[sampler->current_bank];
    bank.thread_count = kMaxProcThreads;
    if (sceKernelGetCpuUsage(bank.threads, &bank.thread_count))
      continue;

    sceKernelClockGettime(kClockIdRealtime, &bank.current_time);
    sampler->current_bank = !sampler->current_bank;

    if (sampler->banks[sampler->current_bank].thread_count <= 0)
      continue;

    calc_cpu_usage(sampler->idle_tid, &sampler->banks[!sampler->current_bank],
                   &sampler->banks[sampler->current_bank], usage);

    float avg = 0.0f;
    for (int i = 0; i < kCpuCores; ++i) {
      m.cores[i] = usage[i];
      avg += usage[i];
    }
    m.cpu_avg = avg / static_cast<float>(kCpuCores);
    m.cpu_usage_ok = true;
    return true;
  }
  m.cpu_usage_ok = false;
  return false;
}

bool plausible_temp(int c) { return c > 0 && c < 150; }

/** Sample only what the live layout shows (same sources as the stock bar). */
void update_overlay_metrics(const onion::Settings &cfg) {
  om::ShellMetrics &m = g_overlay.metrics;
  const uint64_t mask = om::active_fields(cfg);
  if (mask == 0) {
    g_overlay.cpu_sampler.reset();
    return;
  }

  if (of::has(mask, of::kCpuUsage) || of::has(mask, of::kCpuAll))
    (void)sample_cpu_usage(cfg, m);
  else
    g_overlay.cpu_sampler.reset();

  if (of::has(mask, of::kRam)) {
    PageTableMemory ram{};
    m.ram_ok = read_page_table_stats(kVmSystem, kPageTableRam, &ram) &&
               ram.total > 0;
    m.ram_mb = ram.used;
    if (m.ram_ok)
      log_memory_pool("RAM", ram, &g_ram_log_total, &g_ram_log_updates);
  }

  if (of::has(mask, of::kGpuTemp)) {
    int soc_temp = 0;
    sceKernelGetSocSensorTemperature(0, &soc_temp);
    m.gpu_temp_ok = plausible_temp(soc_temp);
    m.gpu_temp = soc_temp;
  }

  if (of::has(mask, of::kVram)) {
    PageTableMemory vram{};
    m.vram_ok = read_page_table_stats(kVmSystem, kPageTableVram, &vram) &&
                vram.total > 0;
    m.vram_pct = vram.total > 0 ? static_cast<float>(vram.used) /
                                      static_cast<float>(vram.total) * 100.0f
                                : 0.f;
    if (m.vram_ok)
      log_memory_pool("VRAM", vram, &g_vram_log_total, &g_vram_log_updates);
  }

  if (of::has(mask, of::kIp))
    m.ip_ok = onion_net_get_ip_address(m.ip, sizeof(m.ip)) !=
              ONION_NET_IP_BAD_BUFFER;

  if (of::has(mask, of::kCpuTemp)) {
    int cpu_t = 0;
    sceKernelGetCpuTemperature(&cpu_t);
    m.cpu_temp_ok = plausible_temp(cpu_t);
    m.cpu_temp = cpu_t;
  }

  if (of::has(mask, of::kFan)) {
    uint16_t duty = 0;
    uint64_t chassis = 0;
    m.fan_ok = sceKernelGetCurrentFanDuty &&
               sceKernelGetCurrentFanDuty(&duty, &chassis) == 0;
    m.fan_pct = m.fan_ok ? static_cast<float>(duty) * 100.0f / 1024.0f : 0.f;
  }
}

bool overlay_structure_changed(const onion::Settings &a,
                               const onion::Settings &b) {
  return om::structure_changed(a, b);
}

} // namespace

namespace onion::shellui {

void shellui_overlay_notify_rebuilt(const ShelluiOverlaySnapshot &snap) {
  g_overlay.built_gen = snap.generation;
  g_overlay.built_cfg = snap.settings;
  g_overlay.has_built_cfg = true;
  g_overlay.frames_until_update = 0;
  g_overlay.frames_until_fps = 0;
  const uint64_t mask = om::active_fields(snap.settings);
  if (!of::has(mask, of::kCpuUsage) && !of::has(mask, of::kCpuAll))
    g_overlay.cpu_sampler.reset();
}

void shellui_overlay_teardown() {
  om::remove_all();
  auto &ops = shellui_overlay_mono_ops();
  shellui_overlay_bar_cache().teardown(ops);
  ops.reset_cached_thunks();
  g_overlay = OverlaySessionState{};
}

} // namespace onion::shellui

void OnRender_Hook(MonoObject *instance) {
  auto &rt = onion::shellui::runtime();
  shellui_startup_on_render_tick();

  if (!shellui_hooks_are_ready() ||
      !onion::shellui::global_startup_coordinator().is_completed()) {
    if (rt.hooks.on_render)
      rt.hooks.on_render(instance);
    return;
  }

  /* Steady-state UI thread HomeUI reload (e.g. display-TID toggle). */
  (void)shellui_poll_home_reload();

  if (!g_overlay.inited) {
    if (g_overlay.frames_until_init > 0) {
      --g_overlay.frames_until_init;
    } else if (init_overlay_once()) {
      const ShelluiOverlaySnapshot init_snap = shellui_overlay_snapshot();
      g_overlay.last_gen = init_snap.generation;
      g_overlay.last_cfg = init_snap.settings;
      g_overlay.inited = true;
    }
    if (!g_overlay.inited) {
      if (rt.hooks.on_render)
        rt.hooks.on_render(instance);
      return;
    }
  }

  ShelluiOverlaySnapshot snap = shellui_overlay_snapshot();
  if (snap.generation != 0 && snap.generation != g_overlay.last_gen) {
    shellui_sync_runtime_settings(snap.settings);
    if (g_overlay.last_cfg.display_tids != snap.settings.display_tids) {
      shellui_request_home_reload();
    }
    const onion::Settings &compare_cfg =
        g_overlay.has_built_cfg ? g_overlay.built_cfg : g_overlay.last_cfg;
    if (!g_overlay.has_built_cfg ||
        overlay_structure_changed(compare_cfg, snap.settings)) {
      rebuild_overlay_bar();
      snap = shellui_overlay_snapshot();
    } else {
      /* Alignment or order changed without recreating widgets; repack now. */
      g_overlay.frames_until_fps = 0;
    }
    g_overlay.last_gen = snap.generation;
    g_overlay.last_cfg = snap.settings;
  }

  const onion::Settings &cfg = snap.settings;
  if (cfg.overlay_enabled) {
    if (g_overlay.frames_until_update <= 0) {
      update_overlay_metrics(cfg);
      g_overlay.frames_until_update = kOverlayUpdateIntervalFrames;
    } else {
      --g_overlay.frames_until_update;
    }

    if (g_overlay.frames_until_fps <= 0) {
      om::render(g_overlay.metrics);
      g_overlay.frames_until_fps = kFpsUpdateIntervalFrames;
    } else {
      --g_overlay.frames_until_fps;
    }
  } else {
    g_overlay.cpu_sampler.reset();
    om::export_panel_off();
  }

  if (rt.hooks.on_render)
    rt.hooks.on_render(instance);

  /*
   * Application.Update lays out UI3.ProgressBar before it returns. The polls
   * write Progress plus a deepened OuterBarColor and InnerBarColor, then
   * Widget.LayoutIfNeeded so the fill width matches the percentage before present.
   * UpdateProgressPanel has no per-frame Progress writer of its own.
   */
  shellui_poll_cheat_progress();
  shellui_poll_plugin_progress();
}

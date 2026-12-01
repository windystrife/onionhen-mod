/* Copyright (C) 2025 OnionHEN / LightningMods — P0 split. */


#include "hooked_funcs.hpp"
#include "ipc.hpp"
#include "external_symbols.hpp"
#include "overlay_mod.hpp"
#include <onion/fps_sample.h>
#include <onion/net.h>
#include <onion/overlay_fields.hpp>
#include <onion/settings.hpp>
#include "plugin_progress.hpp"
#include "startup_guard.hpp"
#include <cstdio>
#include <cstdlib>
#include <vector>

extern MonoObject* rootWidget;
extern MonoObject* font;
#include "shellui_state.hpp"
void RemoveGameWidget(RemoveWidget widget);
MonoObject* CreateLabel(const char* name, float x, float y, const char* text, MonoObject* fontObj, int horzAlign, int vertAlign, float r, float g, float b, float a);
void Widget_Append_Child(MonoObject* widget, MonoObject* child);
MonoObject* CreateUIFont(int size, int style, int weight);

struct OrbisKernelTimespec {
    int64_t tv_sec;
    int64_t tv_nsec;
};

struct Proc_Stats
{
    int32_t lo_data;								//0x00
    uint32_t td_tid;						//0x04
    OrbisKernelTimespec user_cpu_usage_time;	//0x08
    OrbisKernelTimespec system_cpu_usage_time;  //0x18
}; //0x28

extern "C" {
    int sceKernelGetSocSensorTemperature(int sensorId, int* soctime);
    int get_page_table_stats(int vm, int type, int* total, int* free);
    int sceKernelGetCpuUsage(struct Proc_Stats* out, int32_t* size);
    int sceKernelGetThreadName(uint32_t id, char* out);
	int sceKernelGetCpuTemperature(int* cputemp);
    int sceKernelClockGettime(int clockId, OrbisKernelTimespec* tp);
}

struct Memory
{
    int Used;
    int Free;
    int Total;
    float Percentage;
};

struct thread_usages
{
    OrbisKernelTimespec current_time;	//0x00
    int Thread_Count;					//0x10
    char padding0[0x4];					//0x14
    Proc_Stats Threads[3072];			//0x18
};

int Thread_Count = 0;
float Usage[8] = { 0 };
float Average_Usage;
Memory RAM;
Memory VRAM;

Proc_Stats Stat_Data[3072];
thread_usages gThread_Data[2];


extern "C" int sceLncUtilKillAppWithReason(int appId, int reason);

int KillAppWithReason_Hook(int appId, int reason)
{
    return sceLncUtilKillAppWithReason(appId, reason);
}

void Get_Page_Table_Stats(int vm, int type, int* Used, int* Free, int* Total)
{
    int _Total = 0, _Free = 0;

    if (get_page_table_stats(vm, type, &_Total, &_Free) == -1) {
        LOG_ERROR("get_page_table_stats() Failed.");
        return;
    }

    if (Used)
        *Used = (_Total - _Free);

    if (Free)
        *Free = _Free;

    if (Total)
        *Total = _Total;
}

void calc_usage(unsigned int idle_tid[8], thread_usages* cur, thread_usages* prev, float usage_out[8])
{
    if (cur->Thread_Count <= 0 || prev->Thread_Count <= 0) //Make sure our banks have threads
        return;

    //Calculate the Current time difference from the last bank to the current bank.
    float Current_Time_Total = ((prev->current_time.tv_sec + (prev->current_time.tv_nsec / 1000000000.0f)) - (cur->current_time.tv_sec + (cur->current_time.tv_nsec / 1000000000.0f)));

    //Here this could use to be improved but essetially what its doing is finding the thread information for the idle threads using their thread Index stored from before.
    struct Data_s
    {
        Proc_Stats* Cur;
        Proc_Stats* Prev;
    }Data[8];

    for (int i = 0; i < cur->Thread_Count; i++)
    {
        for (int j = 0; j < 8; j++)
        {
            if (idle_tid[j] == cur->Threads[i].td_tid)
                Data[j].Cur = &cur->Threads[i];
        }
    }

    for (int i = 0; i < prev->Thread_Count; i++)
    {
        for (int j = 0; j < 8; j++)
        {
            if (idle_tid[j] == prev->Threads[i].td_tid)
                Data[j].Prev = &prev->Threads[i];
        }
    }

    //Here we loop through each core to calculate the total usage time as its split into user/sustem
    for (int i = 0; i < 8; i++)
    {
        float Prev_Usage_Time = (Data[i].Prev->system_cpu_usage_time.tv_sec + (Data[i].Prev->system_cpu_usage_time.tv_nsec / 1000000.0f));
        Prev_Usage_Time += (Data[i].Prev->user_cpu_usage_time.tv_sec + (Data[i].Prev->user_cpu_usage_time.tv_nsec / 1000000.0f));

        float Cur_Usage_Time = (Data[i].Cur->system_cpu_usage_time.tv_sec + (Data[i].Cur->system_cpu_usage_time.tv_nsec / 1000000.0f));
        Cur_Usage_Time += (Data[i].Cur->user_cpu_usage_time.tv_sec + (Data[i].Cur->user_cpu_usage_time.tv_nsec / 1000000.0f));

        //We calculate the usage using usage time difference between the two samples divided by the current time difference.
        float Idle_Usage = ((Prev_Usage_Time - Cur_Usage_Time) / Current_Time_Total);

        if (Idle_Usage > 1.0f)
            Idle_Usage = 1.0f;

        if (Idle_Usage < 0.0f)
            Idle_Usage = 0.0f;

        //Get inverse of idle percentage and express in percent.
        usage_out[i] = (1.0f - Idle_Usage) * 100.0f;
    }
}

namespace {

namespace om = onion::shellui::overlay_mod;
namespace of = onion::overlay_fields;

constexpr int kMaxProcThreads = 3072;
constexpr int kCpuCores = 8;
constexpr int kOverlayInitDelayFrames = 30;
constexpr int kOverlayUpdateIntervalFrames = 60;
constexpr int kFpsUpdateIntervalFrames = 2;

constexpr int kClockIdRealtime = 4;
constexpr int kVmSystem = 1;
constexpr int kPageTableRam = 1;
constexpr int kPageTableVram = 2;

void discover_idle_thread_ids(unsigned int idle_tid[kCpuCores]) {
  int count = kMaxProcThreads;
  if (sceKernelGetCpuUsage(reinterpret_cast<Proc_Stats*>(&Stat_Data), &count) ||
      count <= 0)
    return;

  char thread_name[0x40];
  int core = 0;
  for (int i = 0; i < count; i++) {
    if (!sceKernelGetThreadName(Stat_Data[i].td_tid, thread_name) &&
        sscanf(thread_name, "SceIdleCpu%d", &core) == 1 && core >= 0 &&
        core < kCpuCores) {
      idle_tid[core] = Stat_Data[i].td_tid;
    }
  }
}

/*
 * OnionHEN Mod: widgets come from overlay_mod (field-driven layouts) instead
 * of the stock six CreateGameWidget segments.
 */
bool init_overlay_once(unsigned int idle_tid[kCpuCores]) {
  rootWidget = Get_Property<MonoObject*>(pui_img, "Sce.PlayStation.PUI.UI2", "Scene",
                                         Game, "RootWidget");
  if (!rootWidget)
    return false;

  float screen_w = 0.0f;
  float screen_h = 0.0f;
  if (!resolve_root_dimensions(rootWidget, &screen_w, &screen_h))
    return false;

  apply_overlay_layout(screen_w, screen_h);
  const ShelluiOverlaySnapshot snap = shellui_overlay_snapshot();
  const onion::Settings &cfg = snap.settings;
  discover_idle_thread_ids(idle_tid);
  if (!cfg.overlay_enabled)
    return true;

  /* style=Bold(1), weight=900 */
  font = CreateUIFont(onion::overlay_font_pt(cfg.overlay_font_size), 1, 900);
  if (!font)
    return false;

  RemoveGameWidget(REMOVE_ALL_OVERLAYS);
  if (!om::rebuild()) {
    om::remove_all();
    return false;
  }
  return true;
}

/** Sample per-core usage into Usage[] and the metrics; false if skipped/failed. */
bool sample_cpu_usage(unsigned int idle_tid[kCpuCores], int& current_bank,
                      om::ShellMetrics &m) {
  /*
   * Dual-bank sample: first successful GetCpuUsage seeds the other bank; the
   * next one can compute a delta. Bound retries so a stuck/failing CPU probe
   * cannot block RAM/GPU/IP updates on the same render tick.
   */
  constexpr int kMaxAttempts = 4;
  for (int attempt = 0; attempt < kMaxAttempts; ++attempt) {
    gThread_Data[current_bank].Thread_Count = kMaxProcThreads;
    if (sceKernelGetCpuUsage(
            reinterpret_cast<Proc_Stats*>(&gThread_Data[current_bank].Threads),
            &gThread_Data[current_bank].Thread_Count))
      continue;

    Thread_Count = gThread_Data[current_bank].Thread_Count;
    sceKernelClockGettime(kClockIdRealtime, &gThread_Data[current_bank].current_time);
    current_bank = !current_bank;

    if (gThread_Data[current_bank].Thread_Count <= 0)
      continue;

    calc_usage(idle_tid, &gThread_Data[!current_bank], &gThread_Data[current_bank],
               Usage);

    float avg = 0.f;
    for (int i = 0; i < kCpuCores; i++) {
      m.cores[i] = Usage[i];
      avg += Usage[i];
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
void update_overlay_metrics(const onion::Settings &cfg,
                            unsigned int idle_tid[kCpuCores], int& current_bank,
                            om::ShellMetrics &m) {
  const uint64_t mask = om::active_fields(cfg);
  if (mask == 0)
    return;

  if (of::has(mask, of::kCpuUsage) || of::has(mask, of::kCpuAll))
    sample_cpu_usage(idle_tid, current_bank, m);

  if (of::has(mask, of::kRam)) {
    int used = 0, total = 0;
    Get_Page_Table_Stats(kVmSystem, kPageTableRam, &used, nullptr, &total);
    m.ram_ok = total > 0;
    m.ram_mb = used;
  }

  if (of::has(mask, of::kGpuTemp)) {
    int soc_temp = 0;
    sceKernelGetSocSensorTemperature(0, &soc_temp);
    m.gpu_temp_ok = plausible_temp(soc_temp);
    m.gpu_temp = soc_temp;
  }

  if (of::has(mask, of::kVram)) {
    int used = 0, total = 0;
    Get_Page_Table_Stats(kVmSystem, kPageTableVram, &used, nullptr, &total);
    m.vram_ok = total > 0;
    m.vram_pct = total > 0 ? (float)used / (float)total * 100.0f : 0.f;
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
    m.fan_pct = m.fan_ok ? (float)duty * 100.0f / 1024.0f : 0.f;
  }
}

} // namespace

void OnRender_Hook(MonoObject* instance) {
  shellui_startup_on_render_tick();

  if (!shellui_hooks_are_ready() ||
      !onion::shellui::global_startup_coordinator().is_completed()) {
    if (OnRender_orig)
      OnRender_orig(instance);
    return;
  }

  /* Steady-state UI thread HomeUI reload (e.g. display-TID toggle). */
  (void)shellui_poll_home_reload();

  static bool inited = false;
  static unsigned int idle_thread_id[kCpuCores] = {};
  static int current_bank = 0;
  static int frames_until_update = 0;
  static int frames_until_fps = 0;
  static int frames_until_init = kOverlayInitDelayFrames;
  static om::ShellMetrics metrics;

  static uint64_t last_gen = 0;
  static onion::Settings last_cfg{};

  if (!inited) {
    if (frames_until_init > 0) {
      --frames_until_init;
    } else if (init_overlay_once(idle_thread_id)) {
      const ShelluiOverlaySnapshot init_snap = shellui_overlay_snapshot();
      last_gen = init_snap.generation;
      last_cfg = init_snap.settings;
      inited = true;
    }
    if (!inited) {
      OnRender_orig(instance);
      return;
    }
  }

  ShelluiOverlaySnapshot snap = shellui_overlay_snapshot();
  if (snap.generation != 0 && snap.generation != last_gen) {
    shellui_sync_runtime_settings(snap.settings);
    if (last_cfg.display_tids != snap.settings.display_tids) {
      shellui_request_home_reload();
    }
    if (om::structure_changed(last_cfg, snap.settings)) {
      rebuild_overlay_bar();
      snap = shellui_overlay_snapshot();
      frames_until_update = 0;
      frames_until_fps = 0;
    }
    last_gen = snap.generation;
    last_cfg = snap.settings;
  }
  const onion::Settings &cfg = snap.settings;

  if (frames_until_update <= 0) {
    update_overlay_metrics(cfg, idle_thread_id, current_bank, metrics);
    frames_until_update = kOverlayUpdateIntervalFrames;
  } else {
    frames_until_update--;
  }

  if (frames_until_fps <= 0) {
    om::render(metrics);
    frames_until_fps = kFpsUpdateIntervalFrames;
  } else {
    frames_until_fps--;
  }

  OnRender_orig(instance);

  /*
   * Legacy's own UpdateProgressPanel lifecycle runs inside OnRender_orig and
   * can restore its default Progress=1.0. Apply our value after that update so
   * the final value committed for this frame is the daemon state.
   */
  shellui_poll_cheat_progress();
  shellui_poll_plugin_progress();
}

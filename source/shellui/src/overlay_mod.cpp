/* Copyright (C) 2026 OnionHEN Mod contributors — GPL-3.0-or-later.
 *
 * OnionHEN Mod overlay renderer (see overlay_mod.hpp).
 *
 * Widgets: one Panel "cell" per text slot with a UI2 Label inside, the same
 * construction as the stock bar (shellui_overlay_widgets.cpp), plus one
 * background Panel. A slot is a field label (group colour), a field value
 * (white), a separator or a group header. Slots are created on rebuild();
 * render() only moves them and changes their text, and only when the value
 * differs from what the widget already shows.
 */
#include "overlay_mod.hpp"

#include "external_symbols.hpp"
#include "hooked_funcs.hpp"
#include "ipc.hpp"
#include "overlay_layout.hpp"
#include "overlay_panel_json.hpp"
#include "overlay_text_metrics.hpp"

#include <onion/fg_status.hpp>
#include <onion/fps_sample.h>
#include <onion/overlay_fields.hpp>
#include <onion/overlay_stats.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "shellui_runtime.hpp"
#include "shellui_state.hpp"

MonoObject *CreateLabel(const char *name, float x, float y, const char *text,
                        MonoObject *fontObj, int horzAlign, int vertAlign,
                        float r, float g, float b, float a);
void Widget_Append_Child(MonoObject *widget, MonoObject *child);
MonoObject *CreateUIFont(int size, int style, int weight);
MonoObject *CreateUIColor(float r, float g, float b, float a);
bool resolve_root_dimensions(MonoObject *root, float *screen_w,
                             float *screen_h);

namespace onion::shellui::overlay_mod {
namespace {

namespace of = onion::overlay_fields;
namespace ol = onion::overlay;

constexpr float kOff = ol::kOffscreen;
constexpr const char *kBgName = "id_om_bg";
constexpr int kFontStyle = 1;    /* bold */
constexpr int kFontWeight = 900; /* black */
constexpr float kBgAlpha = 180.0f / 255.0f;
constexpr int kMaxSlots = 128;

enum class Role : uint8_t { Label, Value, Sep, Header, Big };

struct Slot {
  Role role = Role::Value;
  int field = -1;
  int group = -1;
  bool big = false;
  uint32_t rgb = 0xFFFFFF;
  /* What the widget currently shows. */
  uint32_t shown_rgb = 0xFFFFFF;
  std::string text;
  float x = kOff, y = kOff, w = 0.f, h = 0.f, margin_top = -1.f;
  bool placed = false;
};

struct Plan {
  bool created = false;
  int layout = -1;
  uint64_t mask = 0;
  int font_size = -1;
  bool background = false;
  int edge = -1;
  int align = -1;
  float pt = 18.f;
  float big_pt = 29.f;
  std::vector<Slot> slots;
  int label_slot[of::kFieldCount];
  int value_slot[of::kFieldCount];
  int header_slot[of::kGroupCount];
  std::vector<int> sep_slots;
  int big_slot = -1;  /* FPS layout: large FPS value */
  int unit_slot = -1; /* FPS layout: "FPS" */
  /* Background rectangle currently applied. */
  float bg_x = kOff, bg_y = kOff, bg_w = 0.f, bg_h = 0.f;
  bool bg_shown = false;
};

Plan g_plan;

/* ---- Mono helpers ------------------------------------------------------- */

MonoImage *pui() { return onion::shellui::runtime().mono.pui_img; }

MonoClass *ui2_class(const char *name) {
  return mono_class_from_name(pui(), "Sce.PlayStation.PUI.UI2", name);
}

MonoObject *game_root() {
  MonoObject *scene = onion::shellui::runtime().game_scene();
  if (!pui() || !scene)
    return nullptr;
  return Get_Property<MonoObject *>(pui(), "Sce.PlayStation.PUI.UI2", "Scene",
                                    scene, "RootWidget");
}

MonoObject *find_widget(MonoObject *root, const char *name) {
  if (!root)
    return nullptr;
  return Invoke<MonoObject *>(pui(), ui2_class("Widget"), root,
                              "FindWidgetByName",
                              mono_string_new(Root_Domain, name));
}

void remove_widget(MonoObject *root, const char *name) {
  MonoObject *w = find_widget(root, name);
  if (w)
    Invoke<void>(pui(), ui2_class("Widget"), w, "RemoveFromParent");
}

std::string slot_name(int i) { return "id_om_" + std::to_string(i); }

void rgb_to_float(uint32_t rgb, float *r, float *g, float *b) {
  *r = static_cast<float>((rgb >> 16) & 0xFF) / 255.f;
  *g = static_cast<float>((rgb >> 8) & 0xFF) / 255.f;
  *b = static_cast<float>(rgb & 0xFF) / 255.f;
}

/** Width estimate that tolerates UTF-8 ("°C"). */
float text_w(const std::string &s, float pt) {
  if (s.empty())
    return 0.f;
  const float scale = pt / ol::kRefFontSize;
  float w = 6.0f * scale;
  for (unsigned char c : s) {
    if (c >= 0x80)
      w += ((c & 0xC0) == 0x80 ? 0.f : 8.0f) * scale;
    else
      w += ol::glyph_advance(c) * scale;
  }
  return w;
}

bool create_slot(MonoObject *root, int index, const Slot &slot,
                 MonoObject *font, float row_h, float margin_top) {
  MonoClass *panel_cls = ui2_class("Panel");
  MonoClass *label_cls = ui2_class("Label");
  if (!panel_cls || !label_cls)
    return false;
  const std::string name = slot_name(index);
  const std::string cell_name = name + "_cell";

  MonoObject *cell = New_Object(panel_cls);
  if (!cell)
    return false;
  mono_runtime_object_init(cell);
  Set_Property(panel_cls, cell, "Name",
               mono_string_new(Root_Domain, cell_name.c_str()));
  Set_Property(panel_cls, cell, "X", kOff);
  Set_Property(panel_cls, cell, "Y", kOff);
  Set_Property(panel_cls, cell, "Width", 200.0f);
  Set_Property(panel_cls, cell, "Height", row_h);
  Set_Property(panel_cls, cell, "BackgroundVisibility", false);
  Widget_Append_Child(root, cell);

  float r, g, b;
  rgb_to_float(slot.rgb, &r, &g, &b);
  MonoObject *label =
      CreateLabel(name.c_str(), 0.0f, margin_top, " ", font, 0, 0, r, g, b, 1.0f);
  if (!label)
    return false;
  /* Same label setup as the stock bar (shellui_overlay_widgets.cpp). */
  Set_Property(label_cls, label, "PositionType", 1);
  Set_Property(label_cls, label, "MarginLeft", 0.0f);
  Set_Property(label_cls, label, "MarginTop", margin_top);
  Set_Property(label_cls, label, "Width", 200.0f);
  Set_Property(label_cls, label, "HorizontalAlignment", 0);
  Set_Property(label_cls, label, "VerticalAlignment", 0);
  Set_Property(label_cls, label, "FitWidthToText", false);
  Set_Property(label_cls, label, "FitHeightToText", true);
  Set_Property(label_cls, label, "NumberOfLines", 1);
  Widget_Append_Child(cell, label);
  return true;
}

/* ---- value formatting --------------------------------------------------- */

struct Sources {
  const onion::Settings *cfg = nullptr;
  const ShellMetrics *m = nullptr;
  OnionFpsSample fps{};
  bool fps_ok = false;
  OnionFrameStats frame{};
  bool frame_ok = false;
  OnionSysStats sys{};
  bool sys_ok = false;
};

bool sys_has(const Sources &s, uint32_t bit) {
  return s.sys_ok && (s.sys.valid_bits & bit) != 0;
}

const char *fps_source_name(uint8_t src) {
  if (src & ONION_FPS_SRC_BC)
    return "BC";
  if (src & ONION_FPS_SRC_MULTIPASS)
    return "MULTI";
  if (src & ONION_FPS_SRC_HYBRID)
    return "HYBRID";
  if (src & ONION_FPS_SRC_RING)
    return "RING";
  if (src & ONION_FPS_SRC_GLOBAL)
    return "GLOBAL";
  if (src & ONION_FPS_SRC_SCANOUT)
    return "VSYNC";
  return nullptr;
}

void fmt_fps(char *buf, size_t n, float fps) {
  if (fps >= 100.f)
    std::snprintf(buf, n, "%.0f", fps);
  else
    std::snprintf(buf, n, "%.1f", fps);
}

/* A byte of the FG tool's sensor line, or -1 (not fresh, not read). */
int sensor_byte(const Sources &s, uint8_t v) {
  return sys_has(s, ONION_SYS_SENSORS) && v != onion::fg_status::kByteUnknown
             ? static_cast<int>(v)
             : -1;
}

/**
 * Text for one field, or false when the console gives no value now. @rgb
 * gets the value's colour when it has one of its own (warm / hot), else 0.
 */
bool field_text(int f, const Sources &s, char *buf, size_t n, uint32_t *rgb) {
  const ShellMetrics &m = *s.m;
  *rgb = 0;
  const bool fps_ok = s.fps_ok && s.fps.fps >= 1.f;
  switch (f) {
  case of::kFps:
    if (fps_ok)
      fmt_fps(buf, n, s.fps.fps);
    else
      std::snprintf(buf, n, "--");
    return true;
  case of::kFt:
    if (s.frame_ok && s.frame.ft_ms > 0.f)
      std::snprintf(buf, n, "%.1fms", s.frame.ft_ms);
    else if (fps_ok)
      std::snprintf(buf, n, "%.1fms", 1000.f / s.fps.fps);
    else
      return false;
    return true;
  case of::kLow1:
    if (!s.frame_ok || s.frame.low1_fps <= 0.f)
      return false;
    std::snprintf(buf, n, "%.0f", s.frame.low1_fps);
    return true;
  case of::kLow01:
    if (!s.frame_ok || s.frame.low01_fps <= 0.f)
      return false;
    std::snprintf(buf, n, "%.0f", s.frame.low01_fps);
    return true;
  case of::kFpsMax:
    if (!s.frame_ok || s.frame.fps_max <= 0.f)
      return false;
    fmt_fps(buf, n, s.frame.fps_max);
    return true;
  case of::kP50:
  case of::kP95:
  case of::kP99: {
    if (!s.frame_ok)
      return false;
    const float v = f == of::kP50   ? s.frame.p50_ms
                    : f == of::kP95 ? s.frame.p95_ms
                                    : s.frame.p99_ms;
    if (v <= 0.f)
      return false;
    std::snprintf(buf, n, "%.1fms", v);
    return true;
  }
  case of::kStutter:
    if (!s.frame_ok)
      return false;
    std::snprintf(buf, n, "%u", static_cast<unsigned>(s.frame.stutter));
    return true;
  case of::kVsync:
    if (!s.fps_ok || !s.fps.vsync_valid || s.fps.vsync_fps < 1.f)
      return false;
    fmt_fps(buf, n, s.fps.vsync_fps);
    return true;
  case of::kFpsSrc: {
    const char *name = s.fps_ok ? fps_source_name(s.fps.source) : nullptr;
    if (!name)
      return false;
    std::snprintf(buf, n, "%s", name);
    return true;
  }
  case of::kRes:
    if (!sys_has(s, ONION_SYS_RES))
      return false;
    if (sys_has(s, ONION_SYS_RES_HZ))
      std::snprintf(buf, n, "%ux%u@%.0f", s.sys.out_w, s.sys.out_h,
                    static_cast<double>(s.sys.out_hz));
    else
      std::snprintf(buf, n, "%ux%u", s.sys.out_w, s.sys.out_h);
    return true;
  case of::kRender:
    if (!sys_has(s, ONION_SYS_RENDER))
      return false;
    std::snprintf(buf, n, "%ux%u", s.sys.render_w, s.sys.render_h);
    return true;
  case of::kThrCpu: {
    /* The two busiest title threads by name: CPU ms per frame (share of a
     * core x frame time), or % of a core while the frame time is unknown. */
    if (!sys_has(s, ONION_SYS_THREAD_CPU) || s.sys.thr_util_bp[0] == 0)
      return false;
    float ft = 0.f;
    if (s.frame_ok && s.frame.ft_ms > 0.f)
      ft = s.frame.ft_ms;
    else if (fps_ok)
      ft = 1000.f / s.fps.fps;
    size_t len = 0;
    for (int i = 0; i < 2 && s.sys.thr_util_bp[i] != 0; ++i) {
      char name[11];
      std::snprintf(name, sizeof(name), "%s",
                    s.sys.thr_name[i][0] ? s.sys.thr_name[i] : "?");
      const float util = static_cast<float>(s.sys.thr_util_bp[i]) / 10000.f;
      const int k =
          ft > 0.f
              ? std::snprintf(buf + len, n - len, "%s%s %.1f", i ? " | " : "",
                              name, static_cast<double>(util * ft))
              : std::snprintf(buf + len, n - len, "%s%s %.0f%%", i ? " | " : "",
                              name, static_cast<double>(util * 100.f));
      if (k <= 0 || static_cast<size_t>(k) >= n - len)
        break;
      len += static_cast<size_t>(k);
    }
    if (ft > 0.f && len + 2 < n)
      std::snprintf(buf + len, n - len, "ms");
    return len > 0;
  }
  case of::kGameCpu:
    /* All title threads together, in cores busy. */
    if (!sys_has(s, ONION_SYS_THREAD_CPU))
      return false;
    std::snprintf(buf, n, "%.2f cores",
                  static_cast<double>(s.sys.thr_total_milli) / 1000.0);
    return true;
  case of::kDraws:
    /* Draw packets per frame, from draws= / dapx= of the FG tool's status
     * line (the daemon's own count, daemon_draw_scan.cpp, is off). A tilde
     * means some of them are multi-draw packets whose real draw count the
     * walk could not read: the figure is then a floor, so it is never shown
     * as if it were exact. */
    if (!sys_has(s, ONION_SYS_DRAWS))
      return false;
    std::snprintf(buf, n, "%s%u", s.sys.draw_multi_pct >= 5 ? "~" : "",
                  s.sys.draw_calls);
    return true;
  case of::kPrims:
    /* "2.35M" primitives sent per frame (before culling), from prims=. */
    if (!sys_has(s, ONION_SYS_PRIMS))
      return false;
    return onion::fg_status::format_prims(s.sys, buf, n);
  case of::kGpuMs:
    /* "21.4ms" / "<21.4ms" / "21.4ms?" (+ " +3.6 FG"), from gpu= gb= gfg=. */
    if (!sys_has(s, ONION_SYS_GPU_MS))
      return false;
    return onion::fg_status::format_gpu_ms(s.sys, buf, n);
  case of::kFg:
    /* "40.0 → 119.9 (x3 MVFG)" / "OFF", from the FG tool's status file;
     * hidden while the file is missing or stale. */
    if (!sys_has(s, ONION_SYS_FG))
      return false;
    onion::fg_status::format_fg(s.sys, buf, n);
    return true;
  case of::kUps:
    /* "FSR4-SOLIZ 1080p → 1440p" / "FSR4 …" (full network), from the same
     * file. */
    if (!sys_has(s, ONION_SYS_FG))
      return false;
    return onion::fg_status::format_ups(s.sys, buf, n);
  case of::kFgTotal:
  case of::kFgReal:
    /* Frames shown / real frames per second, from the same file. */
    if (!sys_has(s, ONION_SYS_FG))
      return false;
    return onion::fg_status::format_frames(s.sys, f == of::kFgTotal, buf, n);
  case of::kFgGen:
    /* Generated frames per second: FRAME minus REAL. */
    if (!sys_has(s, ONION_SYS_FG))
      return false;
    return onion::fg_status::format_gen(s.sys, buf, n);
  case of::kHdr:
    /* "HDR 10-BIT" / "SDR 8-BIT", from hdr= of the status line. */
    if (!sys_has(s, ONION_SYS_FG))
      return false;
    return onion::fg_status::format_hdr(s.sys, buf, n);
  case of::kApuW:
    /* "121W", from the FG tool's sensor line. */
    if (!sys_has(s, ONION_SYS_SENSORS))
      return false;
    return onion::fg_status::format_apu_w(s.sys, buf, n);
  case of::kGpuMhz:
    if (!sys_has(s, ONION_SYS_SENSORS))
      return false;
    return onion::fg_status::format_gpu_mhz(s.sys, buf, n);
  case of::kCpuTemp: {
    /* ShellUI's own reading, the FG tool's sensor line when that fails. */
    const int c = m.cpu_temp_ok ? m.cpu_temp : sensor_byte(s, s.sys.sens_cpu_c);
    if (c < 0)
      return false;
    std::snprintf(buf, n, "%d\xC2\xB0" "C", c);
    *rgb = of::level_rgb(c, of::kTempWarnC, of::kTempHotC);
    return true;
  }
  case of::kCpuUsage: {
    if (m.cpu_usage_ok) {
      std::snprintf(buf, n, "%.0f%%", m.cpu_avg);
      return true;
    }
    const int pct = sensor_byte(s, s.sys.sens_cpu_pct);
    if (pct < 0)
      return false;
    std::snprintf(buf, n, "%d%%", pct);
    return true;
  }
  case of::kCpuAll:
    if (!m.cpu_usage_ok)
      return false;
    std::snprintf(buf, n, "%.0f %.0f %.0f %.0f %.0f %.0f %.0f %.0f",
                  m.cores[0], m.cores[1], m.cores[2], m.cores[3], m.cores[4],
                  m.cores[5], m.cores[6], m.cores[7]);
    return true;
  case of::kGpuTemp: {
    const int c = m.gpu_temp_ok ? m.gpu_temp : sensor_byte(s, s.sys.sens_gpu_c);
    if (c < 0)
      return false;
    std::snprintf(buf, n, "%d\xC2\xB0" "C", c);
    *rgb = of::level_rgb(c, of::kTempWarnC, of::kTempHotC);
    return true;
  }
  case of::kVram:
    if (!m.vram_ok)
      return false;
    std::snprintf(buf, n, "%.0f%%", m.vram_pct);
    return true;
  case of::kRam:
    if (!m.ram_ok)
      return false;
    std::snprintf(buf, n, "%dMB", m.ram_mb);
    return true;
  case of::kRss:
    if (!sys_has(s, ONION_SYS_GAME_PROC))
      return false;
    std::snprintf(buf, n, "%lluMB",
                  static_cast<unsigned long long>(s.sys.game_rss_bytes >> 20));
    return true;
  case of::kThreads:
    if (!sys_has(s, ONION_SYS_GAME_PROC))
      return false;
    std::snprintf(buf, n, "%u", s.sys.game_threads);
    return true;
  case of::kProc:
    if (!sys_has(s, ONION_SYS_PROC_COUNT))
      return false;
    std::snprintf(buf, n, "%u", s.sys.proc_count);
    return true;
  case of::kPwr:
    if (!sys_has(s, ONION_SYS_PWR))
      return false;
    std::snprintf(buf, n, "%.0fW", static_cast<double>(s.sys.pwr_w));
    return true;
  case of::kFan: {
    const int pct = m.fan_ok ? static_cast<int>(std::lround(m.fan_pct))
                             : sensor_byte(s, s.sys.sens_fan_pct);
    if (pct < 0)
      return false;
    std::snprintf(buf, n, "%d%%", pct);
    *rgb = of::level_rgb(pct, of::kFanWarnPct, of::kFanHotPct);
    return true;
  }
  case of::kFanMode:
    if (s.cfg->enable_fan_speed)
      std::snprintf(buf, n, "%d\xC2\xB0" "C", s.cfg->fan_threshold);
    else
      std::snprintf(buf, n, "AUTO");
    return true;
  case of::kPTime:
    if (!sys_has(s, ONION_SYS_PTIME))
      return false;
    std::snprintf(buf, n, "%uh", s.sys.power_hours);
    return true;
  case of::kBoots:
    if (!sys_has(s, ONION_SYS_BOOTS))
      return false;
    std::snprintf(buf, n, "%u", s.sys.boots);
    return true;
  case of::kPwrCause:
    if (!sys_has(s, ONION_SYS_PWRCAUSE))
      return false;
    std::snprintf(buf, n, "%u", s.sys.pwr_cause);
    return true;
  case of::kIp:
    if (!m.ip_ok || !m.ip[0])
      return false;
    std::snprintf(buf, n, "%s", m.ip);
    return true;
  case of::kNet:
    if (!sys_has(s, ONION_SYS_NET))
      return false;
    std::snprintf(buf, n, "%.0f/%.0f KB/s",
                  static_cast<double>(s.sys.net_rx_kbs),
                  static_cast<double>(s.sys.net_tx_kbs));
    return true;
  case of::kTid: {
    const char *tid = nullptr;
    if (s.sys_ok && s.sys.title_id[0])
      tid = s.sys.title_id;
    else if (s.fps_ok && s.fps.title_id[0])
      tid = s.fps.title_id;
    if (!tid)
      return false;
    std::snprintf(buf, n, "%.15s", tid);
    return true;
  }
  case of::kAppVer:
    if (!sys_has(s, ONION_SYS_APPVER))
      return false;
    std::snprintf(buf, n, "%.15s", s.sys.app_ver);
    return true;
  case of::kSdk:
    if (!sys_has(s, ONION_SYS_SDK))
      return false;
    std::snprintf(buf, n, "%x.%02x", (s.sys.game_sdk >> 24) & 0xFF,
                  (s.sys.game_sdk >> 16) & 0xFF);
    return true;
  case of::kFw:
    if (!sys_has(s, ONION_SYS_FW))
      return false;
    std::snprintf(buf, n, "%x.%02x", (s.sys.fw_version >> 24) & 0xFF,
                  (s.sys.fw_version >> 16) & 0xFF);
    return true;
  case of::kModel:
    if (sys_has(s, ONION_SYS_MODEL_NAME))
      std::snprintf(buf, n, "%.15s", s.sys.model_name);
    else if (sys_has(s, ONION_SYS_MODEL))
      std::snprintf(buf, n, "%u", s.sys.model_shape);
    else
      return false;
    return true;
  case of::kUptime: {
    if (!sys_has(s, ONION_SYS_UPTIME))
      return false;
    const unsigned long long up = s.sys.uptime_s;
    std::snprintf(buf, n, "%02lluh%02llum", up / 3600, (up / 60) % 60);
    return true;
  }
  case of::kKstuff:
    if (!sys_has(s, ONION_SYS_KSTUFF))
      return false;
    std::snprintf(buf, n, "%s", s.sys.kstuff ? "ON" : "OFF");
    return true;
  case of::kUser:
    if (!sys_has(s, ONION_SYS_USER))
      return false;
    std::snprintf(buf, n, "0x%X", static_cast<unsigned>(s.sys.user_id));
    return true;
  default:
    return false;
  }
}

/* ---- layout ------------------------------------------------------------- */

struct Place {
  int slot;
  std::string text;
  float x, y, w, h, margin_top;
};

struct Frame {
  std::vector<Place> places;
  bool bg = false;
  float bg_x = 0.f, bg_y = 0.f, bg_w = 0.f, bg_h = 0.f;
};

struct Metrics {
  float pt, scale, row_h, margin_top, screen_w, screen_h;
  bool bottom;
  ol::BarAlign align;
};

Metrics metrics_for(const ShelluiOverlaySnapshot &snap) {
  Metrics mt{};
  mt.pt = g_plan.pt;
  mt.scale = mt.pt / ol::kRefFontSize;
  mt.row_h = snap.layout.bar_h;
  mt.margin_top = snap.layout.label_margin_top;
  mt.screen_w = snap.layout.screen_w > 1.f ? snap.layout.screen_w
                                            : snap.layout.bar_w;
  mt.screen_h = snap.layout.screen_h;
  mt.bottom = ol::bar_edge_from_pos(snap.settings.overlay_pos) ==
              ol::BarEdge::Bottom;
  mt.align = ol::bar_align_from_value(snap.settings.overlay_align);
  return mt;
}

struct Item {
  int field;
  std::string value;
};

/** Gọn: one or more full-width rows, cells packed per row. */
void layout_bar(const std::vector<Item> &items, const Metrics &mt, Frame *out) {
  const float pair_gap = 8.f * mt.scale;
  const float val_gap = 10.f * mt.scale;
  const float sep_gap = 10.f * mt.scale;
  const float after_sep = 16.f * mt.scale;
  const float max_w = mt.screen_w - 2.f * ol::kEdgeInset;

  struct Piece {
    int slot;
    std::string text;
    float w;
  };
  struct Cell {
    std::vector<Piece> pieces; /* label, value, (sub-label,) value ... */
    std::vector<float> gaps;   /* gap after each piece inside the cell */
    float w = 0.f;
  };

  std::vector<Cell> cells;
  int last_group = -1;
  const char *last_label = nullptr;
  for (const Item &it : items) {
    const of::FieldInfo &info = of::kFields[it.field];
    const int group = static_cast<int>(info.group);
    if (group != last_group) {
      cells.emplace_back();
      last_group = group;
      last_label = nullptr;
    }
    Cell &c = cells.back();
    const bool merge = info.cont && last_label &&
                       std::strcmp(last_label, info.bar_label) == 0;
    if (!merge) {
      if (!c.pieces.empty())
        c.gaps.back() = val_gap;
      c.pieces.push_back({g_plan.label_slot[it.field], info.bar_label,
                          text_w(info.bar_label, mt.pt)});
      c.gaps.push_back(pair_gap);
    } else if (!c.gaps.empty()) {
      c.gaps.back() = val_gap;
    }
    c.pieces.push_back(
        {g_plan.value_slot[it.field], it.value, text_w(it.value, mt.pt)});
    c.gaps.push_back(0.f);
    last_label = info.bar_label;
  }
  for (Cell &c : cells) {
    c.w = 0.f;
    for (size_t i = 0; i < c.pieces.size(); ++i)
      c.w += c.pieces[i].w + c.gaps[i];
  }
  if (cells.empty())
    return;

  const float sep_w = text_w("|", mt.pt);
  const float sep_span = sep_gap + sep_w + after_sep;

  /* Greedy rows. */
  std::vector<std::vector<int>> rows(1);
  float row_w = 0.f;
  for (int i = 0; i < static_cast<int>(cells.size()); ++i) {
    const float add = (rows.back().empty() ? 0.f : sep_span) + cells[i].w;
    if (!rows.back().empty() && row_w + add > max_w) {
      rows.emplace_back();
      row_w = 0.f;
    }
    row_w += (rows.back().empty() ? 0.f : sep_span) + cells[i].w;
    rows.back().push_back(i);
  }

  const int nrows = static_cast<int>(rows.size());
  const float top = mt.bottom ? mt.screen_h - nrows * mt.row_h : 0.f;
  size_t sep_used = 0;
  for (int r = 0; r < nrows; ++r) {
    float w = 0.f;
    for (size_t k = 0; k < rows[r].size(); ++k)
      w += (k ? sep_span : 0.f) + cells[rows[r][k]].w;
    float x = ol::pack_origin(mt.screen_w, w, mt.align);
    const float y = top + r * mt.row_h;
    for (size_t k = 0; k < rows[r].size(); ++k) {
      if (k) {
        x += sep_gap;
        if (sep_used < g_plan.sep_slots.size())
          out->places.push_back({g_plan.sep_slots[sep_used++], "|", x, y,
                                 sep_w, mt.row_h, mt.margin_top});
        x += sep_w + after_sep;
      }
      const Cell &c = cells[rows[r][k]];
      for (size_t i = 0; i < c.pieces.size(); ++i) {
        out->places.push_back({c.pieces[i].slot, c.pieces[i].text, x, y,
                               c.pieces[i].w, mt.row_h, mt.margin_top});
        x += c.pieces[i].w + c.gaps[i];
      }
    }
  }
  out->bg = true;
  out->bg_x = 0.f;
  out->bg_y = top;
  out->bg_w = mt.screen_w;
  out->bg_h = nrows * mt.row_h;
}

/** Chi tiết: one column per group (header + label/value rows). */
void layout_detail(const std::vector<Item> &items, const Metrics &mt,
                   Frame *out) {
  const float pad_x = 14.f * mt.scale;
  const float pad_y = 4.f * mt.scale;
  const float col_gap = 28.f * mt.scale;
  const float lv_gap = 14.f * mt.scale;
  const float max_w = mt.screen_w - 2.f * ol::kEdgeInset - 2.f * pad_x;

  struct Col {
    int group;
    std::vector<const Item *> rows;
    float lw = 0.f, vw = 0.f, w = 0.f;
  };
  std::vector<Col> cols;
  for (const Item &it : items) {
    const int g = static_cast<int>(of::kFields[it.field].group);
    if (cols.empty() || cols.back().group != g)
      cols.push_back({g, {}, 0.f, 0.f, 0.f});
    cols.back().rows.push_back(&it);
  }
  if (cols.empty())
    return;
  for (Col &c : cols) {
    c.lw = text_w(of::kGroupTags[c.group], mt.pt);
    for (const Item *it : c.rows) {
      c.lw = std::fmax(c.lw, text_w(of::kFields[it->field].detail_label, mt.pt));
      c.vw = std::fmax(c.vw, text_w(it->value, mt.pt));
    }
    c.w = c.lw + lv_gap + c.vw;
  }

  /* Bands of columns that fit the screen width. */
  std::vector<std::vector<int>> bands(1);
  float band_w = 0.f;
  for (int i = 0; i < static_cast<int>(cols.size()); ++i) {
    const float add = (bands.back().empty() ? 0.f : col_gap) + cols[i].w;
    if (!bands.back().empty() && band_w + add > max_w) {
      bands.emplace_back();
      band_w = 0.f;
    }
    band_w += (bands.back().empty() ? 0.f : col_gap) + cols[i].w;
    bands.back().push_back(i);
  }

  float content_w = 0.f, content_h = 0.f;
  std::vector<float> band_h(bands.size(), 0.f);
  for (size_t b = 0; b < bands.size(); ++b) {
    float w = 0.f;
    size_t rows = 0;
    for (size_t k = 0; k < bands[b].size(); ++k) {
      const Col &c = cols[bands[b][k]];
      w += (k ? col_gap : 0.f) + c.w;
      rows = std::max(rows, c.rows.size() + 1);
    }
    band_h[b] = static_cast<float>(rows) * mt.row_h;
    content_w = std::fmax(content_w, w);
    content_h += band_h[b] + (b ? pad_y * 2.f : 0.f);
  }

  const float box_w = content_w + 2.f * pad_x;
  const float box_h = content_h + 2.f * pad_y;
  const float box_x = ol::pack_origin(mt.screen_w, box_w, mt.align);
  const float box_y = mt.bottom ? mt.screen_h - box_h : 0.f;

  float y_band = box_y + pad_y;
  for (size_t b = 0; b < bands.size(); ++b) {
    float x = box_x + pad_x;
    for (size_t k = 0; k < bands[b].size(); ++k) {
      const Col &c = cols[bands[b][k]];
      if (k)
        x += col_gap;
      const char *tag = of::kGroupTags[c.group];
      out->places.push_back({g_plan.header_slot[c.group], tag, x, y_band,
                             text_w(tag, mt.pt), mt.row_h, mt.margin_top});
      float y = y_band + mt.row_h;
      for (const Item *it : c.rows) {
        const char *lab = of::kFields[it->field].detail_label;
        out->places.push_back({g_plan.label_slot[it->field], lab, x, y,
                               text_w(lab, mt.pt), mt.row_h, mt.margin_top});
        const float vw = text_w(it->value, mt.pt);
        out->places.push_back({g_plan.value_slot[it->field], it->value,
                               x + c.lw + lv_gap + (c.vw - vw), y, vw,
                               mt.row_h, mt.margin_top});
        y += mt.row_h;
      }
      x += c.w;
    }
    y_band += band_h[b] + pad_y * 2.f;
  }
  out->bg = true;
  out->bg_x = box_x;
  out->bg_y = box_y;
  out->bg_w = box_w;
  out->bg_h = box_h;
}

/** Chỉ FPS: large FPS value, "FPS", separator, frame time. */
void layout_fps(const std::vector<Item> &items, const Metrics &mt, Frame *out) {
  std::string fps = "--", ft;
  for (const Item &it : items) {
    if (it.field == of::kFps)
      fps = it.value;
    else if (it.field == of::kFt)
      ft = it.value;
  }
  const float pad_x = 12.f * mt.scale;
  const float gap = 10.f * mt.scale;
  const float big_pt = g_plan.big_pt;
  const float big_h = big_pt + ol::kBarExtra;
  const float small_top = mt.margin_top + (big_pt - mt.pt) * 0.72f;

  const float w_big = text_w(fps, big_pt);
  const float w_unit = text_w("FPS", mt.pt);
  const float w_sep = text_w("|", mt.pt);
  const float w_ft = text_w(ft, mt.pt);
  float content = w_big + gap + w_unit;
  if (!ft.empty())
    content += gap + w_sep + gap + w_ft;
  const float box_w = content + 2.f * pad_x;
  const float box_x = ol::pack_origin(mt.screen_w, box_w, mt.align);
  const float box_y = mt.bottom ? mt.screen_h - big_h : 0.f;

  float x = box_x + pad_x;
  out->places.push_back(
      {g_plan.big_slot, fps, x, box_y, w_big, big_h, mt.margin_top});
  x += w_big + gap;
  out->places.push_back(
      {g_plan.unit_slot, "FPS", x, box_y, w_unit, big_h, small_top});
  x += w_unit + gap;
  if (!ft.empty() && !g_plan.sep_slots.empty()) {
    out->places.push_back(
        {g_plan.sep_slots[0], "|", x, box_y, w_sep, big_h, small_top});
    x += w_sep + gap;
    out->places.push_back({g_plan.value_slot[of::kFt], ft, x, box_y, w_ft,
                           big_h, small_top});
  }
  out->bg = true;
  out->bg_x = box_x;
  out->bg_y = box_y;
  out->bg_w = box_w;
  out->bg_h = big_h;
}

/* ---- apply -------------------------------------------------------------- */

bool differs(float a, float b) { return std::fabs(a - b) > 0.5f; }

void apply_slot(MonoObject *root, int index, Slot &slot, const Place *p,
                uint32_t want_rgb) {
  if (!p) {
    if (!slot.placed)
      return;
    MonoObject *cell = find_widget(root, (slot_name(index) + "_cell").c_str());
    if (cell)
      Set_Property(ui2_class("Panel"), cell, "X", kOff);
    slot.placed = false;
    slot.x = kOff;
    return;
  }
  const std::string name = slot_name(index);
  /* Pad the widget width so an underestimated text is not clipped. */
  const float widget_w = p->w * 1.15f + 6.f;
  if (!slot.placed || differs(slot.x, p->x) || differs(slot.y, p->y) ||
      differs(slot.w, widget_w) || differs(slot.h, p->h)) {
    MonoObject *cell = find_widget(root, (name + "_cell").c_str());
    if (cell) {
      MonoClass *panel_cls = ui2_class("Panel");
      Set_Property(panel_cls, cell, "X", p->x);
      Set_Property(panel_cls, cell, "Y", p->y);
      Set_Property(panel_cls, cell, "Width", widget_w);
      Set_Property(panel_cls, cell, "Height", p->h);
    }
    slot.x = p->x;
    slot.y = p->y;
    slot.h = p->h;
  }
  const bool width_changed = differs(slot.w, widget_w);
  const bool margin_changed = differs(slot.margin_top, p->margin_top);
  const bool text_changed = slot.text != p->text;
  if (width_changed || margin_changed || text_changed) {
    MonoObject *label = find_widget(root, name.c_str());
    if (label) {
      MonoClass *label_cls = ui2_class("Label");
      if (width_changed)
        Set_Property(label_cls, label, "Width", widget_w);
      if (margin_changed)
        Set_Property(label_cls, label, "MarginTop", p->margin_top);
      if (text_changed)
        Set_Property(label_cls, label, "Text",
                     mono_string_new(Root_Domain, p->text.c_str()));
    }
    slot.w = widget_w;
    slot.margin_top = p->margin_top;
    slot.text = p->text;
  }
  /* Warm / hot values change colour (only when it changes: one lookup). */
  if (want_rgb != slot.shown_rgb) {
    MonoObject *label = find_widget(root, name.c_str());
    MonoObject *color = nullptr;
    if (label) {
      float r, g, b;
      rgb_to_float(want_rgb, &r, &g, &b);
      color = CreateUIColor(r, g, b, 1.0f);
    }
    if (color) {
      Set_Property_Invoke(ui2_class("Label"), label, "TextColor", color);
      slot.shown_rgb = want_rgb;
    }
  }
  slot.placed = true;
}

void apply_background(MonoObject *root, const Frame &fr, bool enabled) {
  MonoObject *bg = nullptr;
  const bool show = enabled && fr.bg && fr.bg_w > 0.f && fr.bg_h > 0.f;
  if (!show) {
    if (g_plan.bg_shown && (bg = find_widget(root, kBgName)))
      Set_Property(ui2_class("Panel"), bg, "X", kOff);
    g_plan.bg_shown = false;
    return;
  }
  if (g_plan.bg_shown && !differs(g_plan.bg_x, fr.bg_x) &&
      !differs(g_plan.bg_y, fr.bg_y) && !differs(g_plan.bg_w, fr.bg_w) &&
      !differs(g_plan.bg_h, fr.bg_h))
    return;
  if (!(bg = find_widget(root, kBgName)))
    return;
  MonoClass *panel_cls = ui2_class("Panel");
  Set_Property(panel_cls, bg, "X", fr.bg_x);
  Set_Property(panel_cls, bg, "Y", fr.bg_y);
  Set_Property(panel_cls, bg, "Width", fr.bg_w);
  Set_Property(panel_cls, bg, "Height", fr.bg_h);
  g_plan.bg_x = fr.bg_x;
  g_plan.bg_y = fr.bg_y;
  g_plan.bg_w = fr.bg_w;
  g_plan.bg_h = fr.bg_h;
  g_plan.bg_shown = true;
}

bool create_background(MonoObject *root) {
  MonoClass *panel_cls = ui2_class("Panel");
  if (!panel_cls)
    return false;
  MonoObject *panel = New_Object(panel_cls);
  if (!panel)
    return false;
  mono_runtime_object_init(panel);
  Set_Property(panel_cls, panel, "Name", mono_string_new(Root_Domain, kBgName));
  Set_Property(panel_cls, panel, "X", kOff);
  Set_Property(panel_cls, panel, "Y", kOff);
  Set_Property(panel_cls, panel, "Width", 10.0f);
  Set_Property(panel_cls, panel, "Height", 10.0f);
  MonoObject *color = CreateUIColor(0.f, 0.f, 0.f, kBgAlpha);
  if (color)
    Set_Property_Invoke(panel_cls, panel, "BackgroundColor", color);
  Set_Property(panel_cls, panel, "BackgroundVisibility", true);
  Set_Property(panel_cls, panel, "BackgroundOpacity", 1.0f);
  Set_Property(panel_cls, panel, "BackgroundStyle", 1);
  /* Appended first so every text cell draws on top of it. */
  Widget_Append_Child(root, panel);
  return true;
}

/* ---- remote-shot export (overlay_panel_json.hpp) ------------------------ */

namespace pj = onion::shellui::panel_json;

/** Colour a slot is drawn in: a value's own warm / hot colour, else the
 *  slot's. */
uint32_t applied_rgb(const Slot &sl, const uint32_t *value_rgb) {
  const uint32_t own = value_rgb && sl.role == Role::Value && sl.field >= 0 &&
                               sl.field < of::kFieldCount
                           ? value_rgb[sl.field]
                           : 0u;
  return own ? own : sl.rgb;
}

/* A switch that could not be removed is answered once, not every frame. */
struct ShotSwitch {
  bool stuck = false;
  ino_t ino = 0;
  time_t mtime = 0;
};
ShotSwitch g_switch;

/** True when the PC asked for the panel: /data/onion-overlay-shot exists, as
 *  an empty file or a folder. One stat() when it does not. */
bool shot_requested(bool *is_dir) {
  struct stat st;
  if (stat(pj::kSwitchShellui, &st) != 0) {
    g_switch.stuck = false;
    return false;
  }
  if (g_switch.stuck && st.st_ino == g_switch.ino &&
      st.st_mtime == g_switch.mtime)
    return false;
  g_switch.ino = st.st_ino;
  g_switch.mtime = st.st_mtime;
  *is_dir = S_ISDIR(st.st_mode);
  return true;
}

std::string local_time_now() {
  const time_t t = time(nullptr);
  struct tm tm {};
  if (!localtime_r(&t, &tm))
    return {};
  char b[32];
  if (std::strftime(b, sizeof(b), "%Y-%m-%d %H:%M:%S", &tm) == 0)
    return {};
  return b;
}

/** Writes the JSON (.tmp, then rename) and removes the switch. */
void write_shot(pj::Shot &shot, bool is_dir) {
  shot.time = local_time_now();
  shot.font_style = kFontStyle;
  shot.font_weight = kFontWeight;
  const std::string s = pj::to_json(shot);
  bool ok = false;
  int err = 0;
  const int fd = open(pj::kTmpShellui, O_WRONLY | O_CREAT | O_TRUNC, 0666);
  if (fd >= 0) {
    size_t off = 0;
    while (off < s.size()) {
      const ssize_t n = write(fd, s.data() + off, s.size() - off);
      if (n <= 0)
        break;
      off += static_cast<size_t>(n);
    }
    ok = off == s.size();
    if (!ok)
      err = errno;
    close(fd);
    if (ok && rename(pj::kTmpShellui, pj::kJsonShellui) != 0) {
      ok = false;
      err = errno;
    }
    if (!ok)
      unlink(pj::kTmpShellui);
  } else {
    err = errno;
  }
  const bool removed =
      (is_dir ? rmdir(pj::kSwitchShellui) : unlink(pj::kSwitchShellui)) == 0;
  g_switch.stuck = !removed;
  LOG_INFO("overlay-mod: shot panel %s (errno %d): shown=%d %s, %zu items, "
           "%zu bytes; switch %s",
           ok ? "written" : "NOT written", ok ? 0 : err, shot.shown ? 1 : 0,
           shot.reason.c_str(), shot.items.size(), s.size(),
           removed ? "removed" : "NOT removed");
}

/** The PC asked but nothing is on screen: say why. */
void export_not_shown(const char *reason) {
  bool is_dir = false;
  if (!shot_requested(&is_dir))
    return;
  pj::Shot shot;
  shot.reason = reason;
  if (g_plan.layout >= 0)
    shot.layout = of::layout_name(g_plan.layout);
  write_shot(shot, is_dir);
}

/** The PC asked: every placed text with the colour applied, and the
 *  background as apply_background() shows it. */
void export_shown(const Frame &fr, const Metrics &mt, const char *tid,
                  bool background, const uint32_t *value_rgb) {
  bool is_dir = false;
  if (!shot_requested(&is_dir))
    return;
  pj::Shot shot;
  shot.shown = true;
  shot.title = tid ? tid : "";
  shot.layout = of::layout_name(g_plan.layout);
  shot.screen_w = mt.screen_w;
  shot.screen_h = mt.screen_h;
  /* CreateUIFont takes an int size. */
  shot.pt = static_cast<int>(g_plan.pt);
  shot.big_pt = static_cast<int>(g_plan.big_pt);
  shot.bg = background && fr.bg && fr.bg_w > 0.f && fr.bg_h > 0.f;
  shot.bg_x = fr.bg_x;
  shot.bg_y = fr.bg_y;
  shot.bg_w = fr.bg_w;
  shot.bg_h = fr.bg_h;
  shot.bg_alpha = kBgAlpha;
  shot.items.reserve(fr.places.size());
  for (const Place &p : fr.places) {
    if (p.slot < 0 || p.slot >= static_cast<int>(g_plan.slots.size()))
      continue;
    const Slot &sl = g_plan.slots[p.slot];
    pj::Item it;
    it.slot = p.slot;
    it.text = p.text;
    it.x = p.x;
    it.y = p.y;
    it.w = p.w;
    it.h = p.h;
    it.mt = p.margin_top;
    it.rgb = applied_rgb(sl, value_rgb);
    it.big = sl.big;
    shot.items.push_back(std::move(it));
  }
  write_shot(shot, is_dir);
}

} // namespace

void export_panel_off() { export_not_shown("overlay off"); }

uint64_t active_fields(const onion::Settings &cfg) {
  if (!cfg.overlay_enabled)
    return 0;
  return of::active_mask(cfg.overlay_layout, cfg.overlay_bar_fields,
                         cfg.overlay_detail_fields);
}

bool structure_changed(const onion::Settings &a, const onion::Settings &b) {
  return a.overlay_enabled != b.overlay_enabled ||
         a.overlay_background != b.overlay_background ||
         a.overlay_layout != b.overlay_layout ||
         a.overlay_bar_fields != b.overlay_bar_fields ||
         a.overlay_detail_fields != b.overlay_detail_fields ||
         a.overlay_font_size != b.overlay_font_size ||
         a.overlay_pos != b.overlay_pos || a.overlay_align != b.overlay_align;
}

void remove_all() {
  MonoObject *root = game_root();
  if (root) {
    const int n = std::max<int>(static_cast<int>(g_plan.slots.size()), 0);
    for (int i = 0; i < n; ++i) {
      remove_widget(root, (slot_name(i) + "_cell").c_str());
      remove_widget(root, slot_name(i).c_str());
    }
    remove_widget(root, kBgName);
  }
  g_plan = Plan{};
}

bool rebuild() {
  remove_all();
  MonoObject *root = game_root();
  float screen_w = 0.f, screen_h = 0.f;
  if (!root || !resolve_root_dimensions(root, &screen_w, &screen_h))
    return false;
  apply_overlay_layout(screen_w, screen_h);
  const ShelluiOverlaySnapshot snap = shellui_overlay_snapshot();
  const onion::Settings &cfg = snap.settings;

  Plan plan;
  plan.layout = cfg.overlay_layout;
  plan.mask = active_fields(cfg);
  plan.font_size = cfg.overlay_font_size;
  plan.background = cfg.overlay_background;
  plan.edge = cfg.overlay_pos;
  plan.align = cfg.overlay_align;
  plan.pt = static_cast<float>(onion::overlay_font_pt(cfg.overlay_font_size));
  plan.big_pt = std::round(plan.pt * 1.6f);
  for (int &v : plan.label_slot)
    v = -1;
  for (int &v : plan.value_slot)
    v = -1;
  for (int &v : plan.header_slot)
    v = -1;

  if (!cfg.overlay_enabled || plan.mask == 0) {
    plan.created = true;
    g_plan = plan;
    return true;
  }

  auto add = [&](Role role, int field, int group, uint32_t rgb, bool big) {
    Slot s;
    s.role = role;
    s.field = field;
    s.group = group;
    s.rgb = rgb;
    s.shown_rgb = rgb;
    s.big = big;
    plan.slots.push_back(s);
    return static_cast<int>(plan.slots.size()) - 1;
  };

  bool groups_seen[of::kGroupCount] = {};
  if (plan.layout == of::kLayoutFps) {
    plan.big_slot = add(Role::Big, of::kFps, 0, 0xFFFFFF, true);
    plan.unit_slot = add(Role::Label, of::kFps, 0, of::kGroupColors[0], false);
    plan.value_slot[of::kFt] = add(Role::Value, of::kFt, 0, 0xFFFFFF, false);
    plan.sep_slots.push_back(add(Role::Sep, -1, -1, 0xBFBFBF, false));
  } else {
    for (const of::FieldInfo &info : of::kFields) {
      if (!of::has(plan.mask, info.field))
        continue;
      const int g = static_cast<int>(info.group);
      if (!groups_seen[g]) {
        groups_seen[g] = true;
        if (plan.layout == of::kLayoutDetail)
          plan.header_slot[g] =
              add(Role::Header, -1, g, of::kGroupColors[g], false);
      }
      plan.label_slot[info.field] =
          add(Role::Label, info.field, g, of::kGroupColors[g], false);
      plan.value_slot[info.field] =
          add(Role::Value, info.field, g, 0xFFFFFF, false);
    }
    /* One separator per break between cells. A cell ends where the group
     * changes in draw order, so a group can make more than one cell (RENDER
     * and UPS come after PWR): count the breaks, not the groups. */
    if (plan.layout == of::kLayoutBar) {
      int cells = 0, last = -1;
      for (const of::Field f : of::kDisplayOrder.f) {
        if (!of::has(plan.mask, f))
          continue;
        const int g = static_cast<int>(of::kFields[f].group);
        if (g != last)
          ++cells;
        last = g;
      }
      for (int i = 0; i + 1 < cells; ++i)
        plan.sep_slots.push_back(add(Role::Sep, -1, -1, 0xBFBFBF, false));
    }
  }
  if (static_cast<int>(plan.slots.size()) > kMaxSlots) {
    LOG_ERROR("overlay-mod: %zu slots exceed the limit", plan.slots.size());
    return false;
  }

  MonoObject *font = CreateUIFont(static_cast<int>(plan.pt), kFontStyle,
                                  kFontWeight);
  MonoObject *big_font =
      plan.big_slot >= 0
          ? CreateUIFont(static_cast<int>(plan.big_pt), kFontStyle, kFontWeight)
          : nullptr;
  if (!font || (plan.big_slot >= 0 && !big_font))
    return false;

  g_plan = plan;
  g_plan.created = true;
  if (cfg.overlay_background)
    create_background(root);
  bool ok = true;
  const float row_h = snap.layout.bar_h;
  for (int i = 0; i < static_cast<int>(g_plan.slots.size()); ++i) {
    const Slot &s = g_plan.slots[i];
    if (!create_slot(root, i, s, s.big ? big_font : font,
                     s.big ? plan.big_pt + ol::kBarExtra : row_h,
                     snap.layout.label_margin_top))
      ok = false;
  }
  if (!ok)
    LOG_ERROR("overlay-mod: some widgets were not created");
  LOG_INFO("overlay-mod: layout=%s fields=%s slots=%zu",
           of::layout_name(plan.layout),
           of::serialize_mask(plan.mask).c_str(), g_plan.slots.size());
  return true;
}

void render(const ShellMetrics &metrics) {
  if (!g_plan.created || g_plan.slots.empty()) {
    export_not_shown("overlay not built yet");
    return;
  }
  const ShelluiOverlaySnapshot snap = shellui_overlay_snapshot();
  const onion::Settings &cfg = snap.settings;
  if (!cfg.overlay_enabled || cfg.overlay_layout != g_plan.layout ||
      active_fields(cfg) != g_plan.mask ||
      cfg.overlay_font_size != g_plan.font_size) {
    export_not_shown("overlay rebuild pending");
    return; /* rebuild pending */
  }

  Sources src;
  src.cfg = &cfg;
  src.m = &metrics;
  if (of::mask_needs_fps(g_plan.mask))
    src.fps_ok = onion_fps_read(&src.fps) == 0;
  if (of::mask_needs_frame_stats(g_plan.mask))
    src.frame_ok = onion_frame_stats_read(&src.frame) == 0;
  if (of::mask_needs_sys_stats(g_plan.mask) || of::has(g_plan.mask, of::kTid) ||
      of::mask_needs_sensors(g_plan.mask))
    src.sys_ok = onion_sys_stats_read(&src.sys) == 0;

  /* GTA VI-only fields (the FG tool's numbers) stay hidden in other titles. */
  const char *tid = nullptr;
  if (src.sys_ok && src.sys.title_id[0])
    tid = src.sys.title_id;
  else if (src.fps_ok && src.fps.title_id[0])
    tid = src.fps.title_id;
  const bool gtavi = of::title_is_gtavi(tid);

  std::vector<Item> items;
  items.reserve(of::kFieldCount);
  char buf[96];
  uint32_t value_rgb[of::kFieldCount] = {};
  for (const of::Field f : of::kDisplayOrder.f) {
    const of::FieldInfo &info = of::kFields[f];
    if (!of::has(g_plan.mask, info.field))
      continue;
    if (!gtavi && of::gtavi_only(info.field))
      continue;
    if (field_text(info.field, src, buf, sizeof(buf), &value_rgb[info.field]))
      items.push_back({info.field, buf});
  }

  const Metrics mt = metrics_for(snap);
  if (mt.screen_w <= 1.f || mt.screen_h <= 1.f) {
    export_not_shown("screen size unknown");
    return;
  }
  Frame fr;
  if (g_plan.layout == of::kLayoutDetail)
    layout_detail(items, mt, &fr);
  else if (g_plan.layout == of::kLayoutFps)
    layout_fps(items, mt, &fr);
  else
    layout_bar(items, mt, &fr);

  MonoObject *root = game_root();
  if (!root) {
    export_not_shown("game scene not ready");
    return;
  }
  std::vector<const Place *> by_slot(g_plan.slots.size(), nullptr);
  for (const Place &p : fr.places)
    if (p.slot >= 0 && p.slot < static_cast<int>(by_slot.size()))
      by_slot[p.slot] = &p;
  for (int i = 0; i < static_cast<int>(g_plan.slots.size()); ++i)
    apply_slot(root, i, g_plan.slots[i], by_slot[i],
               applied_rgb(g_plan.slots[i], value_rgb));
  apply_background(root, fr, cfg.overlay_background);
  if (fr.places.empty())
    export_not_shown("no field has a value yet");
  else
    export_shown(fr, mt, tid, cfg.overlay_background, value_rgb);
}

} // namespace onion::shellui::overlay_mod

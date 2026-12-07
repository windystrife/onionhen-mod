/* Copyright (C) 2026 OnionHEN Mod contributors — GPL-3.0-or-later.
 *
 * OnionHEN Mod overlay field registry.
 *
 * PHU v1.14.5 also lists CPU FREQ, GPU FREQ, RENDER and APU TEMP. Its binary
 * has no source for the first three (always -1, never drawn), and its APU
 * TEMP is sceKernelGetCpuTemperature, i.e. the same value as CPU TEMP, so
 * none of them is offered here.
 *
 * One bit per field in Settings::overlay_bar_fields / overlay_detail_fields.
 * Bit positions are persisted only through the CSV ids below (config.ini
 * stores names, never numbers), so the enum may be reordered as long as the
 * ids stay stable. Header-only so daemon, ShellUI and host tests share it.
 */
#pragma once

#ifdef __cplusplus
extern "C++" {

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace onion::overlay_fields {

enum class Group : uint8_t { Perf, Cpu, Gpu, Mem, Pwr, Net, Sys };
inline constexpr int kGroupCount = 7;

/** Where the value of a field is produced. */
enum class Source : uint8_t {
  Fps,     /**< daemon libonion_fps seqlock (existing) */
  Frame,   /**< daemon frame-stats seqlock (Mod) */
  Sys,     /**< daemon sys-stats seqlock (Mod) */
  ShellUI, /**< sampled inside ShellUI like stock OnionHEN */
};

enum Field : uint8_t {
  kFps,
  kFt,
  kLow1,
  kLow01,
  kFpsMax,
  kP50,
  kP95,
  kP99,
  kStutter,
  kVsync,
  kFpsSrc,
  kRes,
  kCpuTemp,
  kCpuUsage,
  kCpuAll,
  kGpuTemp,
  kVram,
  kRam,
  kRss,
  kThreads,
  kProc,
  kPwr,
  kFan,
  kFanMode,
  kPTime,
  kBoots,
  kPwrCause,
  kIp,
  kNet,
  kTid,
  kAppVer,
  kSdk,
  kFw,
  kModel,
  kUptime,
  kKstuff,
  kUser,
  kRender,
  kThrCpu,
  kGameCpu,
  kDraws,
  kFg,
  kUps,
  kApuW,
  kGpuMhz,
  kFgTotal,
  kFgReal,
  kFgGen,
  kHdr,
  kGpuMs,
  kPrims,
  kFieldCount
};
static_assert(kFieldCount <= 64, "field mask is a uint64_t");

struct FieldInfo {
  Field field;
  const char *id;           /**< CSV token in config.ini and Toolbox id suffix */
  const char *bar_label;    /**< short overlay label (Gọn layout) */
  const char *detail_label; /**< overlay label in the Chi tiết layout */
  Group group;
  Source source;
  /** In the Gọn layout, drop the label when the previous visible field in the
   *  same group carries the same bar_label (CPU 61°C 43% 3500MHz). */
  bool cont;
};

// clang-format off
inline constexpr FieldInfo kFields[kFieldCount] = {
  {kFps,      "fps",       "FPS",    "FPS",          Group::Perf, Source::Fps,     false},
  {kFt,       "ft",        "FT",     "FRAME",        Group::Perf, Source::Frame,   false},
  {kLow1,     "low1",      "1%L",    "1% LOW",       Group::Perf, Source::Frame,   false},
  {kLow01,    "low01",     "0.1%L",  "0.1% LOW",     Group::Perf, Source::Frame,   false},
  {kFpsMax,   "fpsmax",    "MAX",    "FPS MAX",      Group::Perf, Source::Frame,   false},
  {kP50,      "p50",       "P50",    "FRAME P50",    Group::Perf, Source::Frame,   false},
  {kP95,      "p95",       "P95",    "FRAME P95",    Group::Perf, Source::Frame,   false},
  {kP99,      "p99",       "P99",    "FRAME P99",    Group::Perf, Source::Frame,   false},
  {kStutter,  "stutter",   "STUT",   "STUTTER",      Group::Perf, Source::Frame,   false},
  {kVsync,    "vsync",     "VSYNC",  "FPS V-SYNC",   Group::Perf, Source::Fps,     false},
  {kFpsSrc,   "fpssrc",    "SRC",    "FPS SOURCE",   Group::Perf, Source::Fps,     false},
  {kRes,      "res",       "RES",    "RES",          Group::Perf, Source::Sys,     false},
  {kCpuTemp,  "cpu_temp",  "CPU",    "CPU TEMP",     Group::Cpu,  Source::ShellUI, false},
  {kCpuUsage, "cpu_usage", "CPU",    "CPU",          Group::Cpu,  Source::ShellUI, true},
  {kCpuAll,   "cpu_all",   "CPU",    "CPU ALL",      Group::Cpu,  Source::ShellUI, true},
  {kGpuTemp,  "gpu_temp",  "GPU",    "GPU TEMP",     Group::Gpu,  Source::ShellUI, false},
  {kVram,     "vram",      "VRAM",   "VRAM",         Group::Gpu,  Source::ShellUI, false},
  {kRam,      "ram",       "RAM",    "RAM",          Group::Mem,  Source::ShellUI, false},
  {kRss,      "rss",       "RSS",    "RSS",          Group::Mem,  Source::Sys,     false},
  {kThreads,  "threads",   "THR",    "THREADS",      Group::Mem,  Source::Sys,     false},
  {kProc,     "proc",      "PROC",   "PROC",         Group::Mem,  Source::Sys,     false},
  {kPwr,      "pwr",       "PWR",    "PWR",          Group::Pwr,  Source::Sys,     false},
  {kFan,      "fan",       "FAN",    "FAN",          Group::Pwr,  Source::ShellUI, false},
  {kFanMode,  "fan_thr",   "FAN",    "FAN MODE",     Group::Pwr,  Source::ShellUI, true},
  {kPTime,    "ptime",     "PTIME",  "POWER TIME",   Group::Pwr,  Source::Sys,     false},
  {kBoots,    "boots",     "BOOTS",  "BOOTS",        Group::Pwr,  Source::Sys,     false},
  {kPwrCause, "pwrcause",  "CAUSE",  "PWRCAUSE",     Group::Pwr,  Source::Sys,     false},
  {kIp,       "ip",        "IP",     "IP",           Group::Net,  Source::ShellUI, false},
  {kNet,      "net",       "NET",    "NET",          Group::Net,  Source::Sys,     false},
  {kTid,      "tid",       "TID",    "TID",          Group::Sys,  Source::Fps,     false},
  {kAppVer,   "appver",    "VER",    "APP VER",      Group::Sys,  Source::Sys,     false},
  {kSdk,      "sdk",       "SDK",    "GAME SDK",     Group::Sys,  Source::Sys,     false},
  {kFw,       "fw",        "FW",     "FW",           Group::Sys,  Source::Sys,     false},
  {kModel,    "model",     "MODEL",  "MODEL",        Group::Sys,  Source::Sys,     false},
  {kUptime,   "uptime",    "UP",     "UPTIME",       Group::Sys,  Source::Sys,     false},
  {kKstuff,   "kstuff",    "KSTUFF", "KSTUFF",       Group::Sys,  Source::Sys,     false},
  {kUser,     "user",      "USER",   "USER",         Group::Sys,  Source::Sys,     false},
  /* RENDER: the FG tool's upscaler input (rin in /data/ps5-fg-status.txt)
   * while that file is fresh, else the GPU context-register vote. */
  {kRender,   "render",    "RENDER", "RENDER",       Group::Perf, Source::Sys,     false},
  /* Per-thread CPU time of the title (onion/thread_cpu.hpp): the two busiest
   * threads by name with CPU ms per frame, and all title threads in cores. */
  {kThrCpu,   "thr_cpu",   "THR",    "CPU THREAD",   Group::Cpu,  Source::Sys,     false},
  {kGameCpu,  "game_cpu",  "GAME",   "GAME CPU",     Group::Cpu,  Source::Sys,     false},
  /* Draw calls per frame, counted in the title by the onion_drawstat plugin
   * (plugins/drawstat) and divided by flips in daemon_draw_stat.cpp. */
  {kDraws,    "draws",     "DRAW",   "DRAWS",        Group::Gpu,  Source::Sys,     false},
  /* Frame generation and upscaling as the FG tool in the title reports them
   * in /data/ps5-fg-status.txt (onion/fg_status.hpp, daemon_fg_status.cpp). */
  {kFg,       "fg",        "FG",     "FG",           Group::Perf, Source::Sys,     false},
  {kUps,      "ups",       "UPS",    "UPSCALE",      Group::Perf, Source::Sys,     false},
  /* From the FG tool's sensor line (/data/ps5-framegen-logs/ps5-fg-sensors.txt)
   * and the measured real= / total= of its status line (out= / base= when the
   * tool does not send them). */
  {kApuW,     "apu_w",     "APU",    "APU POWER",    Group::Pwr,  Source::Sys,     false},
  {kGpuMhz,   "gpu_mhz",   "GPU",    "GPU CLOCK",    Group::Gpu,  Source::Sys,     true},
  {kFgTotal,  "fg_total",  "FRAME",  "FRAME TOTAL",  Group::Perf, Source::Sys,     false},
  {kFgReal,   "fg_real",   "REAL",   "FRAME REAL",   Group::Perf, Source::Sys,     false},
  /* The FG tool's menu chips: generated frames per second (FRAME - REAL), and
   * the picture it presents (hdr= of its status line). */
  {kFgGen,    "fg_gen",    "GEN",    "FRAME GEN",    Group::Perf, Source::Sys,     false},
  {kHdr,      "hdr",       "OUT",    "OUTPUT",       Group::Perf, Source::Sys,     false},
  /* GPU time per frame and primitives sent per frame, from the FG tool's
   * status line (gpu= gb= gfg= / prims= papx=), like UE's stat unit / stat
   * rhi. Off by default. */
  {kGpuMs,    "gpu_ms",    "GPU",    "GPU TIME",     Group::Perf, Source::Sys,     false},
  {kPrims,    "prims",     "PRIM",   "PRIMS",        Group::Gpu,  Source::Sys,     false},
};
// clang-format on

namespace detail {
constexpr bool registry_in_order() {
  for (int i = 0; i < kFieldCount; ++i) {
    if (static_cast<int>(kFields[i].field) != i)
      return false;
  }
  return true;
}
} // namespace detail
static_assert(detail::registry_in_order(), "kFields must follow enum order");

/**
 * The order the overlay draws fields in: the registry's, except that the FG
 * tool's frame rates (FRAME, REAL, GEN, FG) follow FPS / FT, so the two FPS
 * sources sit side by side (owner 12-06: "để gần fps của onionhen").
 */
struct DisplayOrder {
  Field f[kFieldCount];
};
namespace detail {
constexpr bool is_moved(Field f) {
  return f == kFgTotal || f == kFgReal || f == kFgGen || f == kFg ||
         f == kGpuMs || f == kPrims;
}
constexpr DisplayOrder make_display_order() {
  DisplayOrder o{};
  int n = 0;
  for (int i = 0; i < kFieldCount; ++i) {
    const Field f = static_cast<Field>(i);
    if (is_moved(f))
      continue;
    o.f[n++] = f;
    if (f == kFt) {
      o.f[n++] = kFgTotal;
      o.f[n++] = kFgReal;
      o.f[n++] = kFgGen;
      o.f[n++] = kFg;
      o.f[n++] = kGpuMs;
    } else if (f == kDraws) {
      o.f[n++] = kPrims;
    }
  }
  return o;
}
constexpr bool display_order_is_permutation(const DisplayOrder &o) {
  for (int i = 0; i < kFieldCount; ++i) {
    int seen = 0;
    for (int j = 0; j < kFieldCount; ++j)
      seen += static_cast<int>(o.f[j]) == i ? 1 : 0;
    if (seen != 1)
      return false;
  }
  return true;
}
} // namespace detail
inline constexpr DisplayOrder kDisplayOrder = detail::make_display_order();
static_assert(detail::display_order_is_permutation(kDisplayOrder),
              "kDisplayOrder must list every field once");

/** Group tag shown as the column header in the Chi tiết layout. */
inline constexpr const char *kGroupTags[kGroupCount] = {
    "PERF", "CPU", "GPU", "MEM", "PWR", "NET", "SYS"};

/** Group colour, 0xRRGGBB, from the stock OnionHEN palette. */
inline constexpr uint32_t kGroupColors[kGroupCount] = {
    0xFFE600u, 0x66FF66u, 0xB366FFu, 0xFFB34Du, 0x33E0FFu, 0x80B3FFu, 0xC9C9D6u};

inline constexpr int kLayoutBar = 0;
inline constexpr int kLayoutDetail = 1;
inline constexpr int kLayoutFps = 2;

inline constexpr uint64_t bit(Field f) { return uint64_t{1} << f; }

inline constexpr uint64_t kAllFieldsMask =
    (kFieldCount == 64) ? ~uint64_t{0} : ((uint64_t{1} << kFieldCount) - 1);

inline constexpr uint64_t kDefaultBarMask =
    bit(kFps) | bit(kFt) | bit(kLow1) | bit(kCpuTemp) | bit(kCpuUsage) |
    bit(kGpuTemp) | bit(kVram) | bit(kRam) | bit(kPwr) | bit(kFan) |
    /* FG costs two stat() calls a second and shows nothing unless an FG tool
     * is writing its status file, so it is on by default. */
    bit(kFg);

inline constexpr uint64_t kDefaultDetailMask =
    bit(kFps) | bit(kFt) | bit(kLow1) | bit(kLow01) | bit(kP95) | bit(kP99) |
    bit(kStutter) | bit(kVsync) | bit(kFpsSrc) | bit(kRes) | bit(kCpuTemp) |
    bit(kCpuUsage) | bit(kGpuTemp) | bit(kVram) | bit(kRam) | bit(kRss) |
    bit(kPwr) | bit(kFan) | bit(kNet) | bit(kTid) | bit(kAppVer) | bit(kFw) |
    bit(kUptime) | bit(kRender) | bit(kFg) | bit(kUps) |
    /* Shown only while the FG tool writes its files. */
    bit(kApuW) | bit(kGpuMhz) | bit(kFgTotal) | bit(kFgReal) | bit(kFgGen) |
    bit(kHdr);

/* Value colours as the FG tool's overlay paints them: white, amber when warm,
 * red when hot (temperatures 70 / 85 C, fan duty 70 / 90 %). 0 = the slot's
 * own colour. */
inline constexpr uint32_t kWarnRgb = 0xFFC460u;
inline constexpr uint32_t kHotRgb = 0xFF5C6Eu;
inline constexpr int kTempWarnC = 70, kTempHotC = 85;
inline constexpr int kFanWarnPct = 70, kFanHotPct = 90;
inline constexpr uint32_t level_rgb(int v, int warn, int hot) {
  return v >= hot ? kHotRgb : v >= warn ? kWarnRgb : 0u;
}

/** Fields whose numbers come from the FG tool's status line. DRAWS too
 * again since 12-07 evening: the daemon's own count (daemon_draw_scan.cpp)
 * is off after two console reboots with it running (ONION_DRAW_SCAN in
 * daemon_stats.cpp). */
inline constexpr uint64_t kFgStatusFieldsMask =
    bit(kFg) | bit(kUps) | bit(kFgTotal) | bit(kFgReal) | bit(kFgGen) |
    bit(kHdr) | bit(kDraws) | bit(kGpuMs) | bit(kPrims);

/**
 * Fields that exist only for GTA VI today: everything from the FG tool's
 * status line plus GPU MHz (its sensor line). The FG tool (FSR4 / frame
 * generation payload) runs only in GTA VI, so in any other title these fields
 * are hidden even if an old status file is still fresh (owner 12-07: "cái nào
 * của GTA VI riêng thì ko hiện khi vào game khác").
 */
inline constexpr uint64_t kGtaViOnlyFieldsMask =
    kFgStatusFieldsMask | bit(kGpuMhz);

/** GTA VI title IDs the FG tool supports. Add other regions here. */
inline constexpr const char *kGtaViTitleIds[] = {"PPSA38500"};

/** True when `tid` (title ID, may be unterminated within 16 bytes) is GTA VI. */
inline bool title_is_gtavi(const char *tid) {
  if (!tid || !tid[0])
    return false;
  for (const char *g : kGtaViTitleIds) {
    size_t i = 0;
    while (g[i] && i < 16 && tid[i] == g[i])
      ++i;
    if (!g[i] && (i >= 16 || tid[i] == '\0'))
      return true;
  }
  return false;
}

/** Fields of the Chỉ FPS layout (fixed). */
inline constexpr uint64_t kFpsLayoutMask = bit(kFps) | bit(kFt);

inline constexpr bool has(uint64_t mask, Field f) { return (mask & bit(f)) != 0; }

/** True when field `f` is shown only while GTA VI runs. */
inline constexpr bool gtavi_only(Field f) { return has(kGtaViOnlyFieldsMask, f); }

inline const FieldInfo *field_by_id(std::string_view id) {
  for (const FieldInfo &info : kFields) {
    if (id == info.id)
      return &info;
  }
  return nullptr;
}

inline const char *layout_name(int layout) {
  if (layout == kLayoutDetail)
    return "detail";
  if (layout == kLayoutFps)
    return "fps";
  return "bar";
}

inline int parse_layout(const char *text, int fallback) {
  if (!text)
    return fallback;
  const std::string_view v(text);
  if (v == "bar" || v == "0")
    return kLayoutBar;
  if (v == "detail" || v == "1")
    return kLayoutDetail;
  if (v == "fps" || v == "2")
    return kLayoutFps;
  return fallback;
}

/**
 * Parse "fps,ft , cpu_temp". Unknown tokens are ignored, an empty string or
 * "none" means no field. Returns fallback when text is null.
 */
inline uint64_t parse_mask(const char *text, uint64_t fallback) {
  if (!text)
    return fallback;
  uint64_t mask = 0;
  std::string_view rest(text);
  while (!rest.empty()) {
    const std::size_t comma = rest.find(',');
    std::string_view tok = rest.substr(0, comma);
    rest = (comma == std::string_view::npos) ? std::string_view{}
                                             : rest.substr(comma + 1);
    while (!tok.empty() && (tok.front() == ' ' || tok.front() == '\t'))
      tok.remove_prefix(1);
    while (!tok.empty() && (tok.back() == ' ' || tok.back() == '\t' ||
                            tok.back() == '\r'))
      tok.remove_suffix(1);
    if (tok.empty() || tok == "none")
      continue;
    if (const FieldInfo *info = field_by_id(tok))
      mask |= bit(info->field);
  }
  return mask;
}

/** Serialize in registry order; an empty mask becomes "none". */
inline std::string serialize_mask(uint64_t mask) {
  std::string out;
  for (const FieldInfo &info : kFields) {
    if (!has(mask, info.field))
      continue;
    if (!out.empty())
      out += ',';
    out += info.id;
  }
  return out.empty() ? std::string("none") : out;
}

/** Mask of the fields the active layout draws. */
inline uint64_t active_mask(int layout, uint64_t bar_mask, uint64_t detail_mask) {
  if (layout == kLayoutDetail)
    return detail_mask & kAllFieldsMask;
  if (layout == kLayoutFps)
    return kFpsLayoutMask;
  return bar_mask & kAllFieldsMask;
}

inline bool mask_uses_source(uint64_t mask, Source source) {
  for (const FieldInfo &info : kFields) {
    if (has(mask, info.field) && info.source == source)
      return true;
  }
  return false;
}

/** The FPS samplers also feed TID, V-SYNC, FPS SOURCE and the frame stats. */
inline bool mask_needs_fps(uint64_t mask) {
  return mask_uses_source(mask, Source::Fps) ||
         mask_uses_source(mask, Source::Frame);
}

inline bool mask_needs_frame_stats(uint64_t mask) {
  /* CPU THREAD turns a thread's share of a core into ms per frame. */
  return mask_uses_source(mask, Source::Frame) || has(mask, kThrCpu);
}

/* CPU TEMP / GPU TEMP / CPU / FAN fall back to the FG tool's sensor line when
 * ShellUI's own reading fails; APU W / GPU MHz come only from it. */
inline bool mask_needs_sensors(uint64_t mask) {
  return has(mask, kApuW) || has(mask, kGpuMhz) || has(mask, kCpuTemp) ||
         has(mask, kGpuTemp) || has(mask, kCpuUsage) || has(mask, kFan);
}

inline bool mask_needs_sys_stats(uint64_t mask) {
  return mask_uses_source(mask, Source::Sys);
}

} // namespace onion::overlay_fields

} // extern "C++"
#endif

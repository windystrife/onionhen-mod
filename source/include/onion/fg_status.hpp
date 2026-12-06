/* Copyright (C) 2026 OnionHEN Mod contributors — GPL-3.0-or-later.
 *
 * Frame-generation status for the FG / UPS / FRAME / REAL / GEN / HDR overlay
 * fields, and the FG tool's sensor line for APU W / GPU MHz (and the CPU / GPU
 * temperature, CPU use and fan fallbacks).
 *
 * The frame-generation tool running in the title (mvfg, or anything else that
 * follows the same contract) writes one line of text about once a second to
 * /data/ps5-fg-status.txt, through a temporary file and a rename so a reader
 * never sees half a line:
 *
 *   v=1 seq=812 fg=1 eng=mvfg gens=2 base=3995 out=11985 hz=11988 ups=taa
 *   rin=2560x1440 rout=2560x1440
 *
 * Space-separated key=value pairs on one line ending in LF. "-" means the
 * writer does not know the value; keys this reader does not know are ignored,
 * so the writer can add keys without breaking older overlays.
 *
 *   v     contract version (1)
 *   seq   increases with every write
 *   fg    0 off, 1 on
 *   eng   lsfg | mvfg | fsr3
 *   gens  generated frames per real frame (2 = x3)
 *   base  game frame rate x100
 *   out   frame rate on screen x100 (may be base x (1 + gens), computed)
 *   real  real frames per second x100, measured (preferred over base)
 *   total frames shown per second x100, measured (preferred over out)
 *   hz    display refresh x100
 *   ups   off | taa | fsr4 | fsr4full | pssr (fsr4 = the small network the
 *         FG tool's menu calls FSR4-SOLIZ, fsr4full = the full one it calls
 *         FSR4; any other value is shown as sent)
 *   rin   render size before upscaling, WxH
 *   rout  size after upscaling, WxH
 *   hdr   0 SDR 8-bit, 1 HDR 10-bit (the picture the tool presents)
 *   ul    resolution change: 0 none, 1 applying, 2 not applied (restart)
 *   draws draw packets per frame (median of 3 walks of a frame's chain)
 *   dapx  % of draw packets whose real draw count is not sure
 *   prims primitives sent per frame (before culling)
 *   papx  % of draws whose primitive count was guessed
 *   gpu   GPU time per frame, ms x100 (median over the last second)
 *   gb    % of frames the GPU held back (GPU-bound)
 *   gfg   time of the FG block inside it, ms x100
 *
 * The same tool writes a sensor line once a second to
 * /data/ps5-framegen-logs/ps5-fg-sensors.txt, from its own process:
 *
 *   t=1765000000 cpu_c=46 gpu_c=44 cpu_pct=13 gpu_mhz=900 fan_pct=10 power_w=121
 *
 * t is the unix time of the write (it plays the part of seq); -1 or "-" means
 * not read. APU W comes from power_w, GPU MHz from gpu_mhz; the temperatures,
 * CPU use and fan duty fill CPU TEMP / GPU TEMP / CPU / FAN when ShellUI's own
 * reading of them fails.
 *
 * The daemon reads the file (only reads it: nothing is injected into the
 * title for these fields) and copies the values into OnionSysStats; ShellUI
 * formats them. The parser, the staleness rule and both formatters live here,
 * header-only and free of PS5 headers, so the host tests drive all of it.
 */
#pragma once

#include <onion/overlay_stats.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace onion::fg_status {

inline constexpr const char *kPath = "/data/ps5-fg-status.txt";
inline constexpr const char *kFileName = "ps5-fg-status.txt";
inline constexpr const char *kSensorsPath =
    "/data/ps5-framegen-logs/ps5-fg-sensors.txt";
/* The writer runs about once a second; three seconds without a new seq, or a
 * file last written more than three seconds ago, means it has stopped. */
inline constexpr uint64_t kStaleNs = 3ull * 1000000000ull;
/* More than one line's worth is never needed; a longer file is cut here. */
inline constexpr size_t kMaxBytes = 512;

enum Engine : uint8_t { kEngUnknown = 0, kEngLsfg, kEngMvfg, kEngFsr3 };
enum Upscaler : uint8_t {
  kUpsUnknown = 0,
  kUpsOff,
  kUpsTaa,
  kUpsFsr4,     /* ups=fsr4: FSR4-SOLIZ, the small network */
  kUpsPssr,
  kUpsFsr4Full  /* ups=fsr4full: FSR4, the full network (FP16) */
};
/* Longest ups= value kept as sent when it is not one of the above. */
inline constexpr size_t kUpsRawMax = 7;
/* OnionSysStats.fg_gens when the writer did not say. */
inline constexpr uint8_t kGensUnknown = 0xFF;

struct Status {
  bool have_v = false;
  uint32_t v = 0;
  bool have_seq = false;
  uint64_t seq = 0;
  int fg = -1;         /* -1 unknown, 0 off, 1 on */
  uint8_t eng = kEngUnknown;
  int gens = -1;       /* -1 unknown */
  uint32_t base_x100 = 0; /* 0 = unknown, for all four rates and sizes */
  uint32_t out_x100 = 0;
  uint32_t hz_x100 = 0;
  uint32_t real_x100 = 0; /* measured; 0 = the writer did not send it */
  uint32_t total_x100 = 0;
  uint8_t ups = kUpsUnknown;
  char ups_raw[kUpsRawMax + 1] = {}; /* an unknown ups=, upper case */
  uint16_t rin_w = 0, rin_h = 0, rout_w = 0, rout_h = 0;
  int hdr = -1;        /* -1 unknown, 0 SDR, 1 HDR */
  int ul = -1;         /* -1 unknown, 0 none, 1 applying, 2 not applied */
  /* DRAWS / PRIMS / GPU TIME. -1 unknown (also for a value past its cap). */
  int64_t draws = -1;  /* <= kMaxDraws */
  int dapx = -1;       /* % */
  int64_t prims = -1;  /* <= kMaxPrims */
  int papx = -1;       /* % */
  int32_t gpu_x100 = -1; /* <= kMaxMsX100 */
  int gb = -1;         /* % */
  int32_t gfg_x100 = -1; /* <= kMaxMsX100 */
};

/* Caps from the stat-unit design (7): past them a value is "not known". */
inline constexpr uint64_t kMaxDraws = 1000000u;
inline constexpr uint64_t kMaxPrims = 4000000000u;
inline constexpr uint64_t kMaxMsX100 = 100000u;
/* OnionSysStats.draw_state for a draw count from the status line (the plugin
 * route's states use the low 7 bits only). */
inline constexpr uint8_t kDrawStateFgTool = 0x80;
/* papx above this hides PRIMS: mostly guessed is not a number. */
inline constexpr int kPrimsMaxApxPct = 50;

/* OnionSysStats.fg_hdr / fg_ul / sens_* when not known. */
inline constexpr uint8_t kByteUnknown = 0xFF;

/* One sensor line. -1 = not read. */
struct Sensors {
  bool have_t = false;
  uint64_t t = 0;
  int cpu_c = -1, gpu_c = -1, cpu_pct = -1, gpu_mhz = -1, fan_pct = -1,
      power_w = -1;
};

namespace detail {

inline bool is_space(char c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

inline bool eq(const char *s, size_t n, const char *lit) {
  const size_t m = std::strlen(lit);
  if (n != m)
    return false;
  for (size_t i = 0; i < n; ++i) {
    char c = s[i];
    if (c >= 'A' && c <= 'Z')
      c = static_cast<char>(c - 'A' + 'a');
    if (c != lit[i])
      return false;
  }
  return true;
}

/* Digits only, no sign, no overflow past UINT64_MAX / 10. */
inline bool parse_u64(const char *s, size_t n, uint64_t *out) {
  if (n == 0 || n > 19)
    return false;
  uint64_t v = 0;
  for (size_t i = 0; i < n; ++i) {
    if (s[i] < '0' || s[i] > '9')
      return false;
    v = v * 10u + static_cast<uint64_t>(s[i] - '0');
  }
  *out = v;
  return true;
}

inline bool parse_size(const char *s, size_t n, uint16_t *w, uint16_t *h) {
  size_t x = 0;
  while (x < n && s[x] != 'x' && s[x] != 'X')
    ++x;
  uint64_t a = 0, b = 0;
  if (x == n || !parse_u64(s, x, &a) || !parse_u64(s + x + 1, n - x - 1, &b))
    return false;
  if (a == 0 || b == 0 || a > 16384 || b > 16384)
    return false;
  *w = static_cast<uint16_t>(a);
  *h = static_cast<uint16_t>(b);
  return true;
}

inline void set_pair(Status *st, const char *k, size_t kn, const char *v,
                     size_t vn) {
  if (vn == 1 && v[0] == '-')
    return; /* the writer does not know: keep the default "unknown" */
  uint64_t u = 0;
  if (eq(k, kn, "v")) {
    if (parse_u64(v, vn, &u) && u <= 0xFFFFFFFFu) {
      st->v = static_cast<uint32_t>(u);
      st->have_v = true;
    }
  } else if (eq(k, kn, "seq")) {
    if (parse_u64(v, vn, &u)) {
      st->seq = u;
      st->have_seq = true;
    }
  } else if (eq(k, kn, "fg")) {
    if (parse_u64(v, vn, &u) && u <= 1)
      st->fg = static_cast<int>(u);
  } else if (eq(k, kn, "eng")) {
    st->eng = eq(v, vn, "lsfg")   ? kEngLsfg
              : eq(v, vn, "mvfg") ? kEngMvfg
              : eq(v, vn, "fsr3") ? kEngFsr3
                                  : kEngUnknown;
  } else if (eq(k, kn, "gens")) {
    if (parse_u64(v, vn, &u) && u <= 15)
      st->gens = static_cast<int>(u);
  } else if (eq(k, kn, "base") || eq(k, kn, "out") || eq(k, kn, "hz") ||
             eq(k, kn, "real") || eq(k, kn, "total")) {
    if (!parse_u64(v, vn, &u) || u > 100000u) /* 1000 fps x100 */
      return;
    uint32_t *dst = eq(k, kn, "base")   ? &st->base_x100
                    : eq(k, kn, "out")  ? &st->out_x100
                    : eq(k, kn, "hz")   ? &st->hz_x100
                    : eq(k, kn, "real") ? &st->real_x100
                                        : &st->total_x100;
    *dst = static_cast<uint32_t>(u);
  } else if (eq(k, kn, "ups")) {
    st->ups = eq(v, vn, "off")        ? kUpsOff
              : eq(v, vn, "taa")      ? kUpsTaa
              : eq(v, vn, "fsr4")     ? kUpsFsr4
              : eq(v, vn, "fsr4full") ? kUpsFsr4Full
              : eq(v, vn, "pssr")     ? kUpsPssr
                                      : kUpsUnknown;
    /* A value this reader does not know is shown as sent (letters, digits,
     * '-' and '_' only, upper case, cut at kUpsRawMax). */
    st->ups_raw[0] = '\0';
    if (st->ups == kUpsUnknown) {
      size_t m = 0;
      for (size_t i = 0; i < vn && m < kUpsRawMax; ++i) {
        char c = v[i];
        if (c >= 'a' && c <= 'z')
          c = static_cast<char>(c - 'a' + 'A');
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ||
            c == '_')
          st->ups_raw[m++] = c;
      }
      st->ups_raw[m] = '\0';
    }
  } else if (eq(k, kn, "rin")) {
    (void)parse_size(v, vn, &st->rin_w, &st->rin_h);
  } else if (eq(k, kn, "rout")) {
    (void)parse_size(v, vn, &st->rout_w, &st->rout_h);
  } else if (eq(k, kn, "hdr")) {
    if (parse_u64(v, vn, &u) && u <= 1)
      st->hdr = static_cast<int>(u);
  } else if (eq(k, kn, "ul")) {
    if (parse_u64(v, vn, &u) && u <= 2)
      st->ul = static_cast<int>(u);
  } else if (eq(k, kn, "draws")) {
    if (parse_u64(v, vn, &u) && u <= kMaxDraws)
      st->draws = static_cast<int64_t>(u);
  } else if (eq(k, kn, "prims")) {
    if (parse_u64(v, vn, &u) && u <= kMaxPrims)
      st->prims = static_cast<int64_t>(u);
  } else if (eq(k, kn, "gpu") || eq(k, kn, "gfg")) {
    if (parse_u64(v, vn, &u) && u <= kMaxMsX100)
      (eq(k, kn, "gpu") ? st->gpu_x100 : st->gfg_x100) =
          static_cast<int32_t>(u);
  } else if (eq(k, kn, "dapx") || eq(k, kn, "papx") || eq(k, kn, "gb")) {
    if (parse_u64(v, vn, &u) && u <= 100)
      *(eq(k, kn, "dapx")   ? &st->dapx
        : eq(k, kn, "papx") ? &st->papx
                            : &st->gb) = static_cast<int>(u);
  }
}

/* A whole number, or a decimal rounded to one ("121.6" -> 122). Anything
 * else (negative, "-", garbage) is "not read". */
inline bool parse_whole(const char *s, size_t n, uint64_t *out) {
  size_t dot = 0;
  while (dot < n && s[dot] != '.')
    ++dot;
  uint64_t whole = 0;
  if (!parse_u64(s, dot, &whole))
    return false;
  if (dot < n) {
    uint64_t frac = 0;
    if (dot + 1 >= n || !parse_u64(s + dot + 1, n - dot - 1, &frac))
      return false;
    if (s[dot + 1] >= '5')
      ++whole;
  }
  *out = whole;
  return true;
}

inline void set_sensor(Sensors *st, const char *k, size_t kn, const char *v,
                       size_t vn) {
  uint64_t u = 0;
  if (eq(k, kn, "t")) {
    if (parse_u64(v, vn, &u)) {
      st->t = u;
      st->have_t = true;
    }
    return;
  }
  int *dst = eq(k, kn, "cpu_c")     ? &st->cpu_c
             : eq(k, kn, "gpu_c")   ? &st->gpu_c
             : eq(k, kn, "cpu_pct") ? &st->cpu_pct
             : eq(k, kn, "gpu_mhz") ? &st->gpu_mhz
             : eq(k, kn, "fan_pct") ? &st->fan_pct
             : eq(k, kn, "power_w") ? &st->power_w
                                    : nullptr;
  if (dst != nullptr && parse_whole(v, vn, &u) && u <= 60000u)
    *dst = static_cast<int>(u);
}

/* Calls fn(key, key_len, value, value_len) for each key=value token of the
 * first line of @text. Tokens without '=' or with an empty key are skipped. */
template <typename F>
inline void for_each_pair(const char *text, size_t len, F &&fn) {
  size_t i = 0;
  while (i < len && text[i] != '\n') {
    while (i < len && text[i] != '\n' && is_space(text[i]))
      ++i;
    const size_t start = i;
    while (i < len && !is_space(text[i]) && text[i] != '\0')
      ++i;
    if (i < len && text[i] == '\0')
      break;
    if (i == start)
      continue;
    size_t eqpos = start;
    while (eqpos < i && text[eqpos] != '=')
      ++eqpos;
    if (eqpos == start || eqpos == i)
      continue; /* not key=value */
    fn(text + start, eqpos - start, text + eqpos + 1, i - eqpos - 1);
  }
}

inline uint16_t clamp16(uint32_t v) {
  return v > 0xFFFFu ? static_cast<uint16_t>(0xFFFFu)
                     : static_cast<uint16_t>(v);
}

/* "1440p" for a height, the full size when the width is not 16:9-ish. */
inline int fmt_size(char *buf, size_t n, uint16_t w, uint16_t h) {
  const uint32_t wide = static_cast<uint32_t>(h) * 16u / 9u;
  if (w + 2u >= wide && w <= wide + 2u)
    return std::snprintf(buf, n, "%up", static_cast<unsigned>(h));
  return std::snprintf(buf, n, "%ux%u", static_cast<unsigned>(w),
                       static_cast<unsigned>(h));
}

/* Rounded frame rate from a x100 value. */
inline unsigned fps_round(uint32_t x100) { return (x100 + 50u) / 100u; }

/* A frame rate in tenths from a x100 value (3995 -> 400 = "40.0"). */
inline unsigned fps_tenths(uint32_t x100) { return (x100 + 5u) / 10u; }

/* "40.0" from tenths; returns snprintf's count. */
inline int fmt_tenths(char *buf, size_t n, unsigned tenths) {
  return std::snprintf(buf, n, "%u.%u", tenths / 10u, tenths % 10u);
}

inline const char *engine_name(uint8_t e) {
  switch (e) {
  case kEngLsfg:
    return "LSFG";
  case kEngMvfg:
    return "MVFG";
  case kEngFsr3:
    return "FSR3";
  default:
    return nullptr;
  }
}

inline const char *upscaler_name(uint8_t u) {
  switch (u) {
  case kUpsOff:
    return "OFF";
  case kUpsTaa:
    return "TAA";
  /* The FG tool menu's names (12-05): FSR4-SOLIZ is the small network,
   * FSR4 the full one. */
  case kUpsFsr4:
    return "FSR4-SOLIZ";
  case kUpsFsr4Full:
    return "FSR4";
  case kUpsPssr:
    return "PSSR";
  default:
    return nullptr;
  }
}

} // namespace detail

/**
 * Parses the first line of @text (not NUL-terminated, @len bytes).
 * Returns true when it is a status line this reader can use: fg is 0 or 1
 * and the version, if given, is not 0. Unknown keys and malformed values are
 * skipped, never fatal.
 */
inline bool parse(const char *text, size_t len, Status *out) {
  if (text == nullptr || out == nullptr)
    return false;
  Status st{};
  detail::for_each_pair(text, len,
                        [&](const char *k, size_t kn, const char *v, size_t vn) {
                          detail::set_pair(&st, k, kn, v, vn);
                        });
  if (st.fg < 0 || (st.have_v && st.v == 0))
    return false;
  *out = st;
  return true;
}

/**
 * Parses a sensor line. Returns true when it carries at least one reading.
 */
inline bool parse_sensors(const char *text, size_t len, Sensors *out) {
  if (text == nullptr || out == nullptr)
    return false;
  Sensors st{};
  detail::for_each_pair(text, len,
                        [&](const char *k, size_t kn, const char *v, size_t vn) {
                          detail::set_sensor(&st, k, kn, v, vn);
                        });
  if (st.power_w <= 0 && st.gpu_mhz <= 0 && st.cpu_c <= 0 && st.gpu_c <= 0 &&
      st.cpu_pct < 0 && st.fan_pct < 0)
    return false;
  *out = st;
  return true;
}

/**
 * Staleness rule from the contract: the line is shown only while the file
 * exists, was written less than kStaleNs ago, and its seq changed within the
 * last kStaleNs. Feed it one read per poll.
 */
class Freshness {
public:
  void reset() { *this = Freshness{}; }

  /**
   * @now_ns   monotonic clock
   * @age_ns   realtime now minus the file's mtime (0 if the mtime is ahead)
   * @st       the parsed line (only seq is used)
   * Returns true when the line may be shown.
   */
  bool on_read(uint64_t now_ns, uint64_t age_ns, const Status &st) {
    return on_read(now_ns, age_ns, st.have_seq, st.seq);
  }
  /* The sensor line: its write time t moves once a second like a seq. */
  bool on_read(uint64_t now_ns, uint64_t age_ns, const Sensors &st) {
    return on_read(now_ns, age_ns, st.have_t, st.t);
  }

  bool on_read(uint64_t now_ns, uint64_t age_ns, bool have_seq, uint64_t seq) {
    if (!seen_ || have_seq != have_seq_ || seq != seq_) {
      seen_ = true;
      have_seq_ = have_seq;
      seq_ = seq;
      changed_ns_ = now_ns;
    }
    if (age_ns > kStaleNs)
      return false;
    /* No seq at all: the mtime alone decides. */
    if (!have_seq)
      return true;
    return now_ns - changed_ns_ <= kStaleNs;
  }

private:
  bool seen_ = false;
  bool have_seq_ = false;
  uint64_t seq_ = 0;
  uint64_t changed_ns_ = 0;
};

/** Copies a parsed, fresh line into the sys-stats record. */
inline void fill(const Status &st, OnionSysStats *rec) {
  rec->fg_on = st.fg == 1 ? 1 : 0;
  rec->fg_eng = st.eng;
  rec->fg_gens = st.gens < 0 ? kGensUnknown : static_cast<uint8_t>(st.gens);
  rec->fg_ups = st.ups;
  std::memcpy(rec->fg_ups_raw, st.ups_raw, sizeof(rec->fg_ups_raw));
  rec->fg_ups_raw[sizeof(rec->fg_ups_raw) - 1] = '\0';
  rec->fg_base_x100 = detail::clamp16(st.base_x100);
  rec->fg_out_x100 = detail::clamp16(st.out_x100);
  rec->fg_hz_x100 = detail::clamp16(st.hz_x100);
  rec->fg_rin_w = st.rin_w;
  rec->fg_rin_h = st.rin_h;
  rec->fg_rout_w = st.rout_w;
  rec->fg_rout_h = st.rout_h;
  rec->fg_real_x100 = detail::clamp16(st.real_x100);
  rec->fg_total_x100 = detail::clamp16(st.total_x100);
  rec->fg_hdr = st.hdr < 0 ? kByteUnknown : static_cast<uint8_t>(st.hdr);
  rec->fg_ul = st.ul < 0 ? kByteUnknown : static_cast<uint8_t>(st.ul);

  /* DRAWS reuses the plugin route's fields (stat-unit design 6.2). */
  if (st.draws >= 0) {
    rec->draw_calls = static_cast<uint32_t>(st.draws);
    rec->draw_submits = 0;
    rec->draw_multi_pct = st.dapx >= 0 ? static_cast<uint8_t>(st.dapx) : 0;
    rec->draw_state = kDrawStateFgTool;
  } else {
    rec->draw_calls = 0;
    rec->draw_submits = 0;
    rec->draw_multi_pct = 0;
    rec->draw_state = 0;
  }
  rec->prim_count = st.prims > 0 && st.papx <= kPrimsMaxApxPct
                        ? static_cast<uint32_t>(st.prims)
                        : 0u;
  rec->prim_apx_pct =
      st.papx < 0 ? kByteUnknown : static_cast<uint8_t>(st.papx);
  rec->gpu_ms_x100 =
      st.gpu_x100 > 0 ? detail::clamp16(static_cast<uint32_t>(st.gpu_x100)) : 0;
  rec->gpu_fg_ms_x100 =
      st.gfg_x100 > 0 ? detail::clamp16(static_cast<uint32_t>(st.gfg_x100)) : 0;
  rec->gpu_bound_pct = st.gb < 0 ? kByteUnknown : static_cast<uint8_t>(st.gb);
}

/**
 * The valid bits a fresh line earns for DRAWS / PRIMS / GPU TIME, from what
 * fill() wrote: each field shows only what the writer actually sent.
 */
inline uint32_t rstat_bits(const OnionSysStats &r) {
  uint32_t b = 0;
  if (r.draw_state == kDrawStateFgTool)
    b |= ONION_SYS_DRAWS;
  if (r.prim_count != 0)
    b |= ONION_SYS_PRIMS;
  if (r.gpu_ms_x100 != 0)
    b |= ONION_SYS_GPU_MS;
  return b;
}

namespace detail {
/* A sensor reading as a byte: temperatures 1..150 C, shares 0..100 %. */
inline uint8_t sens_byte(int v, int lo, int hi) {
  return v >= lo && v <= hi ? static_cast<uint8_t>(v) : kByteUnknown;
}
} // namespace detail

/** Copies a parsed, fresh sensor line into the record (0 = not read). */
inline void fill_sensors(const Sensors &st, OnionSysStats *rec) {
  rec->apu_w = st.power_w > 0 ? detail::clamp16(static_cast<uint32_t>(st.power_w))
                              : static_cast<uint16_t>(0);
  rec->gpu_mhz = st.gpu_mhz > 0
                     ? detail::clamp16(static_cast<uint32_t>(st.gpu_mhz))
                     : static_cast<uint16_t>(0);
  rec->sens_cpu_c = detail::sens_byte(st.cpu_c, 1, 150);
  rec->sens_gpu_c = detail::sens_byte(st.gpu_c, 1, 150);
  rec->sens_cpu_pct = detail::sens_byte(st.cpu_pct, 0, 100);
  rec->sens_fan_pct = detail::sens_byte(st.fan_pct, 0, 100);
}

/**
 * APU power from sceKernelGetSocPowerConsumption, read as the FG tool's
 * payload reads it (ps5-fg native/one/sensors.inc, after PrefBar): 8 lanes in
 * mW, the first u32 of each group of three, summed. @raw holds the call's
 * buffer as u32 (at least 22 of them). Returns watts (truncated, as the tool
 * shows them), 0 when the sum is not plausible.
 */
inline uint32_t soc_power_w(const uint32_t *raw, size_t n) {
  if (raw == nullptr || n < 22)
    return 0;
  uint64_t mw = 0;
  for (size_t lane = 0; lane < 8; ++lane)
    mw += raw[lane * 3];
  return mw > 0 && mw < 1000000u ? static_cast<uint32_t>(mw / 1000u) : 0u;
}

/** GPU clock from sceKernelGetSocClock: domain 20, MHz; 0 when implausible. */
inline uint32_t soc_gpu_mhz(const uint32_t *dom, size_t n) {
  if (dom == nullptr || n <= 20)
    return 0;
  return dom[20] >= 100u && dom[20] <= 5000u ? dom[20] : 0u;
}

/**
 * Real and shown frame rates (x100): the measured real= / total= when the
 * writer sends them, else base= / out= (out may be computed, not measured).
 * 0 = unknown.
 */
inline uint32_t real_rate_x100(const OnionSysStats &s) {
  return s.fg_real_x100 ? s.fg_real_x100 : s.fg_base_x100;
}
inline uint32_t total_rate_x100(const OnionSysStats &s) {
  return s.fg_total_x100 ? s.fg_total_x100 : s.fg_out_x100;
}

/**
 * FRAME (total = true) / REAL field text with one decimal, like FPS: "69.0",
 * false while unknown.
 */
inline bool format_frames(const OnionSysStats &s, bool total, char *buf,
                          size_t n) {
  if (buf == nullptr || n == 0)
    return false;
  const uint32_t v = total ? total_rate_x100(s) : real_rate_x100(s);
  if (v == 0)
    return false;
  detail::fmt_tenths(buf, n, detail::fps_tenths(v));
  return true;
}

/**
 * GEN field text: generated frames per second with one decimal, the frames
 * shown minus the real ones as the two fields round them ("30.0" for 39.0
 * REAL / 69.0 FRAME), "0.0" while frame generation is off. False while either
 * rate is unknown.
 */
inline bool format_gen(const OnionSysStats &s, char *buf, size_t n) {
  if (buf == nullptr || n == 0)
    return false;
  if (!s.fg_on) {
    detail::fmt_tenths(buf, n, 0);
    return true;
  }
  const uint32_t real = real_rate_x100(s), total = total_rate_x100(s);
  if (real == 0 || total == 0)
    return false;
  const unsigned r = detail::fps_tenths(real), t = detail::fps_tenths(total);
  detail::fmt_tenths(buf, n, t > r ? t - r : 0u);
  return true;
}

/** HDR field text: "HDR 10-BIT" / "SDR 8-BIT", false while unknown. */
inline bool format_hdr(const OnionSysStats &s, char *buf, size_t n) {
  if (buf == nullptr || n == 0 || s.fg_hdr > 1)
    return false;
  std::snprintf(buf, n, "%s", s.fg_hdr ? "HDR 10-BIT" : "SDR 8-BIT");
  return true;
}

/** APU W field text: "121W", false while not read. */
inline bool format_apu_w(const OnionSysStats &s, char *buf, size_t n) {
  if (buf == nullptr || n == 0 || s.apu_w == 0)
    return false;
  std::snprintf(buf, n, "%uW", static_cast<unsigned>(s.apu_w));
  return true;
}

/** GPU MHz field text: "900MHz", false while not read. */
inline bool format_gpu_mhz(const OnionSysStats &s, char *buf, size_t n) {
  if (buf == nullptr || n == 0 || s.gpu_mhz == 0)
    return false;
  std::snprintf(buf, n, "%uMHz", static_cast<unsigned>(s.gpu_mhz));
  return true;
}

/**
 * RENDER from the status line: the upscaler input size (rin) the FG tool reads
 * from the game every frame. Call only with a fresh line already copied by
 * fill(). Returns false, leaving render_w/h alone, while rin is unknown.
 */
inline bool render_from_status(OnionSysStats *rec) {
  if (rec == nullptr || rec->fg_rin_w == 0 || rec->fg_rin_h == 0)
    return false;
  rec->render_w = rec->fg_rin_w;
  rec->render_h = rec->fg_rin_h;
  return true;
}

/**
 * FG field text: "40.0 → 119.9 (x3 MVFG)" while frame generation is on,
 * "OFF" while the writer says it is off, "STARTING" while it is on but no
 * frame rate is known yet (the FG tool's own "FRAME GEN STARTING"). Parts the
 * writer did not know are left out. Always writes something for a fresh
 * record.
 */
inline void format_fg(const OnionSysStats &s, char *buf, size_t n) {
  if (buf == nullptr || n == 0)
    return;
  buf[0] = '\0';
  if (!s.fg_on) {
    std::snprintf(buf, n, "OFF");
    return;
  }
  size_t len = 0;
  auto put = [&](int k) {
    if (k > 0)
      len = len + static_cast<size_t>(k) >= n ? n - 1
                                               : len + static_cast<size_t>(k);
  };
  /* Measured real= / total= first, base= / out= otherwise. */
  const uint32_t base_x100 = real_rate_x100(s);
  const uint32_t out_x100 = total_rate_x100(s);
  /* One decimal, like FPS. */
  const unsigned base = base_x100 ? detail::fps_tenths(base_x100) : 0;
  const unsigned out = out_x100 ? detail::fps_tenths(out_x100) : 0;
  if (base && out)
    put(std::snprintf(buf, n, "%u.%u \xE2\x86\x92 %u.%u", base / 10u,
                      base % 10u, out / 10u, out % 10u));
  else if (out)
    put(detail::fmt_tenths(buf, n, out));
  else if (base)
    put(std::snprintf(buf, n, "%u.%u \xE2\x86\x92 ?", base / 10u, base % 10u));
  else
    put(std::snprintf(buf, n, "STARTING"));

  unsigned mult = 0;
  if (s.fg_gens != kGensUnknown)
    mult = static_cast<unsigned>(s.fg_gens) + 1u;
  else if (base_x100 && out_x100)
    mult = (out_x100 + base_x100 / 2u) / base_x100;
  const char *eng = detail::engine_name(s.fg_eng);

  if (mult == 0 && eng == nullptr)
    return;
  put(std::snprintf(buf + len, n - len, " ("));
  if (mult)
    put(std::snprintf(buf + len, n - len, "x%u", mult));
  if (eng)
    put(std::snprintf(buf + len, n - len, "%s%s", mult ? " " : "", eng));
  put(std::snprintf(buf + len, n - len, ")"));
}

/**
 * UPS field text: "FSR4 1080p → 1440p", "TAA 1440p" when nothing is scaled,
 * "OFF"; " (APPLYING)" / " (NOT APPLIED)" after it while the FG tool is
 * switching the render size (its "APPLYING CHANGES" / "CHANGE NOT APPLIED").
 * Returns false when the line says nothing about upscaling.
 */
inline bool format_ups(const OnionSysStats &s, char *buf, size_t n) {
  if (buf == nullptr || n == 0)
    return false;
  buf[0] = '\0';
  const char *name = detail::upscaler_name(s.fg_ups);
  char raw[sizeof(s.fg_ups_raw)];
  std::memcpy(raw, s.fg_ups_raw, sizeof(raw));
  raw[sizeof(raw) - 1] = '\0';
  if (name == nullptr && raw[0] != '\0')
    name = raw;
  const bool have_in = s.fg_rin_w && s.fg_rin_h;
  const bool have_out = s.fg_rout_w && s.fg_rout_h;
  if (name == nullptr && !have_in && !have_out)
    return false;
  size_t len = 0;
  auto put = [&](int k) {
    if (k > 0)
      len = len + static_cast<size_t>(k) >= n ? n - 1
                                               : len + static_cast<size_t>(k);
  };
  const char *ul = s.fg_ul == 1   ? " (APPLYING)"
                   : s.fg_ul == 2 ? " (NOT APPLIED)"
                                  : "";
  if (s.fg_ups == kUpsOff && !have_in) {
    std::snprintf(buf, n, "OFF%s", ul);
    return true;
  }
  if (name)
    put(std::snprintf(buf, n, "%s", name));
  char a[16], b[16];
  if (have_in)
    detail::fmt_size(a, sizeof(a), s.fg_rin_w, s.fg_rin_h);
  if (have_out)
    detail::fmt_size(b, sizeof(b), s.fg_rout_w, s.fg_rout_h);
  const char *sep = len ? " " : "";
  if (have_in && have_out &&
      (s.fg_rin_w != s.fg_rout_w || s.fg_rin_h != s.fg_rout_h))
    put(std::snprintf(buf + len, n - len, "%s%s \xE2\x86\x92 %s", sep, a, b));
  else if (have_out)
    put(std::snprintf(buf + len, n - len, "%s%s", sep, b));
  else if (have_in)
    put(std::snprintf(buf + len, n - len, "%s%s", sep, a));
  if (len > 0 && ul[0])
    put(std::snprintf(buf + len, n - len, "%s", ul));
  return len > 0;
}

/**
 * GPU TIME field text, as the stat-unit design shows it (3.4): "21.4ms" when
 * the GPU held most frames back (the span is the GPU's time), "<21.4ms" when
 * it did not (the span is only a ceiling), "21.4ms?" when the writer could not
 * tell; " +3.6 FG" for the frame-generation block inside it. False while
 * unknown.
 */
inline bool format_gpu_ms(const OnionSysStats &s, char *buf, size_t n) {
  if (buf == nullptr || n == 0 || s.gpu_ms_x100 == 0)
    return false;
  const unsigned t = detail::fps_tenths(s.gpu_ms_x100);
  const bool unknown = s.gpu_bound_pct == kByteUnknown;
  const char *pre = !unknown && s.gpu_bound_pct < 50 ? "<" : "";
  int k = std::snprintf(buf, n, "%s%u.%ums%s", pre, t / 10u, t % 10u,
                        unknown ? "?" : "");
  if (s.gpu_fg_ms_x100 != 0 && k > 0 && static_cast<size_t>(k) < n) {
    const unsigned g = detail::fps_tenths(s.gpu_fg_ms_x100);
    std::snprintf(buf + k, n - static_cast<size_t>(k), " +%u.%u FG", g / 10u,
                  g % 10u);
  }
  return true;
}

/**
 * PRIMS field text: "845", "845K", "2.35M"; a tilde when 5 % or more of the
 * draws had their primitives guessed. False while unknown.
 */
inline bool format_prims(const OnionSysStats &s, char *buf, size_t n) {
  if (buf == nullptr || n == 0 || s.prim_count == 0)
    return false;
  const char *apx =
      s.prim_apx_pct != kByteUnknown && s.prim_apx_pct >= 5 ? "~" : "";
  const uint64_t v = s.prim_count;
  if (v < 1000u)
    std::snprintf(buf, n, "%s%u", apx, static_cast<unsigned>(v));
  else if (v < 999500u)
    std::snprintf(buf, n, "%s%uK", apx, static_cast<unsigned>((v + 500u) / 1000u));
  else {
    const uint64_t h = (v + 5000u) / 10000u; /* hundredths of a million */
    std::snprintf(buf, n, "%s%u.%02uM", apx, static_cast<unsigned>(h / 100u),
                  static_cast<unsigned>(h % 100u));
  }
  return true;
}

} // namespace onion::fg_status

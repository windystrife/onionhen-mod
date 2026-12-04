/* Copyright (C) 2026 OnionHEN Mod contributors — GPL-3.0-or-later.
 *
 * Frame-generation status for the FG / UPS overlay fields.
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
 *   out   frame rate on screen x100
 *   hz    display refresh x100
 *   ups   off | taa | fsr4 | pssr
 *   rin   render size before upscaling, WxH
 *   rout  size after upscaling, WxH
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
  kUpsFsr4,
  kUpsPssr
};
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
  uint8_t ups = kUpsUnknown;
  uint16_t rin_w = 0, rin_h = 0, rout_w = 0, rout_h = 0;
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
  } else if (eq(k, kn, "base") || eq(k, kn, "out") || eq(k, kn, "hz")) {
    if (!parse_u64(v, vn, &u) || u > 100000u) /* 1000 fps x100 */
      return;
    uint32_t *dst = eq(k, kn, "base")  ? &st->base_x100
                    : eq(k, kn, "out") ? &st->out_x100
                                       : &st->hz_x100;
    *dst = static_cast<uint32_t>(u);
  } else if (eq(k, kn, "ups")) {
    st->ups = eq(v, vn, "off")    ? kUpsOff
              : eq(v, vn, "taa")  ? kUpsTaa
              : eq(v, vn, "fsr4") ? kUpsFsr4
              : eq(v, vn, "pssr") ? kUpsPssr
                                  : kUpsUnknown;
  } else if (eq(k, kn, "rin")) {
    (void)parse_size(v, vn, &st->rin_w, &st->rin_h);
  } else if (eq(k, kn, "rout")) {
    (void)parse_size(v, vn, &st->rout_w, &st->rout_h);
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
  case kUpsFsr4:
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
  size_t i = 0;
  while (i < len && text[i] != '\n') {
    while (i < len && text[i] != '\n' && detail::is_space(text[i]))
      ++i;
    const size_t start = i;
    while (i < len && !detail::is_space(text[i]) && text[i] != '\0')
      ++i;
    if (i < len && text[i] == '\0')
      break;
    const size_t tok = i - start;
    if (tok == 0)
      continue;
    size_t eqpos = start;
    while (eqpos < i && text[eqpos] != '=')
      ++eqpos;
    if (eqpos == start || eqpos == i)
      continue; /* not key=value */
    detail::set_pair(&st, text + start, eqpos - start, text + eqpos + 1,
                     i - eqpos - 1);
  }
  if (st.fg < 0 || (st.have_v && st.v == 0))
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
    if (!seen_ || st.have_seq != have_seq_ || st.seq != seq_) {
      seen_ = true;
      have_seq_ = st.have_seq;
      seq_ = st.seq;
      changed_ns_ = now_ns;
    }
    if (age_ns > kStaleNs)
      return false;
    /* No seq at all: the mtime alone decides. */
    if (!st.have_seq)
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
  rec->fg_base_x100 = detail::clamp16(st.base_x100);
  rec->fg_out_x100 = detail::clamp16(st.out_x100);
  rec->fg_hz_x100 = detail::clamp16(st.hz_x100);
  rec->fg_rin_w = st.rin_w;
  rec->fg_rin_h = st.rin_h;
  rec->fg_rout_w = st.rout_w;
  rec->fg_rout_h = st.rout_h;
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
 * FG field text: "40 → 120 (x3 MVFG)" while frame generation is on,
 * "OFF" while the writer says it is off. Parts the writer did not know are
 * left out. Always writes something for a fresh record.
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
  const unsigned base = s.fg_base_x100 ? detail::fps_round(s.fg_base_x100) : 0;
  const unsigned out = s.fg_out_x100 ? detail::fps_round(s.fg_out_x100) : 0;
  if (base && out)
    put(std::snprintf(buf, n, "%u \xE2\x86\x92 %u", base, out));
  else if (out)
    put(std::snprintf(buf, n, "%u", out));
  else if (base)
    put(std::snprintf(buf, n, "%u \xE2\x86\x92 ?", base));

  unsigned mult = 0;
  if (s.fg_gens != kGensUnknown)
    mult = static_cast<unsigned>(s.fg_gens) + 1u;
  else if (s.fg_base_x100 && s.fg_out_x100)
    mult = (static_cast<unsigned>(s.fg_out_x100) + s.fg_base_x100 / 2u) /
           s.fg_base_x100;
  const char *eng = detail::engine_name(s.fg_eng);

  if (mult == 0 && eng == nullptr) {
    if (len == 0)
      std::snprintf(buf, n, "ON");
    return;
  }
  put(std::snprintf(buf + len, n - len, "%s(", len ? " " : ""));
  if (mult)
    put(std::snprintf(buf + len, n - len, "x%u", mult));
  if (eng)
    put(std::snprintf(buf + len, n - len, "%s%s", mult ? " " : "", eng));
  put(std::snprintf(buf + len, n - len, ")"));
}

/**
 * UPS field text: "FSR4 1080p → 1440p", "TAA 1440p" when nothing is scaled,
 * "OFF". Returns false when the line says nothing about upscaling.
 */
inline bool format_ups(const OnionSysStats &s, char *buf, size_t n) {
  if (buf == nullptr || n == 0)
    return false;
  buf[0] = '\0';
  const char *name = detail::upscaler_name(s.fg_ups);
  const bool have_in = s.fg_rin_w && s.fg_rin_h;
  const bool have_out = s.fg_rout_w && s.fg_rout_h;
  if (name == nullptr && !have_in && !have_out)
    return false;
  if (s.fg_ups == kUpsOff && !have_in) {
    std::snprintf(buf, n, "OFF");
    return true;
  }
  size_t len = 0;
  auto put = [&](int k) {
    if (k > 0)
      len = len + static_cast<size_t>(k) >= n ? n - 1
                                               : len + static_cast<size_t>(k);
  };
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
  return len > 0;
}

} // namespace onion::fg_status

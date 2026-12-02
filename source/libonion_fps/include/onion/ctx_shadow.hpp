/* Copyright (C) 2026 OnionHEN Mod contributors — GPL-3.0-or-later.
 *
 * GPU context-register shadow decoder and render-extent picker for the RENDER
 * overlay field.
 *
 * libSceAgcDriver (FW 10.40) keeps a copy of the GFX10 context registers in
 * user memory at the fixed VA 0xFE0008000 (its 2 MiB block at 0xFE0000000,
 * +0x8000): context register R at +R*4. Two hardware dumps taken in gameplay
 * (GTA VI PPSA38500, 2026-12-02) hold exactly one full-screen viewport block
 * in the whole 4 MiB window, there, with the screen scissor, viewport
 * scissor 0 and depth-target size all agreeing: 1280x720 in one dump,
 * 2560x1440 in the other.
 *
 * The shadow holds the state of whichever pass was bound last, so a single
 * read sees one pass of the frame (half- and quarter-resolution passes
 * included). Window collects many reads; pick() reports the 3D scene pass:
 * the largest extent with a matching depth target, the output's aspect and no
 * larger than the output mode. An extent equal to the output counts only when
 * nothing smaller was seen (native rendering).
 */
#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace onion::ctx_shadow {

constexpr uint64_t kShadowVa = 0xFE0008000ULL;

/* GFX10 context register indices (dwords from the context-register base). */
constexpr uint32_t kRegDbDepthSizeXy = 0x007;   /* X_MAX[13:0] Y_MAX[29:16], size-1 */
constexpr uint32_t kRegScreenScissorTl = 0x00C;
constexpr uint32_t kRegScreenScissorBr = 0x00D;
constexpr uint32_t kRegVportScissor0Tl = 0x094; /* bit 31: WINDOW_OFFSET_DISABLE */
constexpr uint32_t kRegVportScissor0Br = 0x095;
constexpr uint32_t kRegVportXscale = 0x10F;     /* XSCALE XOFFSET YSCALE YOFFSET ZSCALE ZOFFSET */
constexpr uint32_t kShadowDwords = kRegVportXscale + 6;

struct Sample {
  bool valid = false; /* full-screen viewport at the origin, a scissor agrees */
  bool depth = false; /* the depth target has the same extent (3D pass) */
  uint16_t w = 0;
  uint16_t h = 0;
};

inline float as_float(uint32_t v) {
  float f;
  std::memcpy(&f, &v, sizeof(f));
  return f;
}

/* Decodes one shadow snapshot (at least kShadowDwords dwords from the
 * context-register base). Two independent registers must agree on the extent,
 * which also rejects a snapshot torn by a concurrent driver update. */
inline Sample decode(const uint32_t *ctx, size_t n_dwords) {
  Sample s;
  if (ctx == nullptr || n_dwords < kShadowDwords)
    return s;
  const float xs = as_float(ctx[kRegVportXscale]);
  const float xo = as_float(ctx[kRegVportXscale + 1]);
  const float ys = as_float(ctx[kRegVportXscale + 2]);
  const float yo = as_float(ctx[kRegVportXscale + 3]);
  /* NaN and infinities fail these comparisons. */
  if (!(xs >= 64.f && xs <= 4096.f) || !(yo >= 64.f && yo <= 4096.f))
    return s;
  if (std::fabs(xo - xs) > 0.5f || std::fabs(std::fabs(ys) - yo) > 0.5f)
    return s;
  const uint32_t w = static_cast<uint32_t>(2.f * xs + 0.5f);
  const uint32_t h = static_cast<uint32_t>(2.f * yo + 0.5f);

  const uint32_t sbr = ctx[kRegScreenScissorBr];
  const bool screen_ok = ctx[kRegScreenScissorTl] == 0 &&
                         (sbr & 0xFFFFu) == w && (sbr >> 16) == h;
  const uint32_t vbr = ctx[kRegVportScissor0Br];
  const bool vport_ok = (ctx[kRegVportScissor0Tl] & 0x7FFF7FFFu) == 0 &&
                        (vbr & 0x7FFFu) == w && ((vbr >> 16) & 0x7FFFu) == h;
  if (!screen_ok && !vport_ok)
    return s;

  s.valid = true;
  s.w = static_cast<uint16_t>(w);
  s.h = static_cast<uint16_t>(h);
  const uint32_t dz = ctx[kRegDbDepthSizeXy];
  s.depth = (dz & 0x3FFFu) + 1u == w && ((dz >> 16) & 0x3FFFu) + 1u == h;
  return s;
}

struct Candidate {
  uint16_t w = 0;
  uint16_t h = 0;
  uint32_t hits = 0;
  bool depth = false;
  uint64_t last_ns = 0;
};

/* w:h within 2 % of aw:ah. */
inline bool same_aspect(uint32_t w, uint32_t h, uint32_t aw, uint32_t ah) {
  const int64_t a = static_cast<int64_t>(w) * ah;
  const int64_t b = static_cast<int64_t>(h) * aw;
  const int64_t d = a > b ? a - b : b - a;
  return d * 50 <= b;
}

/* Extents seen over the last span_ns, newest kMax kept. */
class Window {
public:
  static constexpr size_t kMax = 16;
  static constexpr uint32_t kMinHits = 2;

  explicit Window(uint64_t span_ns) : span_ns_(span_ns) {}

  void clear() { n_ = 0; }
  size_t size() const { return n_; }
  const Candidate &at(size_t i) const { return c_[i]; }

  void add(const Sample &s, uint64_t now_ns) {
    if (!s.valid)
      return;
    expire(now_ns);
    for (size_t i = 0; i < n_; ++i) {
      if (c_[i].w == s.w && c_[i].h == s.h) {
        ++c_[i].hits;
        c_[i].depth = c_[i].depth || s.depth;
        c_[i].last_ns = now_ns;
        return;
      }
    }
    size_t slot = n_;
    if (n_ == kMax) { /* replace the stalest */
      slot = 0;
      for (size_t i = 1; i < n_; ++i)
        if (c_[i].last_ns < c_[slot].last_ns)
          slot = i;
    } else {
      ++n_;
    }
    c_[slot] = Candidate{s.w, s.h, 1u, s.depth, now_ns};
  }

  /* out_w/out_h: the video-out mode (0 if unknown: no cap, 16:9 aspect). */
  bool pick(uint16_t out_w, uint16_t out_h, uint64_t now_ns, uint16_t *w,
            uint16_t *h) const {
    const bool have_out = out_w != 0 && out_h != 0;
    const uint32_t aw = have_out ? out_w : 16u;
    const uint32_t ah = have_out ? out_h : 9u;
    const Candidate *best_depth = nullptr, *best_any = nullptr;
    bool native = false;
    for (size_t i = 0; i < n_; ++i) {
      const Candidate &c = c_[i];
      if (c.last_ns + span_ns_ < now_ns || c.hits < kMinHits)
        continue;
      if (!same_aspect(c.w, c.h, aw, ah))
        continue;
      if (have_out) {
        if (c.w > out_w || c.h > out_h)
          continue;
        if (c.w == out_w && c.h == out_h) {
          native = true;
          continue;
        }
      }
      auto larger = [](const Candidate *a, const Candidate &b) {
        return a == nullptr ||
               static_cast<uint32_t>(b.w) * b.h >
                   static_cast<uint32_t>(a->w) * a->h;
      };
      if (c.depth && larger(best_depth, c))
        best_depth = &c;
      if (larger(best_any, c))
        best_any = &c;
    }
    const Candidate *best = best_depth != nullptr ? best_depth : best_any;
    if (best != nullptr) {
      *w = best->w;
      *h = best->h;
      return true;
    }
    if (native) {
      *w = out_w;
      *h = out_h;
      return true;
    }
    return false;
  }

private:
  void expire(uint64_t now_ns) {
    size_t k = 0;
    for (size_t i = 0; i < n_; ++i)
      if (c_[i].last_ns + span_ns_ >= now_ns)
        c_[k++] = c_[i];
    n_ = k;
  }

  uint64_t span_ns_;
  Candidate c_[kMax]{};
  size_t n_ = 0;
};

} // namespace onion::ctx_shadow

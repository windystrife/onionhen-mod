/* Copyright (C) 2026 OnionHEN Mod contributors — GPL-3.0-or-later.
 *
 * The overlay panel as JSON, for remote screenshots. ShellUI draws the panel
 * above the game, so a shot of the game's display buffer never has it; a PC
 * tool asks for the live layout (switch file /data/onion-overlay-shot) and
 * redraws it onto the shot. overlay_mod.cpp fills a PanelShot; this header only
 * formats it, so the host tests run the same code.
 *
 * {"v":1,"shown":true,"reason":"","time":"2026-12-07 15:20:01",
 *  "title":"PPSA38500","layout":"bar","screen_w":1920,"screen_h":1080,
 *  "pt":22,"big_pt":35,"font_style":1,"font_weight":900,
 *  "bg":{"x":0,"y":0,"w":1920,"h":30,"rgba":[0,0,0,0.706]} | null,
 *  "items":[{"slot":3,"text":"FPS","x":12,"y":8,"w":40,"h":30,"mt":4,
 *            "rgb":"FFFFFF","big":false}]}
 *
 * Numbers are ShellUI units (the screen_w x screen_h space). Text is the
 * Label's text as set (UTF-8). "reason" says why shown is false.
 */
#pragma once

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace onion::shellui::panel_json {

/** Switch and output, as the daemon / FTP see them; ShellUI sees /data as
 *  /user/data. */
inline constexpr const char *kSwitchSystem = "/data/onion-overlay-shot";
inline constexpr const char *kSwitchShellui = "/user/data/onion-overlay-shot";
inline constexpr const char *kJsonShellui =
    "/user/data/onion-overlay-panel.json";
inline constexpr const char *kTmpShellui =
    "/user/data/onion-overlay-panel.json.tmp";

struct Item {
  int slot = -1;
  std::string text;
  float x = 0.f, y = 0.f, w = 0.f, h = 0.f, mt = 0.f;
  uint32_t rgb = 0xFFFFFF;
  bool big = false;
};

struct Shot {
  bool shown = false;
  std::string reason;
  std::string time;
  std::string title;
  std::string layout;
  float screen_w = 0.f, screen_h = 0.f;
  int pt = 0, big_pt = 0;
  int font_style = 0, font_weight = 0;
  bool bg = false;
  float bg_x = 0.f, bg_y = 0.f, bg_w = 0.f, bg_h = 0.f, bg_alpha = 0.f;
  std::vector<Item> items;
};

/** JSON string body: quotes, backslash and control characters escaped,
 *  everything else (UTF-8 included) as is. */
inline void append_escaped(std::string &out, const std::string &s) {
  for (unsigned char c : s) {
    switch (c) {
    case '"':
      out += "\\\"";
      break;
    case '\\':
      out += "\\\\";
      break;
    case '\n':
      out += "\\n";
      break;
    case '\r':
      out += "\\r";
      break;
    case '\t':
      out += "\\t";
      break;
    default:
      if (c < 0x20) {
        char b[8];
        std::snprintf(b, sizeof(b), "\\u%04x", c);
        out += b;
      } else {
        out += static_cast<char>(c);
      }
    }
  }
}

/** Shortest of up to three decimals ("12", "12.5", "0.706"); NaN/inf -> 0. */
inline std::string num(float v) {
  if (!std::isfinite(v))
    return "0";
  char b[32];
  std::snprintf(b, sizeof(b), "%.3f", static_cast<double>(v));
  std::string s(b);
  while (!s.empty() && s.back() == '0')
    s.pop_back();
  if (!s.empty() && s.back() == '.')
    s.pop_back();
  if (s == "-0")
    s = "0";
  return s;
}

inline std::string to_json(const Shot &p) {
  std::string o;
  o.reserve(256 + p.items.size() * 112);
  auto str = [&o](const char *key, const std::string &v) {
    o += '"';
    o += key;
    o += "\":\"";
    append_escaped(o, v);
    o += "\",";
  };
  auto val = [&o](const char *key, const std::string &v) {
    o += '"';
    o += key;
    o += "\":";
    o += v;
    o += ',';
  };
  o += "{\"v\":1,";
  val("shown", p.shown ? "true" : "false");
  str("reason", p.reason);
  str("time", p.time);
  str("title", p.title);
  str("layout", p.layout);
  val("screen_w", num(p.screen_w));
  val("screen_h", num(p.screen_h));
  val("pt", std::to_string(p.pt));
  val("big_pt", std::to_string(p.big_pt));
  val("font_style", std::to_string(p.font_style));
  val("font_weight", std::to_string(p.font_weight));
  if (p.bg) {
    o += "\"bg\":{";
    val("x", num(p.bg_x));
    val("y", num(p.bg_y));
    val("w", num(p.bg_w));
    val("h", num(p.bg_h));
    o += "\"rgba\":[0,0,0," + num(p.bg_alpha) + "]},";
  } else {
    o += "\"bg\":null,";
  }
  o += "\"items\":[";
  for (size_t i = 0; i < p.items.size(); ++i) {
    const Item &it = p.items[i];
    if (i)
      o += ',';
    o += '{';
    val("slot", std::to_string(it.slot));
    str("text", it.text);
    val("x", num(it.x));
    val("y", num(it.y));
    val("w", num(it.w));
    val("h", num(it.h));
    val("mt", num(it.mt));
    char hex[8];
    std::snprintf(hex, sizeof(hex), "%06X", it.rgb & 0xFFFFFFu);
    str("rgb", hex);
    o += "\"big\":";
    o += it.big ? "true" : "false";
    o += '}';
  }
  o += "]}\n";
  return o;
}

} // namespace onion::shellui::panel_json

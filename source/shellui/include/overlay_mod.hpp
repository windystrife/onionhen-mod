/* Copyright (C) 2026 OnionHEN Mod contributors — GPL-3.0-or-later.
 *
 * OnionHEN Mod overlay renderer: Gọn (bar), Chi tiết (detail) and Chỉ FPS
 * layouts driven by onion::overlay_fields. Replaces the stock six-segment
 * monitor bar; position, alignment, font size and background still come from
 * the stock [overlay] settings.
 */
#pragma once

#include <onion/settings.hpp>

#include <cstdint>

namespace onion::shellui::overlay_mod {

/** Values sampled inside ShellUI (same sources as the stock bar). */
struct ShellMetrics {
  bool cpu_temp_ok = false;
  int cpu_temp = 0;
  bool cpu_usage_ok = false;
  float cpu_avg = 0.f;
  float cores[8] = {};
  bool gpu_temp_ok = false;
  int gpu_temp = 0;
  bool vram_ok = false;
  float vram_pct = 0.f;
  bool ram_ok = false;
  int ram_mb = 0;
  bool fan_ok = false;
  float fan_pct = 0.f;
  bool ip_ok = false;
  char ip[64] = {};
};

/** Fields the live layout draws (0 when the overlay is off). */
uint64_t active_fields(const onion::Settings &cfg);

/** True when the widget set must be rebuilt for the new settings. */
bool structure_changed(const onion::Settings &a, const onion::Settings &b);

/** Remove every Mod widget and create the set for the live settings.
 *  Returns false when the game scene is not ready yet. */
bool rebuild();

/** Remove every Mod widget. */
void remove_all();

/** Refresh texts and positions; call every couple of UI frames. When
 *  /data/onion-overlay-shot exists it also writes the panel to
 *  /data/onion-overlay-panel.json for remote shots (overlay_panel_json.hpp)
 *  and removes the switch. */
void render(const ShellMetrics &metrics);

/** Overlay off: answers a remote-shot request with shown=false. */
void export_panel_off();

} // namespace onion::shellui::overlay_mod

/* Copyright (C) 2025 OnionHEN / LightningMods — OnPress overlay domain */
#include "onpress.hpp"
#include "overlay_mod.hpp"
#include "overlay_runtime.hpp"
#include <cstdlib>
#include <cstring>
#include <unistd.h>

/**
 * OnionHEN Mod: the stock six-segment bar is replaced by the field-driven
 * overlay (overlay_mod.cpp). Stock widgets are still removed in case an
 * older build left them on the game scene.
 */
void rebuild_overlay_bar() {
  RemoveGameWidget(REMOVE_ALL_OVERLAYS);
  apply_overlay_layout();
  onion::shellui::overlay_mod::rebuild();
  onion::shellui::shellui_overlay_notify_rebuilt(shellui_overlay_snapshot());
}

static OnPressResult id_overlay_layout(OnPressContext &ctx) {
  const int layout = atoi(ctx.value.c_str());
  if (layout == ctx.pending.overlay_layout)
    return OnPressResult::EarlyReturn;
  if (layout < onion::overlay_fields::kLayoutBar ||
      layout > onion::overlay_fields::kLayoutFps)
    return OnPressResult::EarlyReturn;
  ctx.pending.overlay_layout = layout;
  ctx.rebuild_overlay = true;
  return OnPressResult::Handled;
}

/* id_om_b_<field> toggles a Gọn field, id_om_d_<field> a Chi tiết field. */
static OnPressResult overlay_field_toggle(OnPressContext &ctx) {
  const bool bar = ctx.id.rfind("id_om_b_", 0) == 0;
  const auto *info = onion::overlay_fields::field_by_id(
      std::string_view(ctx.id).substr(std::strlen("id_om_b_")));
  if (!info)
    return OnPressResult::NotMine;
  uint64_t &mask =
      bar ? ctx.pending.overlay_bar_fields : ctx.pending.overlay_detail_fields;
  const bool on = onion::overlay_fields::has(mask, info->field);
  if (atoi(ctx.value.c_str()) == static_cast<int>(on))
    return OnPressResult::EarlyReturn;
  mask ^= onion::overlay_fields::bit(info->field);
  ctx.rebuild_overlay = true;
  return OnPressResult::Handled;
}

static const OnPressPrefixEntry kPrefix[] = {
    {"id_om_b_", overlay_field_toggle},
    {"id_om_d_", overlay_field_toggle},
};

const OnPressPrefixEntry *onpress_overlay_prefix(size_t *count) {
  *count = sizeof(kPrefix) / sizeof(kPrefix[0]);
  return kPrefix;
}

static OnPressResult toggle_overlay_flag(OnPressContext &ctx, bool &flag) {
  if (atoi(ctx.value.c_str()) == flag) {
    return OnPressResult::EarlyReturn;
  }
  flag = !flag;
  ctx.rebuild_overlay = true;
  return OnPressResult::Handled;
}

static OnPressResult id_overlay_enabled(OnPressContext &ctx) {
  return toggle_overlay_flag(ctx, ctx.pending.overlay_enabled);
}

static OnPressResult id_overlay_background(OnPressContext &ctx) {
  return toggle_overlay_flag(ctx, ctx.pending.overlay_background);
}

static OnPressResult id_overlay_gpu(OnPressContext &ctx) {
  return toggle_overlay_flag(ctx, ctx.pending.overlay_gpu);
}

static OnPressResult id_overlay_cpu(OnPressContext &ctx) {
  if (atoi(ctx.value.c_str()) == ctx.pending.overlay_cpu) {
    return OnPressResult::EarlyReturn;
  }
  if (!atoi(ctx.value.c_str()) && ctx.pending.all_cpu_usage) {
    notify("notify.overlay.disable_cpu_first");
    return OnPressResult::EarlyReturn;
  }
  ctx.pending.overlay_cpu = !ctx.pending.overlay_cpu;
  ctx.rebuild_overlay = true;
  return OnPressResult::Handled;
}

static OnPressResult id_overlay_fps(OnPressContext &ctx) {
  return toggle_overlay_flag(ctx, ctx.pending.overlay_fps);
}

static OnPressResult id_overlay_ram(OnPressContext &ctx) {
  return toggle_overlay_flag(ctx, ctx.pending.overlay_ram);
}

static OnPressResult id_overlay_ip(OnPressContext &ctx) {
  return toggle_overlay_flag(ctx, ctx.pending.overlay_ip);
}

static OnPressResult id_overlay_fan(OnPressContext &ctx) {
  return toggle_overlay_flag(ctx, ctx.pending.overlay_fan);
}

static OnPressResult id_all_cpu_usage(OnPressContext &ctx) {
  if (ctx.pending.all_cpu_usage == atoi(ctx.value.c_str())) {
    return OnPressResult::EarlyReturn;
  }
  if (!ctx.pending.overlay_cpu) {
    notify("notify.overlay.enable_cpu_first");
    return OnPressResult::EarlyReturn;
  }
  ctx.pending.all_cpu_usage = !ctx.pending.all_cpu_usage;
  ctx.rebuild_overlay = true;
  return OnPressResult::Handled;
}

static OnPressResult id_overlay_change_pos(OnPressContext &ctx) {
  if ((overlay_positions)atoi(ctx.value.c_str()) == ctx.pending.overlay_pos) {
    return OnPressResult::EarlyReturn;
  }
  ctx.pending.overlay_pos = atoi(ctx.value.c_str());
  ctx.rebuild_overlay = true;
  return OnPressResult::Handled;
}

static OnPressResult id_overlay_align(OnPressContext &ctx) {
  const int align = atoi(ctx.value.c_str());
  if (align == ctx.pending.overlay_align) {
    return OnPressResult::EarlyReturn;
  }
  ctx.pending.overlay_align = align;
  ctx.rebuild_overlay = true;
  return OnPressResult::Handled;
}

static OnPressResult id_overlay_font_size(OnPressContext &ctx) {
  const int size = atoi(ctx.value.c_str());
  if (size == ctx.pending.overlay_font_size) {
    return OnPressResult::EarlyReturn;
  }
  if (size != onion::kOverlayFontSmall && size != onion::kOverlayFontMedium &&
      size != onion::kOverlayFontLarge) {
    return OnPressResult::EarlyReturn;
  }
  ctx.pending.overlay_font_size = size;
  ctx.rebuild_overlay = true;
  return OnPressResult::Handled;
}

static OnPressResult overlay_set_order(OnPressContext &ctx, int metric) {
  const int position = atoi(ctx.value.c_str());
  const int current =
      onion::overlay_metric_position(ctx.pending.overlay_order, metric);
  if (position == current) {
    return OnPressResult::EarlyReturn;
  }
  if (position < 1 || position > onion::kOverlayMetricCount) {
    return OnPressResult::EarlyReturn;
  }
  onion::overlay_move_metric(ctx.pending.overlay_order, metric, position);
  ctx.rebuild_overlay = true;
  return OnPressResult::Handled;
}

static OnPressResult id_overlay_fps_order(OnPressContext &ctx) {
  return overlay_set_order(ctx, onion::kOverlayMetricFps);
}

static OnPressResult id_overlay_cpu_order(OnPressContext &ctx) {
  return overlay_set_order(ctx, onion::kOverlayMetricCpu);
}

static OnPressResult id_overlay_gpu_order(OnPressContext &ctx) {
  return overlay_set_order(ctx, onion::kOverlayMetricGpu);
}

static OnPressResult id_overlay_ram_order(OnPressContext &ctx) {
  return overlay_set_order(ctx, onion::kOverlayMetricMemory);
}

static OnPressResult id_overlay_ip_order(OnPressContext &ctx) {
  return overlay_set_order(ctx, onion::kOverlayMetricIp);
}

static OnPressResult id_overlay_fan_order(OnPressContext &ctx) {
  return overlay_set_order(ctx, onion::kOverlayMetricFan);
}

static const OnPressExactEntry kExact[] = {
    {"id_overlay_enabled", id_overlay_enabled},
    {"id_overlay_layout", id_overlay_layout},
    {"id_overlay_background", id_overlay_background},
    {"id_overlay_gpu", id_overlay_gpu},
    {"id_overlay_cpu", id_overlay_cpu},
    {"id_overlay_fps", id_overlay_fps},
    {"id_overlay_ram", id_overlay_ram},
    {"id_overlay_ip", id_overlay_ip},
    {"id_overlay_fan", id_overlay_fan},
    {"id_all_cpu_usage", id_all_cpu_usage},
    {"id_overlay_change_pos", id_overlay_change_pos},
    {"id_overlay_align", id_overlay_align},
    {"id_overlay_font_size", id_overlay_font_size},
    {"id_overlay_fps_order", id_overlay_fps_order},
    {"id_overlay_cpu_order", id_overlay_cpu_order},
    {"id_overlay_gpu_order", id_overlay_gpu_order},
    {"id_overlay_ram_order", id_overlay_ram_order},
    {"id_overlay_ip_order", id_overlay_ip_order},
    {"id_overlay_fan_order", id_overlay_fan_order},
};

const OnPressExactEntry *onpress_overlay_exact(size_t *count) {
  *count = sizeof(kExact) / sizeof(kExact[0]);
  return kExact;
}

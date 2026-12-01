/* Copyright (C) 2026 OnionHEN Mod contributors — GPL-3.0-or-later.
 *
 * Internal 3D render-resolution probe for the RENDER overlay field.
 */
#pragma once

#include <cstdint>
#include <sys/types.h>

namespace onion::daemon::render_res {

/**
 * Read-only estimate of the title's internal 3D render extent (before upscale),
 * recovered from the viewport-scale / screen-scissor registers in the DCB
 * command stream it submits. `out_w`/`out_h` is the video-out mode (0 if
 * unknown) and only steers the aspect filter.
 *
 * Returns true and writes `*rw`/`*rh` when a plausible mode was found. Never
 * writes to the game process. The first successful call logs calibration data
 * ("render-probe:") so the result can be checked against hardware.
 */
bool probe(pid_t pid, uint16_t out_w, uint16_t out_h, uint16_t *rw,
           uint16_t *rh);

} // namespace onion::daemon::render_res

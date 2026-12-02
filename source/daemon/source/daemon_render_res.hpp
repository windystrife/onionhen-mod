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
 * recovered from the GPU context-register shadow libSceAgcDriver keeps in the
 * game's user memory (viewport, scissor and depth-target size; see
 * onion/ctx_shadow.hpp). `out_w`/`out_h` is the video-out mode (0 if unknown):
 * it sets the aspect filter and caps the pick below the upscale target.
 *
 * Each call samples the shadow for about 100 ms. Returns true and writes
 * `*rw`/`*rh` when a mode was picked. Never writes to the game process. Logs
 * calibration data ("render-probe:") when the pick changes or nothing is found.
 */
bool probe(pid_t pid, uint16_t out_w, uint16_t out_h, uint16_t *rw,
           uint16_t *rh);

} // namespace onion::daemon::render_res

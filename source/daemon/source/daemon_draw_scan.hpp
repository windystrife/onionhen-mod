/* Copyright (C) 2026 OnionHEN Mod contributors — GPL-3.0-or-later.
 *
 * DRAWS counted by the daemon itself, from the title's own command stream
 * (no FG tool, no plugin in the title).
 */
#pragma once

#include <onion/overlay_stats.h>

#include <cstdint>
#include <sys/types.h>

namespace onion::daemon::draw_scan {

/**
 * Fills rec->draw_* for the running title. Call about once a second while
 * the DRAWS field is on and a title runs.
 *
 * The first calls of a title find the frame chains: after 30 s it maps the
 * title's page tables, reads 512 bytes of every 64 KiB block to find the
 * ones holding PM4, then reads those in full (~150 ms slices) for
 * INDIRECT_BUFFER CHAIN links (onion/draw_scan.hpp).
 * After that each call re-walks the few chain heads that carried the most
 * draws, plus the 64 KiB blocks around them for kicks written since, and
 * publishes the median of the last three per-second maxima.
 *
 * Read-only throughout: DMAP reads of the title's pages, never a write, never
 * an uncached page or one above RAM. Returns true when rec->draw_* holds a
 * value worth publishing. Logs "draw-scan:" lines.
 */
bool probe(pid_t pid, OnionSysStats *rec);

/** Same, also noting the FG tool's draws= of this tick (0 = none) for the
 *  minute log only, so a hardware run compares the two counts on the same
 *  frames. The overlay never shows the FG number. */
bool probe(pid_t pid, uint32_t fg_draws, OnionSysStats *rec);

/** Call while the field is off: drops all state and memory. */
void field_off();

} // namespace onion::daemon::draw_scan

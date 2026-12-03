/* Copyright (C) 2026 OnionHEN Mod contributors — GPL-3.0-or-later.
 *
 * Draw calls per frame for the DRAWS overlay field.
 */
#pragma once

#include <onion/overlay_stats.h>

#include <string_view>
#include <sys/types.h>

namespace onion::daemon::draw_stat {

/**
 * Fills rec->draw_* for the running title.
 *
 * The number comes from the onion_drawstat plugin, which this call also
 * installs and starts the first time it is needed: the plugin is embedded in
 * this ELF, so switching the field on is the whole setup — nothing to copy to
 * the console and nothing to bind in the Toolbox.
 *
 * Call it about once a second while the field is on. Returns true when
 * rec->draw_* holds a value worth publishing. Logs "draw-stat:" lines for what
 * only hardware can answer: whether the plugin loaded, whether it found a call
 * site, and what the counting costs.
 */
bool probe(pid_t pid, std::string_view title_id, OnionSysStats *rec);

/** Forget the title: the next probe installs and measures from scratch. */
void reset();

} // namespace onion::daemon::draw_stat

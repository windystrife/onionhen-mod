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
 * installs and starts when it is needed: the plugin is embedded in this ELF,
 * so switching the field on is the whole setup — nothing to copy to the
 * console and nothing to bind in the Toolbox.
 *
 * Loading into a title is not free, so it is rationed: nothing until the
 * title has been up 90 s (@title_age_ns, the process age; 0 when unknown),
 * one load per title process, and after a failed load none at all until
 * field_off() is called.
 *
 * Call it about once a second while the field is on. Returns true when
 * rec->draw_* holds a value worth publishing. Logs "draw-stat:" lines for what
 * only hardware can answer: whether the plugin loaded, whether it found a call
 * site, and what the counting costs.
 */
bool probe(pid_t pid, std::string_view title_id, uint64_t title_age_ns,
           OnionSysStats *rec);

/** Call while the field is off: switching it on again is the user asking for
 *  one more load after a failure. */
void field_off();

/** Forget the title: the next probe installs and measures from scratch. */
void reset();

} // namespace onion::daemon::draw_stat

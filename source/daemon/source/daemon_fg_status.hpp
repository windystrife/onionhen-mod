/* Copyright (C) 2026 OnionHEN Mod contributors — GPL-3.0-or-later.
 *
 * FG / UPS overlay fields: reads the status line a frame-generation tool
 * writes to /data/ps5-fg-status.txt (contract in onion/fg_status.hpp).
 * Read-only: no ptrace, no module load, nothing written into the title.
 */
#pragma once

#include <onion/overlay_stats.h>

#include <string_view>

namespace onion::daemon::fg_status {

/**
 * Looks for the status file at /data/ps5-fg-status.txt and, while a title
 * runs, under that title's newest /mnt/sandbox/<TID>_NNN/data/ (the file may
 * land there when the writer runs inside the title's sandbox), takes the
 * newest of the two, and fills rec->fg_* when it parses and is fresh. Call it
 * about once a second. Logs ("fg-status:") only when what it sees changes.
 */
bool probe(std::string_view title_id, OnionSysStats *rec);

/** FG, UPS and RENDER are all off: forget the staleness state. */
void field_off();

} // namespace onion::daemon::fg_status

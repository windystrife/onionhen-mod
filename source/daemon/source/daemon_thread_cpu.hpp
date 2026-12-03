/* Copyright (C) 2026 OnionHEN Mod contributors — GPL-3.0-or-later.
 *
 * Per-thread CPU time of the running title for the CPU THREAD / GAME CPU
 * overlay fields (see onion/thread_cpu.hpp for what the numbers mean).
 */
#pragma once

#include <onion/overlay_stats.h>

#include <sys/types.h>

namespace onion::daemon::thread_cpu {

/**
 * Reads every thread of `pid` (sysctl KERN_PROC_PID | KERN_PROC_INC_THREAD,
 * read-only: no ioctl, nothing written to the title) and, from the second
 * call on, fills rec->thr_* with the loads since the previous call. Call it
 * about once a second. Returns true when rec->thr_* holds a fresh value.
 * Logs calibration lines ("thread-cpu:") with thread names a few times per
 * title.
 */
bool probe(pid_t pid, OnionSysStats *rec);

} // namespace onion::daemon::thread_cpu

/* Copyright (C) 2026 OnionHEN Mod contributors — GPL-3.0-or-later.
 *
 * The block the onion_drawstat PRX keeps in its own .data and the daemon reads
 * out of the title's process.
 *
 * The PRX only ever counts. Everything derived — draws per frame, cost per
 * frame — is the daemon's job (onion/draw_rate.hpp), so the title's submit
 * path stays a few adds long and the arithmetic stays host-testable.
 *
 * The daemon finds this block by asking the kernel for the PRX's map base in
 * the title and scanning the first pages for kOnionDrawStatMagic: no offset is
 * hard-coded, so a rebuilt PRX does not need a matching daemon.
 *
 * Shared verbatim between the PRX and the daemon. Keep it C and dependency
 * free.
 */
#ifndef ONION_DRAWSTAT_H
#define ONION_DRAWSTAT_H

#include <stdint.h>

/* "ONDRAWS1", little-endian. Lives at offset 0 and is set at build time, so
 * the daemon can find the block even if module_start never finished. */
#define ONION_DRAWSTAT_MAGIC 0x3153574152444E4Full
#define ONION_DRAWSTAT_VERSION 1u

/* state bits */
#define ONION_DRAWSTAT_RESOLVED 0x0001u  /* submit entry point found */
#define ONION_DRAWSTAT_SCANNED 0x0002u   /* address-space scan finished */
#define ONION_DRAWSTAT_HOOKED 0x0004u    /* at least one call site redirected */
#define ONION_DRAWSTAT_COUNTING 0x0008u  /* a submit has been counted */
#define ONION_DRAWSTAT_NID 0x0010u       /* entry came from the NID import */
#define ONION_DRAWSTAT_MPROTECT 0x0020u  /* a page had to be made writable */
#define ONION_DRAWSTAT_STOPPED 0x0040u   /* module_stop ran, sites restored */

typedef struct {
  uint64_t magic;   /* +0x00 ONION_DRAWSTAT_MAGIC */
  uint32_t version; /* +0x08 */
  uint32_t bytes;   /* +0x0C sizeof(this) */
  uint32_t state;   /* +0x10 ONION_DRAWSTAT_* */
  uint32_t pid;     /* +0x14 title pid, as the PRX sees it */

  /* Monotonic since module_start. Written with relaxed atomics from whichever
   * title thread submits; the daemon only ever subtracts two reads. */
  uint64_t submits;    /* +0x18 command buffers handed to the driver */
  uint64_t draws;      /* +0x20 draw packets in them */
  uint64_t multi;      /* +0x28 of those, count-in-GPU-memory packets */
  uint64_t dispatches; /* +0x30 compute dispatches */
  uint64_t dwords;     /* +0x38 dwords walked */
  uint64_t rejected;   /* +0x40 submits whose buffer did not parse as PM4 */
  uint64_t unreadable; /* +0x48 indirect-buffer targets refused */
  uint64_t truncated;  /* +0x50 walks cut short by the budget or a short read */
  uint64_t hook_tsc;   /* +0x58 TSC ticks spent inside the counter */

  /* Set once by the scan. */
  uint64_t submit_addr; /* +0x60 resolved sceAgcDriverSubmitDcb */
  uint64_t hook_addr;   /* +0x68 our wrapper */
  uint32_t sites;       /* +0x70 call sites redirected */
  uint32_t regions;     /* +0x74 regions walked */
  uint64_t scan_bytes;  /* +0x78 bytes compared */
  uint32_t max_words;   /* +0x80 largest command buffer seen, in dwords */
  uint32_t budget;      /* +0x84 per-submit dword budget (0 = whole buffer) */
  uint32_t scan_ms;     /* +0x88 how long the scan took */
  uint32_t reserved;    /* +0x8C */
} OnionDrawStat;

#endif /* ONION_DRAWSTAT_H */

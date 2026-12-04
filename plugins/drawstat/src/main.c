/* Copyright (C) 2026 OnionHEN Mod contributors — GPL-3.0-or-later.
 *
 * onion_drawstat.prx — draw-call counter for the OnionHEN Mod overlay.
 *
 * WHY A PLUGIN AT ALL
 *
 * Every other number in this overlay is read from outside the title, through
 * DMAP. Draw calls cannot be: libSceAgcDriver builds the INDIRECT_BUFFER
 * packet on the stack and hands it to the kernel by ioctl, so the address of
 * the graphics command buffer never reaches a place the daemon could read
 * (source/daemon/source/daemon_render_res.cpp). Seeing every command buffer
 * means being inside the process at the moment of submission.
 *
 * WHAT IT HOOKS
 *
 * libSceAgcDriver's own entry point, nothing of the title's:
 *
 *     int32_t sceAgcDriverSubmitDcb(void *description);
 *     struct { const uint32_t *words; uint32_t word_count;
 *              uint8_t flag; uint8_t pad[3]; };
 *
 * The signature and the 16-byte description are the ones the open-source PS5
 * Vulkan driver uses on hardware (ext/PS5_Vulkan, driver/ps5vk_queue.c), not
 * anything recovered from a game. Nothing of the title's code or data layout
 * is needed or looked at.
 *
 * HOW THE CALL IS REDIRECTED
 *
 * By pointer, not by patching code. The entry point's address is resolved
 * through this module's own imports; the address space is then scanned for
 * words equal to it — the GOT slots its callers jump through — and those are
 * replaced with the address of the wrapper below. Nothing is disassembled, no
 * prologue is rewritten, and module_stop puts the original value back. A slot
 * whose page is read-only is made writable first; everything else is left
 * exactly as it was.
 *
 * WHAT THE WRAPPER DOES
 *
 * Walks the submitted buffer read-only with onion/pm4_count.h, adds the draw
 * packets to a counter, and calls the real entry point. It never writes the
 * command stream, never adds a packet, never touches the GPU: a crash in the
 * title cannot come from a changed command buffer, because none is changed.
 * It also never divides — draws per frame is the daemon's arithmetic, over
 * flips it already counts for FPS.
 *
 * Imports only libkernel.prx and the one AGC entry point.
 */

#include <stddef.h>
#include <stdint.h>

#include <onion/pm4_count.h>

#include <onion/drawstat.h>

/* ---- libkernel.prx ------------------------------------------------------ */

typedef int64_t ds_ssize_t;
typedef void *ScePthread;

extern int getpid(void);
extern int sceKernelDebugOutText(int channel, const char *text);
extern int sceKernelUsleep(unsigned int usec);
extern uint64_t sceKernelGetProcessTime(void);
extern int sceKernelOpen(const char *path, int flags, int mode);
extern ds_ssize_t sceKernelWrite(int fd, const void *buf, size_t n);
extern int sceKernelClose(int fd);
extern int scePthreadCreate(ScePthread *thread, const void *attr,
                            void *(*entry)(void *), void *arg,
                            const char *name);
extern int sceKernelVirtualQuery(const void *addr, int flags, void *info,
                                 size_t info_size);
extern int sceKernelMprotect(const void *addr, size_t len, int prot);

#define DS_O_WRONLY 0x0001
#define DS_O_APPEND 0x0008
#define DS_O_CREAT 0x0200
#define DS_O_TRUNC 0x0400

/* Where the daemon looks for this block: one line, "<pid> 0x<address>".
 * Writing the address down beats having the daemon guess the module's name in
 * the title, and it is there even if the call-site scan found nothing, which
 * is exactly when the daemon's log needs to say why. */
#define DS_ADDR_PATH "/data/OnionHEN/sprx/onion_drawstat.addr"

#define DS_PROT_READ 0x1
#define DS_PROT_WRITE 0x2

/* sceKernelVirtualQuery flags */
#define DS_VQ_EXACT 0
#define DS_VQ_FIND_NEXT 1

/* The PS4/PS5 shape; only the first six fields are read, and the call is given
 * sizeof(), so a longer struct on a newer firmware still answers. */
typedef struct {
  void *start;
  void *end;
  int64_t offset;
  int32_t protection;
  int32_t memory_type;
  uint32_t flags;
  char name[32];
} DsVirtualQueryInfo;

/* ---- libSceAgcDriver.sprx ----------------------------------------------- */

/* Two spellings of the same entry point, both weak so an absent one leaves a
 * null instead of refusing the module: the plain name, and the encoded name
 * PS5 modules actually export (NID of "sceAgcDriverSubmitDcb", computed with
 * the algorithm that reproduces all eleven published AGC NIDs). Whichever
 * binds is used, and the state word records which. */
extern int32_t sceAgcDriverSubmitDcb(void *description) __attribute__((weak));
extern int32_t ds_submit_dcb_nid(void *description) __asm__(
    "UglJIZjGssM#A#A") __attribute__((weak));

/* The 16-byte description libSceAgcDriver is handed (ext/PS5_Vulkan). */
typedef struct {
  const uint32_t *words;
  uint32_t word_count;
  uint8_t flag;
  uint8_t pad[3];
} DsSubmitDescription;

typedef int32_t (*DsSubmitFn)(void *);

/* ---- state -------------------------------------------------------------- */

/* In .data with the magic already set, so the daemon can find the block (and
 * see that nothing was hooked) even if the worker below never got anywhere. */
__attribute__((used, aligned(16))) OnionDrawStat g_onion_drawstat = {
    .magic = ONION_DRAWSTAT_MAGIC,
    .version = ONION_DRAWSTAT_VERSION,
    .bytes = (uint32_t)sizeof(OnionDrawStat),
};

static DsSubmitFn g_orig;

/* Call sites we changed, so module_stop can put them back. */
#define DS_MAX_SITES 24
static uint64_t *g_sites[DS_MAX_SITES];
static uint32_t g_site_count;

/* Address ranges confirmed readable, so a bogus indirect-buffer address in the
 * command stream costs one counted reject instead of a fault in the title. */
#define DS_RANGES 48
static struct {
  uint64_t start;
  uint64_t end;
} g_range[DS_RANGES];
static volatile uint32_t g_range_count;

/* Our own mapped ranges, which the scan must not touch: this module's GOT
 * holds the entry point's address too, and redirecting that would make the
 * wrapper call itself. */
#define DS_SELF 4
static struct {
  uint64_t start;
  uint64_t end;
} g_self[DS_SELF];
static uint32_t g_self_count;

static volatile int g_stop;

/* ---- freestanding helpers ----------------------------------------------- */

static size_t ds_str(char *dst, size_t pos, size_t cap, const char *src) {
  while (*src && pos + 1 < cap)
    dst[pos++] = *src++;
  if (pos < cap)
    dst[pos] = '\0';
  return pos;
}

static size_t ds_u64(char *dst, size_t pos, size_t cap, uint64_t v) {
  char tmp[24];
  int n = 0;
  if (v == 0)
    tmp[n++] = '0';
  while (v > 0 && n < (int)sizeof(tmp)) {
    tmp[n++] = (char)('0' + (int)(v % 10));
    v /= 10;
  }
  while (n > 0 && pos + 1 < cap)
    dst[pos++] = tmp[--n];
  if (pos < cap)
    dst[pos] = '\0';
  return pos;
}

static size_t ds_hex(char *dst, size_t pos, size_t cap, uint64_t v) {
  static const char kDigits[] = "0123456789abcdef";
  int started = 0;
  pos = ds_str(dst, pos, cap, "0x");
  for (int shift = 60; shift >= 0; shift -= 4) {
    const unsigned nib = (unsigned)((v >> shift) & 0xFu);
    if (nib != 0 || started || shift == 0) {
      started = 1;
      if (pos + 1 < cap)
        dst[pos++] = kDigits[nib];
    }
  }
  if (pos < cap)
    dst[pos] = '\0';
  return pos;
}

static void ds_log(const char *line) {
  sceKernelDebugOutText(0, line);
  sceKernelDebugOutText(0, "\n");
  {
    const int fd = sceKernelOpen("/data/OnionHEN/sprx/onion_drawstat.log",
                                 DS_O_WRONLY | DS_O_CREAT | DS_O_APPEND, 0666);
    if (fd >= 0) {
      size_t n = 0;
      while (line[n] != '\0')
        ++n;
      (void)sceKernelWrite(fd, line, n);
      (void)sceKernelWrite(fd, "\n", 1);
      (void)sceKernelClose(fd);
    }
  }
}

/* Publishes "<pid> 0x<block address>" for the daemon. */
static void ds_publish_address(void) {
  char line[64];
  size_t n = ds_u64(line, 0, sizeof(line), g_onion_drawstat.pid);
  n = ds_str(line, n, sizeof(line), " ");
  n = ds_hex(line, n, sizeof(line), (uint64_t)(uintptr_t)&g_onion_drawstat);
  n = ds_str(line, n, sizeof(line), "\n");
  {
    const int fd = sceKernelOpen(DS_ADDR_PATH,
                                 DS_O_WRONLY | DS_O_CREAT | DS_O_TRUNC, 0666);
    if (fd >= 0) {
      (void)sceKernelWrite(fd, line, n);
      (void)sceKernelClose(fd);
    }
  }
}

/* ---- readable-range cache ---------------------------------------------- */

static int ds_overlaps_self(uint64_t start, uint64_t end) {
  for (uint32_t i = 0; i < g_self_count; ++i)
    if (start < g_self[i].end && g_self[i].start < end)
      return 1;
  return 0;
}

static void ds_remember_range(uint64_t start, uint64_t end) {
  const uint32_t n = __atomic_load_n(&g_range_count, __ATOMIC_ACQUIRE);
  if (n >= DS_RANGES || end <= start)
    return;
  g_range[n].start = start;
  g_range[n].end = end;
  __atomic_store_n(&g_range_count, n + 1, __ATOMIC_RELEASE);
}

/* onion_pm4_count's reader: a direct pointer, once the range is known to be
 * readable. One kernel query per new range, none afterwards. */
static const uint32_t *ds_resolve(void *ctx, uint64_t va, uint32_t want,
                                  uint32_t *avail) {
  (void)ctx;
  *avail = 0;
  if (va < 0x1000u || (va & 3u) != 0u)
    return NULL;

  {
    const uint32_t n = __atomic_load_n(&g_range_count, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < n; ++i) {
      if (va >= g_range[i].start && va < g_range[i].end) {
        uint64_t have = (g_range[i].end - va) / 4u;
        if (have > (uint64_t)want)
          have = want;
        if (have == 0)
          return NULL;
        *avail = (uint32_t)have;
        return (const uint32_t *)(uintptr_t)va;
      }
    }
    if (n >= DS_RANGES)
      return NULL; /* cache full: stop asking the kernel in the submit path */
  }

  {
    DsVirtualQueryInfo info;
    for (size_t i = 0; i < sizeof(info); ++i)
      ((volatile char *)&info)[i] = 0;
    if (sceKernelVirtualQuery((const void *)(uintptr_t)va, DS_VQ_EXACT, &info,
                              sizeof(info)) != 0)
      return NULL;
    if ((info.protection & DS_PROT_READ) == 0)
      return NULL;
    {
      const uint64_t start = (uint64_t)(uintptr_t)info.start;
      const uint64_t end = (uint64_t)(uintptr_t)info.end;
      if (va < start || va >= end)
        return NULL;
      ds_remember_range(start, end);
      {
        uint64_t have = (end - va) / 4u;
        if (have > (uint64_t)want)
          have = want;
        if (have == 0)
          return NULL;
        *avail = (uint32_t)have;
        return (const uint32_t *)(uintptr_t)va;
      }
    }
  }
}

/* ---- the wrapper -------------------------------------------------------- */

static int32_t ds_submit_hook(void *description) {
  const DsSubmitDescription *d = (const DsSubmitDescription *)description;
  if (d != NULL && d->words != NULL && d->word_count != 0u && !g_stop) {
    const uint64_t t0 = __builtin_ia32_rdtsc();
    onion_pm4_counts c;
    const int ok = onion_pm4_count((uint64_t)(uintptr_t)d->words,
                                   d->word_count, g_onion_drawstat.budget,
                                   ds_resolve, NULL, &c);
    OnionDrawStat *s = &g_onion_drawstat;
    __atomic_add_fetch(&s->submits, 1u, __ATOMIC_RELAXED);
    if (ok) {
      __atomic_add_fetch(&s->draws, c.draws, __ATOMIC_RELAXED);
      __atomic_add_fetch(&s->multi, c.multi, __ATOMIC_RELAXED);
      __atomic_add_fetch(&s->dispatches, c.dispatches, __ATOMIC_RELAXED);
      __atomic_add_fetch(&s->dwords, c.dwords, __ATOMIC_RELAXED);
      s->state |= ONION_DRAWSTAT_COUNTING;
    } else {
      __atomic_add_fetch(&s->rejected, 1u, __ATOMIC_RELAXED);
    }
    if (c.unreadable != 0u)
      __atomic_add_fetch(&s->unreadable, c.unreadable, __ATOMIC_RELAXED);
    if (c.truncated != 0u)
      __atomic_add_fetch(&s->truncated, c.truncated, __ATOMIC_RELAXED);
    if (d->word_count > s->max_words)
      s->max_words = d->word_count;
    __atomic_add_fetch(&s->hook_tsc, __builtin_ia32_rdtsc() - t0,
                       __ATOMIC_RELAXED);
  }
  return g_orig(description);
}

/* ---- call-site redirection --------------------------------------------- */

/* Makes [addr, addr+8) writable if it is not already. Returns 1 on success. */
static int ds_make_writable(uint64_t addr) {
  const uint64_t page = 0x4000u; /* PS5 page granularity for mprotect */
  const uint64_t base = addr & ~(page - 1u);
  if (sceKernelMprotect((const void *)(uintptr_t)base, (size_t)page,
                        DS_PROT_READ | DS_PROT_WRITE) != 0)
    return 0;
  g_onion_drawstat.state |= ONION_DRAWSTAT_MPROTECT;
  return 1;
}

/* Replaces every 8-byte word equal to @target in one region. */
static uint32_t ds_patch_region(uint64_t start, uint64_t end, int writable,
                                uint64_t target, uint64_t replacement) {
  uint64_t *p = (uint64_t *)(uintptr_t)(start & ~(uint64_t)7);
  uint64_t *const limit = (uint64_t *)(uintptr_t)(end & ~(uint64_t)7);
  uint32_t hits = 0;
  for (; p < limit; ++p) {
    if (*p != target)
      continue;
    if (!writable && !ds_make_writable((uint64_t)(uintptr_t)p))
      continue;
    *p = replacement;
    if (g_site_count < DS_MAX_SITES)
      g_sites[g_site_count++] = p;
    ++hits;
  }
  return hits;
}

/**
 * Walks the address space and redirects every call site.
 *
 * @named_only limits the pass to regions the kernel gives a name, which is
 * where a module's GOT lives: that pass is small and almost always enough, so
 * the unnamed pass (the title's heaps, gigabytes of it) only runs if the first
 * found nothing.
 */
static uint32_t ds_patch_all(uint64_t target, uint64_t replacement,
                            int named_only, uint64_t byte_budget) {
  DsVirtualQueryInfo info;
  uint64_t next = 0;
  uint32_t hits = 0;
  uint32_t guard = 0;
  uint32_t regions = 0;
  uint64_t scanned = 0;

  while (guard++ < 8192u) {
    uint64_t start, end, size;
    int writable;
    for (size_t i = 0; i < sizeof(info); ++i)
      ((volatile char *)&info)[i] = 0;
    if (sceKernelVirtualQuery((const void *)(uintptr_t)next, DS_VQ_FIND_NEXT,
                              &info, sizeof(info)) != 0)
      break;
    start = (uint64_t)(uintptr_t)info.start;
    end = (uint64_t)(uintptr_t)info.end;
    if (end <= start || end <= next)
      break;
    next = end;
    ++regions;

    size = end - start;
    writable = (info.protection & DS_PROT_WRITE) != 0;
    if ((info.protection & DS_PROT_READ) == 0)
      continue;
    if (size > (64u << 20))
      continue; /* a GOT never lives in a region this size */
    if (named_only && info.name[0] == '\0')
      continue;
    if (ds_overlaps_self(start, end))
      continue;
    if (scanned + size > byte_budget)
      break;
    scanned += size;
    hits += ds_patch_region(start, end, writable, target, replacement);
  }
  g_onion_drawstat.scan_bytes += scanned;
  g_onion_drawstat.regions = regions;
  return hits;
}

/* This module's own ranges, so the scan skips them. */
static void ds_learn_self(void) {
  const void *const probes[3] = {(const void *)(uintptr_t)&ds_submit_hook,
                                 (const void *)&g_onion_drawstat,
                                 (const void *)&g_orig};
  for (int i = 0; i < 3; ++i) {
    DsVirtualQueryInfo info;
    for (size_t k = 0; k < sizeof(info); ++k)
      ((volatile char *)&info)[k] = 0;
    if (sceKernelVirtualQuery(probes[i], DS_VQ_EXACT, &info, sizeof(info)) != 0)
      continue;
    {
      const uint64_t start = (uint64_t)(uintptr_t)info.start;
      const uint64_t end = (uint64_t)(uintptr_t)info.end;
      if (end <= start || ds_overlaps_self(start, end))
        continue;
      if (g_self_count < DS_SELF) {
        g_self[g_self_count].start = start;
        g_self[g_self_count].end = end;
        ++g_self_count;
      }
    }
  }
}

/* ---- worker ------------------------------------------------------------- */

/* module_start must come back inside the loader's timeout, and the scan is the
 * slow part, so it runs here. */
static void *ds_worker(void *arg) {
  char line[320];
  size_t n;
  uint64_t t0, target;
  uint32_t hits;

  (void)arg;
  g_onion_drawstat.pid = (uint32_t)getpid();
  /* Publish first, so the daemon can read the state bits even when nothing
   * below works out -- "did not bind" and "never started" must not look the
   * same from outside. */
  ds_publish_address();

  /* A call site only holds the entry point's address once the title has
   * actually called it, so give the first frames a moment. */
  for (int i = 0; i < 12 && !g_stop; ++i)
    sceKernelUsleep(250000); /* 3 s */
  if (g_stop)
    return NULL;

  if (&ds_submit_dcb_nid != NULL) {
    g_orig = (DsSubmitFn)&ds_submit_dcb_nid;
    g_onion_drawstat.state |= ONION_DRAWSTAT_NID;
  } else if (&sceAgcDriverSubmitDcb != NULL) {
    g_orig = (DsSubmitFn)&sceAgcDriverSubmitDcb;
  }
  if (g_orig == NULL) {
    ds_log("drawstat: sceAgcDriverSubmitDcb did not bind (neither spelling); "
           "nothing hooked");
    return NULL;
  }
  target = (uint64_t)(uintptr_t)g_orig;
  g_onion_drawstat.submit_addr = target;
  g_onion_drawstat.hook_addr = (uint64_t)(uintptr_t)&ds_submit_hook;
  g_onion_drawstat.state |= ONION_DRAWSTAT_RESOLVED;

  ds_learn_self();

  /* Lazy binding means an early pass can legitimately find nothing: retry for
   * about half a minute before giving up. The named-region pass is the cheap
   * one; the unnamed pass (the title's heaps) only runs if it came up empty. */
  t0 = sceKernelGetProcessTime();
  hits = 0;
  for (int attempt = 0; attempt < 8 && hits == 0 && !g_stop; ++attempt) {
    if (attempt > 0)
      for (int i = 0; i < 16 && !g_stop; ++i)
        sceKernelUsleep(250000); /* 4 s between attempts */
    if (g_stop)
      break;
    hits = ds_patch_all(target, (uint64_t)(uintptr_t)&ds_submit_hook,
                        /*named_only=*/1, 512ull << 20);
    if (hits == 0 && attempt >= 2)
      hits = ds_patch_all(target, (uint64_t)(uintptr_t)&ds_submit_hook,
                          /*named_only=*/0, 2048ull << 20);
  }
  g_onion_drawstat.scan_ms =
      (uint32_t)((sceKernelGetProcessTime() - t0) / 1000ull);
  g_onion_drawstat.sites = hits;
  g_onion_drawstat.state |= ONION_DRAWSTAT_SCANNED;
  if (hits != 0)
    g_onion_drawstat.state |= ONION_DRAWSTAT_HOOKED;

  n = ds_str(line, 0, sizeof(line), "drawstat: pid=");
  n = ds_u64(line, n, sizeof(line), g_onion_drawstat.pid);
  n = ds_str(line, n, sizeof(line), " submit=");
  n = ds_hex(line, n, sizeof(line), target);
  n = ds_str(line, n, sizeof(line),
             (g_onion_drawstat.state & ONION_DRAWSTAT_NID) ? " (nid)"
                                                           : " (name)");
  n = ds_str(line, n, sizeof(line), " state=");
  n = ds_hex(line, n, sizeof(line), g_onion_drawstat.state);
  n = ds_str(line, n, sizeof(line), " sites=");
  n = ds_u64(line, n, sizeof(line), hits);
  n = ds_str(line, n, sizeof(line), " regions=");
  n = ds_u64(line, n, sizeof(line), g_onion_drawstat.regions);
  n = ds_str(line, n, sizeof(line), " scanned_mib=");
  n = ds_u64(line, n, sizeof(line), g_onion_drawstat.scan_bytes >> 20);
  n = ds_str(line, n, sizeof(line), " scan_ms=");
  n = ds_u64(line, n, sizeof(line), g_onion_drawstat.scan_ms);
  n = ds_str(line, n, sizeof(line), " block=");
  (void)ds_hex(line, n, sizeof(line), (uint64_t)(uintptr_t)&g_onion_drawstat);
  ds_log(line);

  if (hits == 0) {
    ds_log("drawstat: no call site found; the daemon will show no DRAWS");
    return NULL;
  }

  /* One line a minute, so the log alone says whether counting works and what
   * it costs. */
  while (!g_stop) {
    for (int i = 0; i < 240 && !g_stop; ++i)
      sceKernelUsleep(250000);
    if (g_stop)
      break;
    n = ds_str(line, 0, sizeof(line), "drawstat: submits=");
    n = ds_u64(line, n, sizeof(line), g_onion_drawstat.submits);
    n = ds_str(line, n, sizeof(line), " draws=");
    n = ds_u64(line, n, sizeof(line), g_onion_drawstat.draws);
    n = ds_str(line, n, sizeof(line), " multi=");
    n = ds_u64(line, n, sizeof(line), g_onion_drawstat.multi);
    n = ds_str(line, n, sizeof(line), " disp=");
    n = ds_u64(line, n, sizeof(line), g_onion_drawstat.dispatches);
    n = ds_str(line, n, sizeof(line), " mdwords=");
    n = ds_u64(line, n, sizeof(line), g_onion_drawstat.dwords >> 20);
    n = ds_str(line, n, sizeof(line), " reject=");
    n = ds_u64(line, n, sizeof(line), g_onion_drawstat.rejected);
    n = ds_str(line, n, sizeof(line), " unread=");
    n = ds_u64(line, n, sizeof(line), g_onion_drawstat.unreadable);
    n = ds_str(line, n, sizeof(line), " trunc=");
    n = ds_u64(line, n, sizeof(line), g_onion_drawstat.truncated);
    n = ds_str(line, n, sizeof(line), " maxwords=");
    n = ds_u64(line, n, sizeof(line), g_onion_drawstat.max_words);
    n = ds_str(line, n, sizeof(line), " ranges=");
    n = ds_u64(line, n, sizeof(line), g_range_count);
    n = ds_str(line, n, sizeof(line), " mtsc=");
    (void)ds_u64(line, n, sizeof(line), g_onion_drawstat.hook_tsc >> 20);
    ds_log(line);
  }
  return NULL;
}

/* ---- module entry ------------------------------------------------------- */

__attribute__((visibility("hidden"))) int module_start(size_t argc,
                                                       const void *argp) {
  ScePthread thread = NULL;
  (void)argc;
  (void)argp;
  g_onion_drawstat.pid = (uint32_t)getpid();
  ds_log("drawstat: module_start, waiting for the driver to bind");
  if (scePthreadCreate(&thread, NULL, ds_worker, NULL, "OnionDrawStat") != 0) {
    ds_log("drawstat: scePthreadCreate failed; nothing hooked");
    return 0;
  }
  return 0;
}

__attribute__((visibility("hidden"))) int module_stop(size_t argc,
                                                      const void *argp) {
  (void)argc;
  (void)argp;
  g_stop = 1;
  /* Put the call sites back before the wrapper's code can go away. */
  for (uint32_t i = 0; i < g_site_count; ++i)
    if (g_sites[i] != NULL)
      *g_sites[i] = (uint64_t)(uintptr_t)g_orig;
  g_site_count = 0;
  g_onion_drawstat.state &= ~(uint32_t)ONION_DRAWSTAT_HOOKED;
  g_onion_drawstat.state |= ONION_DRAWSTAT_STOPPED;
  /* Any thread already inside the wrapper needs to leave it. */
  sceKernelUsleep(200000);
  ds_log("drawstat: module_stop, call sites restored");
  return 0;
}

/* Copyright (C) 2026 OnionHEN Mod contributors — GPL-3.0-or-later.
 *
 * Seqlock records for the OnionHEN Mod overlay, published by the daemon and
 * read by ShellUI (same model as onion/fps_sample.h: ShellUI never issues an
 * ioctl or a privileged syscall for these values).
 *
 *   frame_stats  per-flip frame-time statistics (frametime, lows, percentiles)
 *   sys_stats    1 Hz system / game / power values
 */
#pragma once

#include <onion/system_tmp.h>

#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ONION_SYSTEM_TMP_FRAME_STATS ONION_SYSTEM_TMP_ROOT "/frame_stats"
#define ONION_SYSTEM_TMP_SYS_STATS ONION_SYSTEM_TMP_ROOT "/sys_stats"

#define ONION_FRAME_STATS_MAGIC 0x4F465254u /* 'OFRT' */
#define ONION_FRAME_STATS_BYTES 128
#define ONION_FRAME_STATS_STALE_NS 2000000000ull /* 2 s */

/* 'OSY2': 320 bytes since the DRAWS / PRIMS / GPU TIME fields (12-06). A
 * reader built for the 256-byte 'OSYS' record refuses this one. */
#define ONION_SYS_STATS_MAGIC 0x4F535932u /* 'OSY2' */
#define ONION_SYS_STATS_BYTES 320
#define ONION_SYS_STATS_STALE_NS 4000000000ull /* 4 s */

struct OnionFrameStats {
  uint32_t magic;
  uint32_t seq;
  uint8_t valid;
  uint8_t pad0[3];
  uint32_t samples; /* frame intervals in the statistics window */
  uint64_t unix_ns;
  float ft_ms;      /* mean frame time over the last ~0.5 s */
  float fps_max;    /* fastest 0.5 s window since the title started */
  float low1_fps;   /* 1 % low over the window */
  float low01_fps;  /* 0.1 % low over the window */
  float p50_ms;
  float p95_ms;
  float p99_ms;
  uint32_t stutter; /* frames > 2x median since the title started */
  char title_id[16];
  uint8_t reserved[56];
};

/* OnionSysStats.valid_bits */
enum OnionSysStatsBit {
  ONION_SYS_PWR = 1u << 0,
  ONION_SYS_PTIME = 1u << 1,
  ONION_SYS_BOOTS = 1u << 2,
  ONION_SYS_PWRCAUSE = 1u << 3,
  ONION_SYS_GAME_PROC = 1u << 4, /* game_rss_bytes / game_threads */
  ONION_SYS_PROC_COUNT = 1u << 5,
  ONION_SYS_NET = 1u << 6,
  ONION_SYS_RES = 1u << 7,
  ONION_SYS_RES_HZ = 1u << 8,
  ONION_SYS_FW = 1u << 9,
  ONION_SYS_SDK = 1u << 10,
  ONION_SYS_APPVER = 1u << 11,
  ONION_SYS_MODEL = 1u << 12,
  ONION_SYS_MODEL_NAME = 1u << 13,
  ONION_SYS_UPTIME = 1u << 14,
  ONION_SYS_KSTUFF = 1u << 15,
  ONION_SYS_USER = 1u << 16,
  ONION_SYS_RENDER = 1u << 17, /* render_w / render_h (internal 3D res) */
  ONION_SYS_THREAD_CPU = 1u << 18, /* thr_* (per-thread CPU time of the title) */
  ONION_SYS_DRAWS = 1u << 19,      /* draw_* (draw calls per frame) */
  ONION_SYS_FG = 1u << 20,         /* fg_* (frame-generation status file) */
  ONION_SYS_SENSORS = 1u << 21,    /* apu_w / gpu_mhz / sens_* (FG tool's sensor line) */
  ONION_SYS_GPU_MS = 1u << 22,     /* gpu_ms_x100 / gpu_fg_ms_x100 / gpu_bound_pct */
  ONION_SYS_PRIMS = 1u << 23,      /* prim_count / prim_apx_pct */
};

#define ONION_SYS_THR_TOP 3
#define ONION_SYS_THR_NAME 16

struct OnionSysStats {
  uint32_t magic;
  uint32_t seq;
  uint32_t valid_bits;
  int32_t game_pid;
  uint64_t unix_ns;
  float pwr_w;             /* sceKernelGetSocPowerConsumption, PHU heuristic */
  uint32_t power_hours;    /* sceKernelIccGetPowerOperatingTime / 3600 */
  uint32_t boots;          /* sceKernelIccGetPowerNumberOfBootShutdown */
  uint32_t pwr_cause;      /* sceKernelIccGetPowerUpCause, raw */
  uint64_t game_rss_bytes;
  uint32_t game_threads;
  uint32_t proc_count;
  float net_rx_kbs;        /* all non-loopback AF_LINK interfaces, KiB/s */
  float net_tx_kbs;
  uint16_t out_w;          /* video-out mode (sceVideoOutGetResolutionStatus) */
  uint16_t out_h;
  float out_hz;
  uint32_t fw_version;     /* Prospero SW version: 0xMMmm.... */
  uint32_t game_sdk;       /* game SDK version: 0xMMmm.... */
  uint32_t model_shape;    /* sceKernelGetBasicProductShape, raw */
  int32_t user_id;         /* foreground user */
  uint64_t uptime_s;
  uint8_t kstuff;          /* 1 loaded, 0 not loaded */
  uint8_t pad2[7];
  char title_id[16];
  char app_ver[16];
  char model_name[16];
  uint16_t render_w;       /* internal 3D render mode, before upscale (PM4 vote) */
  uint16_t render_h;
  /* Title threads by CPU time over the last ~1 s (onion/thread_cpu.hpp):
   * busy time only, waits not counted. Share of one core in basis points
   * (10000 = one core fully busy); x frame time = CPU ms per frame. */
  uint16_t thr_util_bp[ONION_SYS_THR_TOP]; /* busiest first */
  uint16_t thr_count;                      /* threads measured */
  uint32_t thr_total_milli;                /* all title threads, cores x 1000 */
  char thr_name[ONION_SYS_THR_TOP][ONION_SYS_THR_NAME]; /* NUL-terminated */
  /* Draw calls per frame: since 12-06 from draws= / dapx= of the FG tool's
   * status line (draw_state 0x80, onion::fg_status::kDrawStateFgTool); the
   * older onion_drawstat plugin route (low byte of its ONION_DRAWSTAT_* state)
   * is off at build time. */
  uint32_t draw_calls;    /* draw packets per frame */
  uint16_t draw_submits;  /* command buffers per frame (0 from the FG tool) */
  uint8_t draw_multi_pct; /* share whose real count lives in GPU memory */
  uint8_t draw_state;
  /* Frame-generation status, from the line the FG tool writes to
   * /data/ps5-fg-status.txt (onion/fg_status.hpp). 0 = unknown throughout,
   * except fg_gens (0xFF). */
  uint8_t fg_on;          /* 1 frame generation on, 0 off */
  uint8_t fg_eng;         /* onion::fg_status::Engine */
  uint8_t fg_gens;        /* generated frames per real frame */
  uint8_t fg_ups;         /* onion::fg_status::Upscaler */
  uint16_t fg_base_x100;  /* game frame rate x100 */
  uint16_t fg_out_x100;   /* frame rate on screen x100 */
  uint16_t fg_hz_x100;    /* display refresh x100 */
  uint16_t fg_rin_w;      /* render size before upscaling */
  uint16_t fg_rin_h;
  uint16_t fg_rout_w;     /* size after upscaling */
  uint16_t fg_rout_h;
  uint16_t fg_real_x100;  /* real frames/s x100, measured (0 = not sent) */
  uint16_t fg_total_x100; /* frames shown/s x100, measured (0 = not sent) */
  /* The FG tool's sensor line (/data/ps5-framegen-logs/ps5-fg-sensors.txt).
   * 0 = not read. */
  uint16_t apu_w;         /* APU power, W */
  uint16_t gpu_mhz;       /* GPU clock, MHz */
  /* The rest of the sensor line, for CPU TEMP / GPU TEMP / CPU / FAN when
   * ShellUI's own reading fails. 0xFF = not read. */
  uint8_t sens_cpu_c;     /* CPU temperature, C */
  uint8_t sens_gpu_c;     /* SoC (GPU) temperature, C */
  uint8_t sens_cpu_pct;   /* CPU use over all cores, % */
  uint8_t sens_fan_pct;   /* fan duty, % */
  /* More of the status line. 0xFF = the writer did not say. */
  uint8_t fg_hdr;         /* 0 SDR 8-bit, 1 HDR 10-bit */
  uint8_t fg_ul;          /* resolution change: 0 none, 1 applying, 2 not applied */
  /* PRIMS / GPU TIME, from prims= papx= gpu= gb= gfg= of the status line
   * (stat-unit design, onionhen-mod/THIET-KE-STAT-UNIT-GTAVI.md 6.2). */
  uint32_t prim_count;     /* primitives sent per frame, 0 = unknown */
  uint16_t gpu_ms_x100;    /* GPU time per frame, ms x100, 0 = unknown */
  uint16_t gpu_fg_ms_x100; /* of which the FG block, ms x100, 0 = unknown */
  uint8_t gpu_bound_pct;   /* frames the GPU held back, %, 0xFF = unknown */
  uint8_t prim_apx_pct;    /* draws whose primitives were guessed, %, 0xFF */
  /* ups= as sent, upper case, when it is none of onion::fg_status::Upscaler
   * (shown as is rather than hiding UPS); NUL-terminated, "" otherwise. */
  char fg_ups_raw[8];
  uint8_t reserved2[46];
};

static inline uint64_t onion_stats_realtime_ns(void) {
  struct timespec ts;
  if (clock_gettime(CLOCK_REALTIME, &ts) != 0)
    return 0;
  return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

/* Generic seqlock copy: the record starts with {magic, seq}. */
static inline int onion_stats_seqlock_load(const volatile void *src, void *dst,
                                           size_t bytes) {
  if (!src || !dst)
    return -1;
  const volatile uint32_t *seq = (const volatile uint32_t *)src + 1;
  for (int i = 0; i < 8; ++i) {
    const uint32_t s1 = __atomic_load_n(seq, __ATOMIC_ACQUIRE);
    if (s1 & 1u)
      continue;
    memcpy(dst, (const void *)src, bytes);
    const uint32_t s2 = __atomic_load_n(seq, __ATOMIC_ACQUIRE);
    if (s1 == s2 && (s2 & 1u) == 0)
      return 0;
  }
  return -1;
}

static inline void *onion_stats_map_ro(const char *path, size_t bytes) {
  const int fd = open(path, O_RDONLY);
  if (fd < 0)
    return MAP_FAILED;
  void *p = mmap(NULL, bytes, PROT_READ, MAP_SHARED, fd, 0);
  close(fd);
  return p;
}

/* Returns 0 with a fresh, valid record in *out; -1 otherwise. */
static inline int onion_frame_stats_read(struct OnionFrameStats *out) {
  static void *map;
  if (!out)
    return -1;
  memset(out, 0, sizeof(*out));
  if (map == NULL || map == MAP_FAILED) {
    map = onion_stats_map_ro(ONION_SYSTEM_TMP_FRAME_STATS,
                             ONION_FRAME_STATS_BYTES);
    if (map == MAP_FAILED) {
      map = NULL;
      return -1;
    }
  }
  struct OnionFrameStats local;
  if (onion_stats_seqlock_load(map, &local, sizeof(local)) != 0)
    return -1;
  if (local.magic != ONION_FRAME_STATS_MAGIC || !local.valid)
    return -1;
  const uint64_t now = onion_stats_realtime_ns();
  if (local.unix_ns == 0 || now < local.unix_ns ||
      now - local.unix_ns > ONION_FRAME_STATS_STALE_NS)
    return -1;
  *out = local;
  return 0;
}

static inline int onion_sys_stats_read(struct OnionSysStats *out) {
  static void *map;
  if (!out)
    return -1;
  memset(out, 0, sizeof(*out));
  if (map == NULL || map == MAP_FAILED) {
    map = onion_stats_map_ro(ONION_SYSTEM_TMP_SYS_STATS, ONION_SYS_STATS_BYTES);
    if (map == MAP_FAILED) {
      map = NULL;
      return -1;
    }
  }
  struct OnionSysStats local;
  if (onion_stats_seqlock_load(map, &local, sizeof(local)) != 0)
    return -1;
  if (local.magic != ONION_SYS_STATS_MAGIC || local.valid_bits == 0)
    return -1;
  const uint64_t now = onion_stats_realtime_ns();
  if (local.unix_ns == 0 || now < local.unix_ns ||
      now - local.unix_ns > ONION_SYS_STATS_STALE_NS)
    return -1;
  *out = local;
  return 0;
}

#ifdef __cplusplus
}
#endif

#ifdef __cplusplus
static_assert(sizeof(OnionFrameStats) == ONION_FRAME_STATS_BYTES,
              "OnionFrameStats must stay 128 bytes");
static_assert(offsetof(OnionFrameStats, unix_ns) == 16,
              "unix_ns must be 8-byte aligned");
static_assert(sizeof(OnionSysStats) == ONION_SYS_STATS_BYTES,
              "OnionSysStats must stay 320 bytes");
static_assert(offsetof(OnionSysStats, prim_count) == 256,
              "the 12-06 fields start where the 256-byte record ended");
static_assert(offsetof(OnionSysStats, game_rss_bytes) % 8 == 0,
              "game_rss_bytes must be 8-byte aligned");
static_assert(offsetof(OnionSysStats, uptime_s) % 8 == 0,
              "uptime_s must be 8-byte aligned");
static_assert(offsetof(OnionSysStats, fg_base_x100) % 2 == 0,
              "fg_* rates must be 2-byte aligned");
#endif

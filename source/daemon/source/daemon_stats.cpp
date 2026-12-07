/* Copyright (C) 2026 OnionHEN Mod contributors — GPL-3.0-or-later.
 *
 * OnionHEN Mod overlay statistics.
 *
 *   frame_stats_thread  polls the /dev/dce flip counter every ~2 ms while a
 *                       PS5 title runs and a frame-stat field is shown, and
 *                       publishes frame time, lows and percentiles.
 *   sys_stats_thread    1 Hz system / game / power values for the overlay.
 *
 * Both publish seqlock records under /system_tmp/onionhen (onion/overlay_stats.h)
 * and stay idle while no visible overlay field needs them. The data sources
 * follow PHU Games Tools by ArkSama (https://github.com/ArkSama).
 */
#include "daemon_ops.hpp"
#include "daemon_render_res.hpp"
#include "daemon_draw_scan.hpp"
#include "daemon_draw_stat.hpp"
#include "daemon_fg_status.hpp"
#include "daemon_thread_cpu.hpp"
#include "globalconf.hpp"

#include <onion/fg_status.hpp>
#include <onion/fps_dce.hpp>
#include <onion/fps_formula.hpp>
#include <onion/frame_stats.hpp>
#include <onion/log.h>
#include <onion/overlay_fields.hpp>
#include <onion/overlay_stats.h>
#include <onion/proc_query.h>
#include <onion/ready.h>
#include <onion/settings.hpp>

/* The DRAWS field's first route, the onion_drawstat plugin loaded into the
 * title, is off: the console's module loader refuses the plugin (0x8002000d,
 * 12-04), every try is a ptrace into the game, and it hooks the same GOT slot
 * the FSR4 module holds. DRAWS now comes from the FG tool's status line. */
/* OnionHEN Mod: DRAWS counted by the daemon itself from the title's command
 * stream (daemon_draw_scan.cpp). OFF: the PS5 rebooted twice on 12-07 with it
 * running (20261207e), once with no other tool doing anything. Its walks made
 * ~10,000 kernel_copyout calls a second, and the SDK's kernel R/W primitive
 * (one master/victim socket pair and pipe per process) takes no lock, so any
 * other thread using it at the same moment can steer a kernel read or write
 * to the wrong address. Until that is serialised and proven on long runs,
 * DRAWS comes from the FG tool's draws= again (GTA VI only). */
#ifndef ONION_DRAW_SCAN
#define ONION_DRAW_SCAN 0
#endif

#ifndef ONION_DRAWSTAT_ROUTE
#define ONION_DRAWSTAT_ROUTE 0
#endif
#include <ps5/kernel.h>

#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <string>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/user.h>
#include <unistd.h>
#include <vector>

extern "C" {
int sceKernelLoadStartModule(const char *name, size_t argc, const void *argv,
                             uint32_t flags, void *unknown, int *result);
uint64_t sceKernelGetProcessTimeCounterFrequency(void);
int sceKernelGetSocPowerConsumption(uint64_t *out);
int sceKernelIccGetPowerOperatingTime(uint64_t *seconds);
int sceKernelIccGetPowerNumberOfBootShutdown(uint32_t *count);
int sceKernelIccGetPowerUpCause(uint32_t *cause);
int sceKernelGetBasicProductShape(uint32_t *shape);
int sceKernelGetHwModelName(char *out);
int sceUserServiceGetForegroundUser(int *user_id);

struct OnionKernelSwVersion {
  uint64_t size;
  char version_str[0x1C];
  uint32_t version;
  uint64_t pad;
};
int sceKernelGetProsperoSystemSwVersion(OnionKernelSwVersion *version);
}

namespace {

namespace of = onion::overlay_fields;

constexpr uint64_t kNsPerMs = 1000000ull;
constexpr uint64_t kNsPerSec = 1000000000ull;
/* PS5 kernel pages are 16 KiB; PHU converts ki_rssize with the same size. */
constexpr uint64_t kKernelPageBytes = 16384;

uint64_t monotonic_ns() {
  struct timespec ts {};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<uint64_t>(ts.tv_sec) * kNsPerSec +
         static_cast<uint64_t>(ts.tv_nsec);
}

uint64_t active_fields(const onion::Settings &cfg) {
  if (!cfg.overlay_enabled)
    return 0;
  return of::active_mask(cfg.overlay_layout, cfg.overlay_bar_fields,
                         cfg.overlay_detail_fields);
}

/* ---- seqlock publisher -------------------------------------------------- */

template <typename Record> class Publisher {
public:
  Publisher(const char *path, uint32_t magic) : path_(path), magic_(magic) {}

  void publish(const Record &rec) {
    if (!open())
      return;
    const uint32_t seq = map_->seq;
    __atomic_store_n(&map_->seq, seq + 1u, __ATOMIC_RELEASE);
    Record tmp = rec;
    tmp.magic = magic_;
    tmp.seq = seq + 1u; /* stays odd until the final store */
    std::memcpy(static_cast<void *>(map_), &tmp, sizeof(tmp));
    __atomic_store_n(&map_->seq, seq + 2u, __ATOMIC_RELEASE);
  }

  void publish_invalid() {
    Record rec {};
    rec.unix_ns = onion_stats_realtime_ns();
    publish(rec);
  }

private:
  bool open() {
    if (map_)
      return true;
    if (failed_)
      return false;
    const int fd = ::open(path_, O_RDWR | O_CREAT, 0644);
    if (fd < 0 || ftruncate(fd, sizeof(Record)) != 0) {
      LOG_ERROR("overlay-stats: open %s failed: %s", path_,
                std::strerror(errno));
      if (fd >= 0)
        ::close(fd);
      failed_ = true;
      return false;
    }
    void *p = mmap(nullptr, sizeof(Record), PROT_READ | PROT_WRITE, MAP_SHARED,
                   fd, 0);
    ::close(fd);
    if (p == MAP_FAILED) {
      LOG_ERROR("overlay-stats: mmap %s failed: %s", path_,
                std::strerror(errno));
      failed_ = true;
      return false;
    }
    map_ = static_cast<Record *>(p);
    std::memset(static_cast<void *>(map_), 0, sizeof(Record));
    map_->magic = magic_;
    return true;
  }

  const char *path_;
  uint32_t magic_;
  Record *map_ = nullptr;
  bool failed_ = false;
};

/* ---- sys stats sources -------------------------------------------------- */

/* The PS5 kernel's kinfo_proc is larger than the SDK struct, so a fixed-size
 * buffer fails with ENOMEM (12-02 log: THREADS/RSS always empty). Size the
 * buffer from the kernel first, as onion_proc_generation does, and keep the
 * SDK-sized prefix. */
bool read_kinfo_pid(pid_t pid, struct kinfo_proc *out) {
  static bool logged = false;
  int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, static_cast<int>(pid)};
  std::memset(out, 0, sizeof(*out));
  size_t need = 0;
  if (sysctl(mib, 4, nullptr, &need, nullptr, 0) != 0 || need < sizeof(int)) {
    if (!logged) {
      logged = true;
      LOG_INFO("overlay-stats: kinfo size query failed pid=%d errno=%d need=%zu",
               static_cast<int>(pid), errno, need);
    }
    return false;
  }
  std::vector<uint8_t> buf(need + 1024);
  size_t len = buf.size();
  if (sysctl(mib, 4, buf.data(), &len, nullptr, 0) != 0 || len < sizeof(int)) {
    if (!logged) {
      logged = true;
      LOG_INFO("overlay-stats: kinfo read failed pid=%d errno=%d need=%zu",
               static_cast<int>(pid), errno, need);
    }
    return false;
  }
  std::memcpy(out, buf.data(), len < sizeof(*out) ? len : sizeof(*out));
  if (!logged) {
    logged = true;
    LOG_INFO("overlay-stats: kinfo pid=%d len=%zu sdk=%zu structsize=%d "
             "ki_pid=%d threads=%d rss_pages=%ld",
             static_cast<int>(pid), len, sizeof(*out), out->ki_structsize,
             static_cast<int>(out->ki_pid), static_cast<int>(out->ki_numthreads),
             static_cast<long>(out->ki_rssize));
  }
  return out->ki_pid == pid;
}

bool count_processes(uint32_t *out) {
  int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0};
  size_t len = 0;
  if (sysctl(mib, 3, nullptr, &len, nullptr, 0) != 0 || len == 0)
    return false;
  len += len / 4;
  std::vector<char> buf(len);
  if (sysctl(mib, 3, buf.data(), &len, nullptr, 0) != 0)
    return false;
  uint32_t n = 0;
  size_t off = 0;
  while (off + sizeof(int) <= len) {
    int structsize = 0;
    std::memcpy(&structsize, buf.data() + off, sizeof(int));
    if (structsize <= 0)
      break;
    ++n;
    off += static_cast<size_t>(structsize);
  }
  *out = n;
  return n > 0;
}

/** Game SDK version, as PHU reads it: sysctl {1, 14, 0x24 | 0x44, pid}. */
bool read_game_sdk(pid_t pid, uint32_t *out) {
  auto plausible = [](uint32_t v) {
    return v >= 0x01000000u && v <= 0x0B000000u;
  };
  for (int sub : {0x24, 0x44}) {
    int mib[4] = {CTL_KERN, KERN_PROC, sub, static_cast<int>(pid)};
    uint32_t buf[2] = {};
    size_t len = sizeof(buf);
    if (sysctl(mib, 4, buf, &len, nullptr, 0) != 0)
      continue;
    const uint32_t v = (sub == 0x24) ? buf[0] : buf[1];
    if ((sub == 0x24 ? len >= 4 : len >= 8) && plausible(v)) {
      *out = v;
      return true;
    }
  }
  return false;
}

bool read_uptime(uint64_t *out) {
  struct timeval boot {};
  size_t len = sizeof(boot);
  if (sysctlbyname("kern.boottime", &boot, &len, nullptr, 0) != 0 ||
      boot.tv_sec <= 0)
    return false;
  const time_t now = time(nullptr);
  if (now <= boot.tv_sec)
    return false;
  *out = static_cast<uint64_t>(now - boot.tv_sec);
  return true;
}

/** Sum of the octet counters of every non-loopback link (PHU's method). */
bool read_net_octets(uint64_t *rx, uint64_t *tx) {
  struct ifaddrs *list = nullptr;
  if (getifaddrs(&list) != 0 || !list)
    return false;
  uint64_t r = 0, t = 0;
  bool any = false;
  for (struct ifaddrs *it = list; it; it = it->ifa_next) {
    if (!it->ifa_addr || it->ifa_addr->sa_family != AF_LINK || !it->ifa_data)
      continue;
    if (it->ifa_flags & IFF_LOOPBACK)
      continue;
    const struct if_data *d = static_cast<const struct if_data *>(it->ifa_data);
    r += d->ifi_ibytes;
    t += d->ifi_obytes;
    any = true;
  }
  freeifaddrs(list);
  *rx = r;
  *tx = t;
  return any;
}

/**
 * SoC power in watts. Like PHU, the unit and the element are unknown: take
 * the first of the 16 u64 values that falls in a plausible mW, W or uW range.
 * The raw buffer is logged once so the layout can be refined from a log.
 */
bool read_soc_power_w(float *out) {
  static bool dumped = false;
  uint64_t buf[16] = {};
  if (sceKernelGetSocPowerConsumption(buf) != 0)
    return false;
  if (!dumped) {
    dumped = true;
    for (int i = 0; i < 16; ++i)
      LOG_INFO("overlay-stats: soc_power[%2d] = %llu (0x%llx)", i,
               static_cast<unsigned long long>(buf[i]),
               static_cast<unsigned long long>(buf[i]));
  }
  for (uint64_t v : buf) {
    if (v >= 1000 && v <= 500000) {
      *out = static_cast<float>(v) / 1000.f;
      return true;
    }
    if (v >= 1 && v <= 500) {
      *out = static_cast<float>(v);
      return true;
    }
    if (v >= 1000000 && v <= 500000000) {
      *out = static_cast<float>(v) / 1000000.f;
      return true;
    }
  }
  return false;
}

/**
 * APU W read here, from this payload process, as the FG tool's payload reads
 * it (onion::fg_status::soc_power_w). Its own sensor line stops when its
 * sampling loop ends and exists only while its overlay switch is on; this
 * reading needs neither. 0 = not read.
 *
 * GPU MHz is NOT read here (12-07): looking up sceKernelGetSocClock from this
 * worker thread (20261206c/e) ran during the toolbox injection and the
 * toolbox never came up when OnionHEN was loaded with a game running. GPU MHz
 * comes from the FG tool's sensor line only, as before 20261206c.
 */
uint16_t read_apu_power_w() {
  static bool logged = false;
  uint16_t apu_w = 0;
  uint64_t buf[16] = {};
  const int rc_pw = sceKernelGetSocPowerConsumption(buf);
  if (rc_pw == 0) {
    uint32_t raw[32];
    std::memcpy(raw, buf, sizeof(raw));
    apu_w = static_cast<uint16_t>(onion::fg_status::soc_power_w(raw, 32));
  }
  if (!logged) {
    logged = true;
    LOG_INFO("overlay-stats: own APU power: rc %#x -> %uW",
             static_cast<unsigned>(rc_pw), static_cast<unsigned>(apu_w));
  }
  return apu_w;
}

/**
 * Video-out mode through a short-lived handle of our own, the same call
 * sequence as PHU: sceVideoOutOpen(0xFF, main, 0, NULL), GetResolutionStatus,
 * Close. libSceVideoOut is loaded only when the RES field is first shown.
 */
bool read_video_out(uint16_t *w, uint16_t *h, float *hz, bool *have_hz) {
  using OpenFn = int (*)(int, int, int, const void *);
  using StatusFn = int (*)(int, void *);
  using CloseFn = int (*)(int);
  static bool tried = false;
  static OpenFn open_fn = nullptr;
  static StatusFn status_fn = nullptr;
  static CloseFn close_fn = nullptr;
  if (!tried) {
    tried = true;
    const int module = sceKernelLoadStartModule(
        "/system/common/lib/libSceVideoOut.sprx", 0, nullptr, 0, nullptr,
        nullptr);
    if (module < 0) {
      LOG_WARN("overlay-stats: libSceVideoOut load failed: 0x%x",
               static_cast<unsigned>(module));
      return false;
    }
    const uint32_t h_mod = static_cast<uint32_t>(module);
    open_fn = reinterpret_cast<OpenFn>(
        kernel_dynlib_dlsym(-1, h_mod, "sceVideoOutOpen"));
    status_fn = reinterpret_cast<StatusFn>(
        kernel_dynlib_dlsym(-1, h_mod, "sceVideoOutGetResolutionStatus"));
    close_fn = reinterpret_cast<CloseFn>(
        kernel_dynlib_dlsym(-1, h_mod, "sceVideoOutClose"));
    if (!open_fn || !status_fn || !close_fn)
      LOG_WARN("overlay-stats: sceVideoOut entry points not resolved");
  }
  if (!open_fn || !status_fn || !close_fn)
    return false;

  /* Each distinct failure is logged once, so the log says which step fails
   * (e.g. the open while a game holds the main port) without spamming. */
  static int64_t logged_fail = 0;
  auto log_fail = [](const char *what, int64_t code) {
    if (code == logged_fail)
      return;
    logged_fail = code;
    LOG_WARN("overlay-stats: video-out %s failed: 0x%llx", what,
             static_cast<unsigned long long>(code));
  };

  const int handle = open_fn(0xFF, 0, 0, nullptr);
  if (handle < 0) {
    log_fail("open", static_cast<int64_t>(static_cast<uint32_t>(handle)));
    return false;
  }
  /* PS4 SDK layout: {fullW, fullH, paneW, paneH, u64 refreshRate, ...};
   * oversized and zeroed so a larger PS5 struct cannot overrun. */
  alignas(8) uint8_t st[0x80] = {};
  const int rc = status_fn(handle, st);
  close_fn(handle);
  if (rc != 0) {
    log_fail("status", static_cast<int64_t>(static_cast<uint32_t>(rc)) |
                           (int64_t{1} << 40));
    return false;
  }
  uint32_t full_w = 0, full_h = 0, pane_w = 0, pane_h = 0;
  uint64_t rate = 0;
  std::memcpy(&full_w, st + 0, 4);
  std::memcpy(&full_h, st + 4, 4);
  std::memcpy(&pane_w, st + 8, 4);
  std::memcpy(&pane_h, st + 12, 4);
  std::memcpy(&rate, st + 16, 8);
  static bool logged_ok = false;
  if (!logged_ok) {
    logged_ok = true;
    LOG_INFO("overlay-stats: video-out status full=%ux%u pane=%ux%u rate=%llu",
             full_w, full_h, pane_w, pane_h,
             static_cast<unsigned long long>(rate));
  }
  if (full_w == 0 || full_h == 0 || full_w > 8192 || full_h > 8192) {
    log_fail("size check", (int64_t{2} << 40) | full_w);
    return false;
  }
  *w = static_cast<uint16_t>(full_w);
  *h = static_cast<uint16_t>(full_h);
  /* Only trust the refresh enum when the pane fields look like the PS4
   * layout; otherwise show WxH alone. */
  *have_hz = false;
  if (pane_w > 0 && pane_w <= full_w && pane_h > 0 && pane_h <= full_h) {
    switch (rate) {
    case 1: *hz = 24.f; *have_hz = true; break;
    case 2: *hz = 50.f; *have_hz = true; break;
    case 3: *hz = 60.f; *have_hz = true; break;
    case 6: *hz = 30.f; *have_hz = true; break;
    case 35: *hz = 120.f; *have_hz = true; break;
    default: break;
    }
  }
  return true;
}

/** Reads one string value ("key" : "value") from a small JSON file. */
bool json_string_value(const char *path, const char *key, char *out,
                       size_t out_sz) {
  struct stat st {};
  if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
      st.st_size > 256 * 1024)
    return false;
  const int fd = ::open(path, O_RDONLY);
  if (fd < 0)
    return false;
  std::string buf(static_cast<size_t>(st.st_size), '\0');
  const ssize_t got = read(fd, buf.data(), buf.size());
  ::close(fd);
  if (got <= 0)
    return false;
  buf.resize(static_cast<size_t>(got));
  const std::string needle = std::string("\"") + key + "\"";
  size_t pos = buf.find(needle);
  if (pos == std::string::npos)
    return false;
  pos = buf.find(':', pos + needle.size());
  if (pos == std::string::npos)
    return false;
  pos = buf.find('"', pos + 1);
  if (pos == std::string::npos)
    return false;
  const size_t end = buf.find('"', pos + 1);
  if (end == std::string::npos || end - pos - 1 >= out_sz)
    return false;
  std::memcpy(out, buf.data() + pos + 1, end - pos - 1);
  out[end - pos - 1] = '\0';
  return out[0] != '\0';
}

bool read_app_version(const std::string &tid, char *out, size_t out_sz) {
  static const char *kPaths[] = {
      "/system_data/priv/appmeta/%s/param.json",
      "/system_data/priv/appmeta/external/%s/param.json",
      "/user/appmeta/%s/param.json",
  };
  for (const char *fmt : kPaths) {
    char path[160];
    std::snprintf(path, sizeof(path), fmt, tid.c_str());
    if (json_string_value(path, "contentVersion", out, out_sz))
      return true;
  }
  return false;
}

/* Values that never change while the daemon runs. */
struct StaticInfo {
  bool loaded = false;
  uint32_t fw = 0;
  uint32_t shape = 0;
  char model_name[16] = {};
  bool have_fw = false;
  bool have_shape = false;
  bool have_model_name = false;
};

void load_static_info(StaticInfo *info) {
  if (info->loaded)
    return;
  info->loaded = true;
  OnionKernelSwVersion ver {};
  ver.size = sizeof(ver);
  if (sceKernelGetProsperoSystemSwVersion(&ver) == 0 && ver.version != 0) {
    info->fw = ver.version;
    info->have_fw = true;
  }
  uint32_t shape = 0;
  if (sceKernelGetBasicProductShape(&shape) == 0 && shape != 0xFF) {
    info->shape = shape;
    info->have_shape = true;
  }
  char name[256] = {};
  if (sceKernelGetHwModelName(name) == 0 && name[0]) {
    std::snprintf(info->model_name, sizeof(info->model_name), "%s", name);
    info->have_model_name = true;
  }
  LOG_INFO("overlay-stats: fw=0x%08x shape=%d model=%s",
           static_cast<unsigned>(info->fw),
           info->have_shape ? static_cast<int>(info->shape) : -1,
           info->have_model_name ? info->model_name : "?");
}

/* Per-title cache: values read once per game launch. */
struct TitleInfo {
  std::string tid;
  pid_t pid = -1;
  char app_ver[16] = {};
  uint32_t sdk = 0;
  bool have_ver = false;
  bool have_sdk = false;
};

/*
 * Video-out mode. It is a system setting, not a per-title value, so the last
 * good read is kept for the whole daemon life. sceVideoOutOpen from the daemon
 * can fail while a game holds the main port (12-02 log: read at title start
 * gave 3840x2160, a read 33 s into the game failed and the old per-title cache
 * then never retried). So: read at worker start and refresh slowly with no
 * game running; with a game running, only retry while the mode is unknown.
 */
struct VideoOutCache {
  bool valid = false;
  bool have_hz = false;
  uint16_t w = 0;
  uint16_t h = 0;
  float hz = 0.f;
  uint64_t next_try_ns = 0;
};

constexpr uint64_t kVideoOutRefreshNs = 30ull * 1000000000ull;
constexpr uint64_t kVideoOutRetryNs = 5ull * 1000000000ull;

void refresh_video_out(VideoOutCache *vo, bool title_running, bool wanted) {
  const uint64_t now = monotonic_ns();
  if (now < vo->next_try_ns)
    return;
  /* Leave a running game alone once the mode is known, and while nothing
   * shows the mode. */
  if (title_running && (vo->valid || !wanted)) {
    vo->next_try_ns = now + kVideoOutRetryNs;
    return;
  }
  uint16_t w = 0, h = 0;
  float hz = 0.f;
  bool have_hz = false;
  if (read_video_out(&w, &h, &hz, &have_hz)) {
    vo->valid = true;
    vo->w = w;
    vo->h = h;
    vo->hz = hz;
    vo->have_hz = have_hz;
    vo->next_try_ns = now + kVideoOutRefreshNs;
  } else {
    vo->next_try_ns = now + (vo->valid ? kVideoOutRefreshNs : kVideoOutRetryNs);
  }
}

/* ---- flip time base ----------------------------------------------------- */

/**
 * PHU times frames with the u64 at DCE out+0x20 (process-time-counter ticks).
 * The meaning is inferred, so check it before trusting it: during the first
 * flips the timestamp must advance whenever the counter does, with a sane
 * interval; otherwise fall back to the poll time.
 */
class FlipClock {
public:
  enum class Mode { Probing, FlipTs, PollTime };

  void reset() {
    mode_ = Mode::Probing;
    have_prev_ = false;
    good_ = 0;
    bad_ = 0;
    seen_ = 0;
  }

  Mode mode() const { return mode_; }

  /** Returns false while probing; otherwise the time to feed FrameStats. */
  bool time_ns(uint64_t poll_ns, uint64_t count, uint64_t ts, uint64_t *out) {
    if (mode_ == Mode::Probing) {
      if (have_prev_ && count != prev_count_) {
        /*
         * A timestamp that stays put while the counter moves is not a flip
         * time. A long interval is only a stall (loading, suspend), so it
         * neither confirms nor rejects the timestamp.
         */
        const bool advanced = ts > prev_ts_;
        const double dt_ms =
            advanced ? ticks_to_ms(ts - prev_ts_) /
                           static_cast<double>(count - prev_count_)
                     : 0.0;
        ++seen_;
        if (!advanced || dt_ms < 1.0) {
          if (++bad_ >= 3)
            mode_ = Mode::PollTime;
        } else if (dt_ms <= 250.0 && ++good_ >= 16) {
          mode_ = Mode::FlipTs;
        }
        if (mode_ == Mode::Probing && seen_ >= 256)
          mode_ = Mode::PollTime;
        if (mode_ != Mode::Probing)
          LOG_INFO("overlay-stats: frame time base = %s",
                   mode_ == Mode::FlipTs ? "dce flip timestamp" : "poll time");
      }
      if (!have_prev_ || count != prev_count_) {
        prev_count_ = count;
        prev_ts_ = ts;
        have_prev_ = true;
      }
      return false;
    }
    if (mode_ == Mode::FlipTs) {
      *out = static_cast<uint64_t>(ticks_to_ms(ts) * 1.0e6);
      return true;
    }
    *out = poll_ns;
    return true;
  }

private:
  static double ticks_to_ms(uint64_t ticks) {
    static uint64_t freq = 0;
    if (freq == 0) {
      freq = sceKernelGetProcessTimeCounterFrequency();
      if (freq == 0)
        freq = kNsPerSec;
    }
    return static_cast<double>(ticks) * 1000.0 / static_cast<double>(freq);
  }

  Mode mode_ = Mode::Probing;
  bool have_prev_ = false;
  uint64_t prev_count_ = 0;
  uint64_t prev_ts_ = 0;
  int good_ = 0;
  int bad_ = 0;
  int seen_ = 0;
};

} // namespace

/* ---- frame stats -------------------------------------------------------- */

void *frame_stats_thread(void *args) noexcept {
  (void)args;
  LOG_INFO("overlay-stats: frame stats worker started");
  Publisher<OnionFrameStats> pub(ONION_SYSTEM_TMP_FRAME_STATS,
                                 ONION_FRAME_STATS_MAGIC);
  pub.publish_invalid();

  onion::fps::DceSource dce;
  onion::fps::FrameStats stats;
  FlipClock clock;
  std::string tid;
  bool active = false;
  uint64_t next_tid_check = 0;
  uint64_t next_publish = 0;

  auto go_idle = [&]() {
    if (active || !tid.empty())
      pub.publish_invalid();
    stats.reset();
    clock.reset();
    tid.clear();
    active = false;
    next_tid_check = 0;
  };

  while (!g_stack_shutting_down.load(std::memory_order_acquire)) {
    const onion::Settings cfg = g_settings.snapshot();
    if (!of::mask_needs_frame_stats(active_fields(cfg)) || dce.unavailable()) {
      go_idle();
      dce.close();
      sleep(1);
      continue;
    }

    const uint64_t now = monotonic_ns();
    if (now >= next_tid_check) {
      std::string running;
      int app_id = 0;
      if (!get_running_app_tid(running, app_id) ||
          !onion::fps::is_ps5_native_title(running.c_str())) {
        go_idle();
        sleep(1);
        continue;
      }
      if (running != tid) {
        stats.reset();
        clock.reset();
        tid = running;
        LOG_INFO("overlay-stats: frame stats target tid=%s", tid.c_str());
      }
      active = true;
      next_tid_check = now + kNsPerSec;
    }

    uint64_t count = 0, flip_ts = 0;
    if (dce.sample(&count, nullptr, &flip_ts)) {
      uint64_t t = 0;
      if (clock.time_ns(monotonic_ns(), count, flip_ts, &t))
        stats.on_poll(t, count);
    }

    if (now >= next_publish) {
      const onion::fps::FrameStats::Summary s = stats.summarize();
      OnionFrameStats rec {};
      rec.valid = s.valid ? 1 : 0;
      rec.samples = s.samples;
      rec.unix_ns = onion_stats_realtime_ns();
      rec.ft_ms = s.ft_ms;
      rec.fps_max = s.fps_max;
      rec.low1_fps = s.low1_fps;
      rec.low01_fps = s.low01_fps;
      rec.p50_ms = s.p50_ms;
      rec.p95_ms = s.p95_ms;
      rec.p99_ms = s.p99_ms;
      rec.stutter = s.stutter;
      std::strncpy(rec.title_id, tid.c_str(), sizeof(rec.title_id) - 1);
      pub.publish(rec);
      next_publish = now + 100 * kNsPerMs;
    }
    usleep(2000);
  }
  pub.publish_invalid();
  return nullptr;
}

/* ---- sys stats ---------------------------------------------------------- */

void *sys_stats_thread(void *args) noexcept {
  (void)args;
  LOG_INFO("overlay-stats: sys stats worker started");
  Publisher<OnionSysStats> pub(ONION_SYSTEM_TMP_SYS_STATS,
                               ONION_SYS_STATS_MAGIC);
  pub.publish_invalid();

  StaticInfo static_info;
  TitleInfo title;
  VideoOutCache vo;
  bool was_active = false;
  uint64_t last_rx = 0, last_tx = 0, last_net_ns = 0;
  /* Calibration log of the process fields (THREADS / RSS / PROC): a few lines
   * per title, a minute apart, so their values can be checked from the log. */
  pid_t proc_log_pid = -1;
  int proc_log_count = 0;
  uint64_t proc_log_next_ns = 0;

  while (!g_stack_shutting_down.load(std::memory_order_acquire)) {
    const onion::Settings cfg = g_settings.snapshot();
    const uint64_t mask = active_fields(cfg);
    if (!of::mask_needs_sys_stats(mask) && !of::mask_needs_sensors(mask)) {
      if (was_active)
        pub.publish_invalid();
      was_active = false;
      last_net_ns = 0;
      sleep(1);
      continue;
    }
    was_active = true;
    load_static_info(&static_info);

    OnionSysStats rec {};
    rec.game_pid = -1;
    uint32_t bits = 0;

    /* Title-bound values. */
    std::string tid;
    int app_id = 0;
    const bool title_running = get_running_app_tid(tid, app_id);
    if (title_running) {
      std::strncpy(rec.title_id, tid.c_str(), sizeof(rec.title_id) - 1);
      if (tid != title.tid) {
        title = TitleInfo{};
        title.tid = tid;
        title.have_ver =
            read_app_version(tid, title.app_ver, sizeof(title.app_ver));
      }
      if (title.pid <= 0 || !onion_proc_is_alive(title.pid)) {
        onion_bigapp_process_t proc {};
        title.pid = onion_resolve_running_bigapp(&proc) == 0 ? proc.pid : -1;
        title.have_sdk = false;
      }
      if (title.pid > 0 && !title.have_sdk)
        title.have_sdk = read_game_sdk(title.pid, &title.sdk);
      if (title.have_ver) {
        std::memcpy(rec.app_ver, title.app_ver, sizeof(rec.app_ver));
        bits |= ONION_SYS_APPVER;
      }
      if (title.have_sdk) {
        rec.game_sdk = title.sdk;
        bits |= ONION_SYS_SDK;
      }
      if (title.pid > 0 &&
          (of::has(mask, of::kRss) || of::has(mask, of::kThreads))) {
        struct kinfo_proc ki {};
        if (read_kinfo_pid(title.pid, &ki)) {
          rec.game_pid = title.pid;
          rec.game_rss_bytes =
              static_cast<uint64_t>(ki.ki_rssize) * kKernelPageBytes;
          rec.game_threads = static_cast<uint32_t>(ki.ki_numthreads);
          bits |= ONION_SYS_GAME_PROC;
        }
      }
    } else if (!title.tid.empty()) {
      title = TitleInfo{};
    }

    /* Video-out mode (system-wide cache, see VideoOutCache). Read even when
     * RES is hidden so the mode is already known if the field is switched on
     * mid-game. RENDER needs the output mode too, for its aspect filter. */
    const bool want_res = of::has(mask, of::kRes);
    const bool want_render = of::has(mask, of::kRender);
    refresh_video_out(&vo, title_running, want_res || want_render);
    if (want_res && vo.valid) {
      rec.out_w = vo.w;
      rec.out_h = vo.h;
      bits |= ONION_SYS_RES;
      if (vo.have_hz) {
        rec.out_hz = vo.hz;
        bits |= ONION_SYS_RES_HZ;
      }
    }

    /* Frame-generation status: a text file the FG tool in the title writes
     * (daemon_fg_status.cpp). Read-only, so it runs whether or not a title is
     * up; the file's own staleness rule hides the fields once it stops. Also
     * read for RENDER, whose first source it is (below). */
    bool fg_fresh = false;
    if ((mask & of::kFgStatusFieldsMask) != 0 || want_render) {
      fg_fresh = onion::daemon::fg_status::probe(
          title_running ? std::string_view(title.tid) : std::string_view(),
          &rec);
      /* DRAWS / PRIMS / GPU TIME too, each only when the line carried it.
       * With ONION_DRAW_SCAN the daemon counts DRAWS itself below. */
      if (fg_fresh)
        bits |= ONION_SYS_FG |
#if ONION_DRAW_SCAN
                (onion::fg_status::rstat_bits(rec) & ~ONION_SYS_DRAWS);
#else
                onion::fg_status::rstat_bits(rec);
#endif
    } else {
      onion::daemon::fg_status::field_off();
    }

    /* Internal 3D render mode: probed live from the GPU context-register
     * shadow while a title runs (daemon_render_res.cpp). The probe keeps
     * running while the FG status file is fresh, so its history is current
     * when the file goes away. */
    if (want_render && title.pid > 0) {
      uint16_t render_w = 0, render_h = 0;
      const uint16_t out_w = vo.valid ? vo.w : 0;
      const uint16_t out_h = vo.valid ? vo.h : 0;
      if (onion::daemon::render_res::probe(title.pid, out_w, out_h, &render_w,
                                           &render_h)) {
        rec.render_w = render_w;
        rec.render_h = render_h;
        bits |= ONION_SYS_RENDER;
      }
    }
    /* The upscaler input size the FG tool reads from the game every frame wins
     * over the context-register vote: it follows a 1080p <-> 1440p switch at
     * once, where the vote holds a smaller size back for 10 s and can catch a
     * 720p pass. The vote stays the fallback (no file, stale, rin unknown). */
    if (want_render && fg_fresh && onion::fg_status::render_from_status(&rec))
      bits |= ONION_SYS_RENDER;

    /* APU W: read here first (read_apu_power_w), the FG tool's sensor line
     * when that fails. GPU MHz comes only from the line. The CPU / GPU temperature, CPU use and fan
     * that ShellUI falls back to come only from the line
     * (daemon_fg_status.cpp); without a fresh line they stay "not read". */
    if (of::mask_needs_sensors(mask)) {
      const bool line = onion::daemon::fg_status::probe_sensors(&rec);
      if (!line) {
        rec.apu_w = rec.gpu_mhz = 0;
        rec.sens_cpu_c = rec.sens_gpu_c = onion::fg_status::kByteUnknown;
        rec.sens_cpu_pct = rec.sens_fan_pct = onion::fg_status::kByteUnknown;
      }
      bool own = false;
      if (of::has(mask, of::kApuW)) {
        const uint16_t w = read_apu_power_w();
        if (w)
          rec.apu_w = w;
        own = w != 0;
      }
      if (line || own)
        bits |= ONION_SYS_SENSORS;
    } else {
      onion::daemon::fg_status::sensors_off();
    }

    /* Per-thread CPU time of the title (daemon_thread_cpu.cpp). */
    if ((of::has(mask, of::kThrCpu) || of::has(mask, of::kGameCpu)) &&
        title_running && title.pid > 0 &&
        onion::daemon::thread_cpu::probe(title.pid, &rec))
      bits |= ONION_SYS_THREAD_CPU;

#if ONION_DRAW_SCAN
    /* Draw calls per frame, counted by the daemon from the title's own
     * command stream (daemon_draw_scan.cpp): read-only, any title, no FG
     * tool. Off by default (top of file). */
    if (of::has(mask, of::kDraws) && title_running && title.pid > 0) {
      /* The FG tool's own draws= of this tick, for the comparison in the
       * draw-scan minute log only. */
      const uint32_t fg_draws =
          (fg_fresh && rec.draw_state == onion::fg_status::kDrawStateFgTool)
              ? rec.draw_calls
              : 0u;
      if (onion::daemon::draw_scan::probe(title.pid, fg_draws, &rec))
        bits |= ONION_SYS_DRAWS;
    } else if (!of::has(mask, of::kDraws)) {
      onion::daemon::draw_scan::field_off();
    }
#endif

#if ONION_DRAWSTAT_ROUTE
    /* Draw calls per frame: counted inside the title by the
     * onion_drawstat plugin, which this call installs and loads on
     * demand (daemon_draw_stat.cpp). Off at build time (top of file). */
    if (of::has(mask, of::kDraws) && title_running && title.pid > 0) {
      /* The title's age decides when the plugin may load (not before the
       * game has finished starting). ki_start sits in the SDK-sized prefix
       * read_kinfo_pid keeps; 0 means unknown and draw_stat falls back. */
      uint64_t age_ns = 0;
      struct kinfo_proc ki {};
      if (read_kinfo_pid(title.pid, &ki) && ki.ki_start.tv_sec > 0) {
        struct timeval tv {};
        (void)gettimeofday(&tv, nullptr);
        const int64_t us =
            (static_cast<int64_t>(tv.tv_sec) - ki.ki_start.tv_sec) * 1000000ll +
            (static_cast<int64_t>(tv.tv_usec) - ki.ki_start.tv_usec);
        if (us > 0)
          age_ns = static_cast<uint64_t>(us) * 1000ull;
      }
      if (onion::daemon::draw_stat::probe(title.pid, title.tid, age_ns, &rec))
        bits |= ONION_SYS_DRAWS;
    } else if (!of::has(mask, of::kDraws)) {
      onion::daemon::draw_stat::field_off();
    }
#endif

    if (of::has(mask, of::kProc) && count_processes(&rec.proc_count))
      bits |= ONION_SYS_PROC_COUNT;

    if ((bits & (ONION_SYS_GAME_PROC | ONION_SYS_PROC_COUNT)) != 0) {
      const uint64_t now_ns = monotonic_ns();
      if (title.pid != proc_log_pid) {
        proc_log_pid = title.pid;
        proc_log_count = 0;
        proc_log_next_ns = now_ns + 10ull * 1000000000ull;
      }
      if (proc_log_count < 6 && now_ns >= proc_log_next_ns) {
        ++proc_log_count;
        proc_log_next_ns = now_ns + 60ull * 1000000000ull;
        LOG_INFO("overlay-stats: proc fields pid=%d threads=%s%u rss=%s%lluMB "
                 "procs=%s%u",
                 static_cast<int>(title.pid),
                 (bits & ONION_SYS_GAME_PROC) ? "" : "n/a:", rec.game_threads,
                 (bits & ONION_SYS_GAME_PROC) ? "" : "n/a:",
                 static_cast<unsigned long long>(rec.game_rss_bytes >> 20),
                 (bits & ONION_SYS_PROC_COUNT) ? "" : "n/a:", rec.proc_count);
      }
    }

    if (of::has(mask, of::kPwr) && read_soc_power_w(&rec.pwr_w))
      bits |= ONION_SYS_PWR;

    if (of::has(mask, of::kPTime)) {
      uint64_t seconds = 0;
      if (sceKernelIccGetPowerOperatingTime(&seconds) == 0) {
        rec.power_hours = static_cast<uint32_t>(seconds / 3600u);
        bits |= ONION_SYS_PTIME;
      }
    }
    if (of::has(mask, of::kBoots)) {
      uint32_t v = 0;
      if (sceKernelIccGetPowerNumberOfBootShutdown(&v) == 0) {
        rec.boots = v;
        bits |= ONION_SYS_BOOTS;
      }
    }
    if (of::has(mask, of::kPwrCause)) {
      uint32_t v = 0;
      if (sceKernelIccGetPowerUpCause(&v) == 0) {
        rec.pwr_cause = v;
        bits |= ONION_SYS_PWRCAUSE;
      }
    }

    if (of::has(mask, of::kNet)) {
      uint64_t rx = 0, tx = 0;
      const uint64_t now = monotonic_ns();
      if (read_net_octets(&rx, &tx)) {
        if (last_net_ns != 0 && now > last_net_ns + 100 * kNsPerMs) {
          const double dt = static_cast<double>(now - last_net_ns) / 1e9;
          const uint64_t drx = rx >= last_rx ? rx - last_rx : 0;
          const uint64_t dtx = tx >= last_tx ? tx - last_tx : 0;
          rec.net_rx_kbs = static_cast<float>(drx / 1024.0 / dt);
          rec.net_tx_kbs = static_cast<float>(dtx / 1024.0 / dt);
          bits |= ONION_SYS_NET;
        }
        last_rx = rx;
        last_tx = tx;
        last_net_ns = now;
      }
    } else {
      last_net_ns = 0;
    }

    if (static_info.have_fw) {
      rec.fw_version = static_info.fw;
      bits |= ONION_SYS_FW;
    }
    if (static_info.have_shape) {
      rec.model_shape = static_info.shape;
      bits |= ONION_SYS_MODEL;
    }
    if (static_info.have_model_name) {
      std::memcpy(rec.model_name, static_info.model_name,
                  sizeof(rec.model_name));
      bits |= ONION_SYS_MODEL_NAME;
    }
    if (read_uptime(&rec.uptime_s))
      bits |= ONION_SYS_UPTIME;
    rec.kstuff = onion_ready_is_set(ONION_READY_KSTUFF) ? 1 : 0;
    bits |= ONION_SYS_KSTUFF;
    if (of::has(mask, of::kUser)) {
      int user = -1;
      if (sceUserServiceGetForegroundUser(&user) == 0 && user != -1) {
        rec.user_id = user;
        bits |= ONION_SYS_USER;
      }
    }

    rec.valid_bits = bits;
    rec.unix_ns = onion_stats_realtime_ns();
    pub.publish(rec);
    sleep(1);
  }
  pub.publish_invalid();
  return nullptr;
}

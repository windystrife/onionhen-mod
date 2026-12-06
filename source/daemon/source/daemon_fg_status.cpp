/* Copyright (C) 2026 OnionHEN Mod contributors — GPL-3.0-or-later.
 *
 * FG / UPS overlay fields: the daemon side. See daemon_fg_status.hpp.
 */
#include "daemon_fg_status.hpp"

#include <onion/fg_status.hpp>
#include <onion/log.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace onion::daemon::fg_status {
namespace {

namespace fs = onion::fg_status;

constexpr uint64_t kSec = 1000000000ull;
/* How often the newest sandbox slot of the title is looked up again. */
constexpr uint64_t kSlotRescanNs = 30ull * kSec;

enum class Seen : uint8_t { None, Missing, Unparsed, Stale, Fresh };

struct State {
  fs::Freshness fresh;
  std::string path;       /* file the last line came from */
  std::string slot_tid;   /* title the cached sandbox slot belongs to */
  std::string slot_file;  /* <slot>/data/ps5-fg-status.txt, or empty */
  uint64_t slot_ns = 0;   /* when slot_file was looked up */
  Seen seen = Seen::None;
  int last_fg = -1;
  uint8_t last_eng = 0xFF;
  uint8_t last_ups = 0xFF;
  uint16_t last_rin_w = 0, last_rin_h = 0;
  int last_hdr = -2, last_ul = -2;
  int last_rstat = -1; /* which of draws / prims / gpu the line carried */
};

State g_st;

struct SensorState {
  fs::Freshness fresh;
  Seen seen = Seen::None;
  bool logged_values = false;
};

SensorState g_sens;

uint64_t clock_ns(clockid_t id) {
  struct timespec ts {};
  if (clock_gettime(id, &ts) != 0)
    return 0;
  return static_cast<uint64_t>(ts.tv_sec) * kSec +
         static_cast<uint64_t>(ts.tv_nsec);
}

/* Newest /mnt/sandbox/<TID>_NNN, the same slot choice as the sprx manager. */
std::string newest_slot_file(std::string_view tid) {
  std::string best;
  time_t best_mtime = 0;
  for (int slot = 0; slot <= 50; ++slot) {
    char dir[96];
    std::snprintf(dir, sizeof(dir), "/mnt/sandbox/%.*s_%03d",
                  static_cast<int>(tid.size()), tid.data(), slot);
    struct stat st {};
    if (::stat(dir, &st) == 0 && S_ISDIR(st.st_mode) &&
        (best.empty() || st.st_mtime >= best_mtime)) {
      best = dir;
      best_mtime = st.st_mtime;
    }
  }
  if (best.empty())
    return {};
  return best + "/data/" + fs::kFileName;
}

struct Candidate {
  const std::string *path = nullptr;
  uint64_t mtime_ns = 0;
};

bool stat_file(const std::string &path, Candidate *out) {
  struct stat st {};
  if (path.empty() || ::stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
    return false;
  out->path = &path;
  out->mtime_ns = static_cast<uint64_t>(st.st_mtim.tv_sec) * kSec +
                  static_cast<uint64_t>(st.st_mtim.tv_nsec);
  return true;
}

bool read_line(const std::string &path, char *buf, size_t cap, size_t *len) {
  const int fd = ::open(path.c_str(), O_RDONLY);
  if (fd < 0)
    return false;
  const ssize_t n = ::read(fd, buf, cap);
  ::close(fd);
  if (n <= 0)
    return false;
  *len = static_cast<size_t>(n);
  return true;
}

void note(Seen now, const std::string &path, const char *why) {
  if (now == g_st.seen && path == g_st.path)
    return;
  g_st.seen = now;
  g_st.path = path;
  switch (now) {
  case Seen::Missing:
    LOG_INFO("fg-status: no %s (nor in the title's sandbox): FG/UPS hidden, "
             "RENDER from the GPU vote",
             fs::kPath);
    break;
  case Seen::Unparsed:
    LOG_INFO("fg-status: %s is not a status line this overlay reads (%s)",
             path.c_str(), why);
    break;
  case Seen::Stale:
    LOG_INFO("fg-status: %s is stale (%s): FG/UPS hidden, RENDER from the "
             "GPU vote",
             path.c_str(), why);
    break;
  case Seen::Fresh:
    LOG_INFO("fg-status: reading %s", path.c_str());
    break;
  default:
    break;
  }
}

} // namespace

bool probe(std::string_view title_id, OnionSysStats *rec) {
  if (rec == nullptr)
    return false;
  const uint64_t now_ns = clock_ns(CLOCK_MONOTONIC);

  /* Keep the title's sandbox slot cached; look again on a new title and
   * every kSlotRescanNs (a relaunch makes a new slot). */
  if (title_id.empty()) {
    g_st.slot_tid.clear();
    g_st.slot_file.clear();
  } else if (g_st.slot_tid != title_id ||
             now_ns - g_st.slot_ns > kSlotRescanNs) {
    g_st.slot_tid.assign(title_id.data(), title_id.size());
    g_st.slot_file = newest_slot_file(title_id);
    g_st.slot_ns = now_ns;
  }

  static const std::string kData = fs::kPath;
  Candidate a, b, pick;
  const bool have_a = stat_file(kData, &a);
  const bool have_b = stat_file(g_st.slot_file, &b);
  if (!have_a && !have_b) {
    g_st.fresh.reset();
    note(Seen::Missing, std::string(), nullptr);
    return false;
  }
  pick = !have_b ? a : !have_a ? b : (b.mtime_ns > a.mtime_ns ? b : a);
  const std::string &path = *pick.path;

  char buf[fs::kMaxBytes];
  size_t len = 0;
  fs::Status st;
  if (!read_line(path, buf, sizeof(buf), &len)) {
    note(Seen::Unparsed, path, "could not read it");
    return false;
  }
  if (!fs::parse(buf, len, &st)) {
    note(Seen::Unparsed, path, "no fg=0|1");
    return false;
  }

  const uint64_t real_ns = clock_ns(CLOCK_REALTIME);
  const uint64_t age_ns = real_ns > pick.mtime_ns ? real_ns - pick.mtime_ns : 0;
  if (!g_st.fresh.on_read(now_ns, age_ns, st)) {
    char why[64];
    if (age_ns > fs::kStaleNs)
      std::snprintf(why, sizeof(why), "written %llus ago",
                    static_cast<unsigned long long>(age_ns / kSec));
    else
      std::snprintf(why, sizeof(why), "seq %llu not moving",
                    static_cast<unsigned long long>(st.seq));
    note(Seen::Stale, path, why);
    return false;
  }

  note(Seen::Fresh, path, nullptr);
  /* One line per change of what the overlay shows, so a 1080p <-> 1440p
   * switch in the FG tool's menu is visible in the log with its time. */
  if (st.fg != g_st.last_fg || st.eng != g_st.last_eng ||
      st.ups != g_st.last_ups || st.rin_w != g_st.last_rin_w ||
      st.rin_h != g_st.last_rin_h || st.hdr != g_st.last_hdr ||
      st.ul != g_st.last_ul) {
    g_st.last_hdr = st.hdr;
    g_st.last_ul = st.ul;
    g_st.last_fg = st.fg;
    g_st.last_eng = st.eng;
    g_st.last_ups = st.ups;
    g_st.last_rin_w = st.rin_w;
    g_st.last_rin_h = st.rin_h;
    LOG_INFO("fg-status: fg=%d eng=%u gens=%d base=%u out=%u hz=%u ups=%u "
             "rin=%ux%u rout=%ux%u hdr=%d ul=%d seq=%llu",
             st.fg, static_cast<unsigned>(st.eng), st.gens, st.base_x100,
             st.out_x100, st.hz_x100, static_cast<unsigned>(st.ups),
             static_cast<unsigned>(st.rin_w), static_cast<unsigned>(st.rin_h),
             static_cast<unsigned>(st.rout_w),
             static_cast<unsigned>(st.rout_h), st.hdr, st.ul,
             static_cast<unsigned long long>(st.seq));
  }
  /* DRAWS / PRIMS / GPU TIME: one line when what the writer sends changes
   * (an FSR4 build without them, its rstat switched off, the walk failing). */
  const int rstat = (st.draws >= 0 ? 1 : 0) | (st.prims >= 0 ? 2 : 0) |
                    (st.gpu_x100 >= 0 ? 4 : 0);
  if (rstat != g_st.last_rstat) {
    g_st.last_rstat = rstat;
    LOG_INFO("fg-status: draws=%lld dapx=%d prims=%lld papx=%d gpu=%d gb=%d "
             "gfg=%d (-1 = not sent): DRAWS %s, PRIMS %s, GPU TIME %s",
             static_cast<long long>(st.draws), st.dapx,
             static_cast<long long>(st.prims), st.papx,
             static_cast<int>(st.gpu_x100), st.gb,
             static_cast<int>(st.gfg_x100), (rstat & 1) ? "shown" : "hidden",
             (rstat & 2) ? "shown" : "hidden",
             (rstat & 4) ? "shown" : "hidden");
  }
  fs::fill(st, rec);
  return true;
}

bool probe_sensors(OnionSysStats *rec) {
  if (rec == nullptr)
    return false;
  static const std::string kPath = fs::kSensorsPath;
  auto note_sens = [](Seen now, const char *why) {
    if (now == g_sens.seen)
      return;
    g_sens.seen = now;
    if (now != Seen::Fresh)
      g_sens.logged_values = false;
    switch (now) {
    case Seen::Missing:
      LOG_INFO("fg-sensors: no %s: APU W / GPU MHz hidden, temperatures / "
               "CPU / FAN from ShellUI only",
               fs::kSensorsPath);
      break;
    case Seen::Unparsed:
      LOG_INFO("fg-sensors: %s has no readings (%s)",
               fs::kSensorsPath, why);
      break;
    case Seen::Stale:
      LOG_INFO("fg-sensors: %s is stale (%s): its fields hidden",
               fs::kSensorsPath, why);
      break;
    case Seen::Fresh:
      LOG_INFO("fg-sensors: reading %s", fs::kSensorsPath);
      break;
    default:
      break;
    }
  };

  Candidate c;
  if (!stat_file(kPath, &c)) {
    g_sens.fresh.reset();
    note_sens(Seen::Missing, nullptr);
    return false;
  }
  char buf[fs::kMaxBytes];
  size_t len = 0;
  fs::Sensors st;
  if (!read_line(kPath, buf, sizeof(buf), &len)) {
    note_sens(Seen::Unparsed, "could not read it");
    return false;
  }
  if (!fs::parse_sensors(buf, len, &st)) {
    note_sens(Seen::Unparsed, "all -1 or missing");
    return false;
  }
  const uint64_t now_ns = clock_ns(CLOCK_MONOTONIC);
  const uint64_t real_ns = clock_ns(CLOCK_REALTIME);
  const uint64_t age_ns = real_ns > c.mtime_ns ? real_ns - c.mtime_ns : 0;
  if (!g_sens.fresh.on_read(now_ns, age_ns, st)) {
    char why[64];
    if (age_ns > fs::kStaleNs)
      std::snprintf(why, sizeof(why), "written %llus ago",
                    static_cast<unsigned long long>(age_ns / kSec));
    else
      std::snprintf(why, sizeof(why), "t=%llu not moving",
                    static_cast<unsigned long long>(st.t));
    note_sens(Seen::Stale, why);
    return false;
  }
  note_sens(Seen::Fresh, nullptr);
  if (!g_sens.logged_values) {
    g_sens.logged_values = true;
    LOG_INFO("fg-sensors: power_w=%d gpu_mhz=%d cpu_c=%d gpu_c=%d cpu_pct=%d "
             "fan_pct=%d t=%llu",
             st.power_w, st.gpu_mhz, st.cpu_c, st.gpu_c, st.cpu_pct,
             st.fan_pct, static_cast<unsigned long long>(st.t));
  }
  fs::fill_sensors(st, rec);
  return true;
}

void sensors_off() {
  g_sens.fresh.reset();
  g_sens.seen = Seen::None;
  g_sens.logged_values = false;
}

void field_off() {
  g_st.fresh.reset();
  g_st.seen = Seen::None;
  g_st.path.clear();
  g_st.last_fg = -1;
  g_st.last_eng = 0xFF;
  g_st.last_ups = 0xFF;
  g_st.last_rin_w = g_st.last_rin_h = 0;
  g_st.last_hdr = g_st.last_ul = -2;
  g_st.last_rstat = -1;
}

} // namespace onion::daemon::fg_status

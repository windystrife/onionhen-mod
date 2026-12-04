/* Copyright (C) 2026 OnionHEN Mod contributors — GPL-3.0-or-later.
 *
 * Draw calls per frame (DRAWS overlay field).
 *
 * Unlike every other field, this one cannot be read from outside the title.
 * libSceAgcDriver builds the INDIRECT_BUFFER packet on the stack and hands it
 * to the kernel by ioctl, so the graphics command buffer's address never
 * reaches memory the daemon could translate (daemon_render_res.cpp). Seeing
 * every command buffer means being inside the process, so the counting is done
 * by a small plugin — plugins/drawstat, which hooks libSceAgcDriver's own
 * submit entry point by pointer and counts PM4 draw packets read-only.
 *
 * This file is the rest of it:
 *   - the plugin is embedded in this ELF and written out and loaded on demand,
 *     so turning the field on is the whole setup;
 *   - the plugin's counter block is read through DMAP, read-only;
 *   - draws per frame = Δdraws / Δflips, with the flips coming from the same
 *     /dev/dce scanout counter the FPS field uses (onion/draw_rate.hpp).
 *
 * Nothing here writes to the title.
 */
#include "daemon_draw_stat.hpp"

#include "sprx_plugin_manager_runtime.hpp"

#include <onion/draw_rate.hpp>
#include <onion/drawstat.h>
#include <onion/fps_dce.hpp>
#include <onion/log.h>
#include <onion/proc_dmap.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

/* The packaged PRX, embedded once. Built by `make -C plugins/drawstat`; when it
 * is absent the field stays inert and says so instead of failing the build. */
#ifdef ONION_DRAWSTAT_PRX
__asm__(".section .rodata\n"
        ".balign 16\n"
        ".globl onion_drawstat_prx_begin\n"
        "onion_drawstat_prx_begin:\n"
        ".incbin \"" ONION_DRAWSTAT_PRX "\"\n"
        ".globl onion_drawstat_prx_end\n"
        "onion_drawstat_prx_end:\n"
        ".previous\n");
extern "C" const unsigned char onion_drawstat_prx_begin[];
extern "C" const unsigned char onion_drawstat_prx_end[];
#endif

namespace onion::daemon::draw_stat {
namespace {

constexpr uint64_t kNsPerSec = 1000000000ull;

constexpr const char *kPrxPath = "/data/OnionHEN/sprx/onion_drawstat.prx";
constexpr const char *kAddrPath = "/data/OnionHEN/sprx/onion_drawstat.addr";
constexpr const char *kPluginId = "onion_drawstat";

/* Loading a module into a running title goes through ptrace and a remote
 * thread in that title, and a failed load is not free. 12-04, GTA VI: three
 * loads 15 s apart, the first 0.8 s after the title started, all refused with
 * 0x8002000d; the title exited 2 s after the third, and the next launch's load
 * ended in "post-load cleanup failed". So:
 *   - load only once the title has been up kSettleNs (upstream's own advice in
 *     examples/sprx_hello: load once the game has finished starting);
 *   - one load per title process, whatever the outcome;
 *   - after a failed load, none again until the field is switched off and on,
 *     which is the user asking for another try (field_off()). */
constexpr uint64_t kSettleNs = 90ull * kNsPerSec;
/* The plugin publishes its block as soon as its worker starts; a load the
 * loader accepted that has published nothing by now is not coming up. */
constexpr uint64_t kPublishWaitNs = 60ull * kNsPerSec;
/* A process age past this is a bad kinfo read, not a real one. */
constexpr uint64_t kMaxSaneAgeNs = 7ull * 24ull * 3600ull * kNsPerSec;
constexpr uint64_t kSummaryGapNs = 60ull * kNsPerSec;
constexpr int kSummaryMaxLogs = 30;

size_t embedded_bytes() {
#ifdef ONION_DRAWSTAT_PRX
  return static_cast<size_t>(onion_drawstat_prx_end - onion_drawstat_prx_begin);
#else
  return 0;
#endif
}

const unsigned char *embedded_data() {
#ifdef ONION_DRAWSTAT_PRX
  return onion_drawstat_prx_begin;
#else
  return nullptr;
#endif
}

uint64_t mono_ns() {
  timespec ts{};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<uint64_t>(ts.tv_sec) * kNsPerSec +
         static_cast<uint64_t>(ts.tv_nsec);
}

struct State {
  pid_t pid = -1;
  std::string title_id;
  uint64_t first_seen_ns = 0;
  bool install_done = false; /* the plugin has published its block */
  bool load_asked = false;   /* this process has had its one load */
  bool load_ok = false;      /* ...and the loader took it: never load again */
  uint64_t load_ns = 0;
  bool gave_up = false;      /* nothing more for this process */
  bool logged_wait = false;
  bool logged_unbound = false;
  bool dce_tried = false;
  uint64_t block_va = 0;
  bool logged_block = false;
  bool logged_no_site = false;
  uint32_t last_state = 0;
  uint64_t next_summary_ns = 0;
  int summary_logs = 0;
  onion::draws::Rate rate;
};

State g_st;
/* Kept out of State: DceSource owns an fd and is not copy-assignable, while
 * State is reset wholesale when the title changes. */
onion::fps::DceSource g_dce;
/* Also outside State, so a title restart does not clear it: after a failed
 * load nothing loads again until the field is switched off and on. */
bool g_load_failed = false;
bool g_logged_held = false;

/* ---- writing the plugin out -------------------------------------------- */

/* Compares the file on disk with the embedded bytes. Size alone is not proof:
 * on 12-04 the file found there was not the one written (the unwrapped OELF of
 * the same module, 67154 bytes instead of the 19074-byte FSELF, writer
 * unknown). @have and @head describe what is there, for the log. */
bool on_disk_matches(size_t *have, uint32_t *head) {
  *have = 0;
  *head = 0;
  FILE *f = std::fopen(kPrxPath, "rb");
  if (f == nullptr)
    return false;
  const unsigned char *want = embedded_data();
  const size_t n = embedded_bytes();
  unsigned char buf[4096];
  size_t off = 0;
  bool same = true;
  for (;;) {
    const size_t got = std::fread(buf, 1, sizeof(buf), f);
    if (got == 0)
      break;
    if (off == 0 && got >= 4)
      *head = (static_cast<uint32_t>(buf[0]) << 24) |
              (static_cast<uint32_t>(buf[1]) << 16) |
              (static_cast<uint32_t>(buf[2]) << 8) | static_cast<uint32_t>(buf[3]);
    if (same && (off + got > n || std::memcmp(buf, want + off, got) != 0))
      same = false;
    off += got;
  }
  (void)std::fclose(f);
  *have = off;
  return same && off == n;
}

/* Writes the embedded PRX unless exactly those bytes are already there. */
bool ensure_prx_on_disk() {
  const size_t want = embedded_bytes();
  if (want == 0)
    return false;
  size_t have = 0;
  uint32_t head = 0;
  if (on_disk_matches(&have, &head))
    return true;
  if (have != 0)
    LOG_INFO("draw-stat: %s held another file (%zu bytes, starts %08x; ours "
             "is %zu bytes, starts 5414f5ee); replacing it",
             kPrxPath, have, static_cast<unsigned>(head), want);

  (void)::mkdir(sprx_plugins::kSprxDir, 0777);
  FILE *f = std::fopen(kPrxPath, "wb");
  if (f == nullptr) {
    LOG_INFO("draw-stat: cannot write %s (%s)", kPrxPath,
             std::strerror(errno));
    return false;
  }
  const size_t wrote = std::fwrite(embedded_data(), 1, want, f);
  const bool ok = (wrote == want) && (std::fflush(f) == 0);
  (void)std::fclose(f);
  if (!ok) {
    LOG_INFO("draw-stat: short write to %s", kPrxPath);
    return false;
  }
  LOG_INFO("draw-stat: wrote %s (%zu bytes)", kPrxPath, want);
  return true;
}

bool catalog_has_entry() {
  FILE *f = std::fopen(sprx_plugins::kCatalogPath, "rb");
  if (f == nullptr)
    return false;
  char line[512];
  bool found = false;
  while (!found && std::fgets(line, sizeof(line), f) != nullptr)
    found = std::strstr(line, "[plugin.onion_drawstat]") != nullptr;
  (void)std::fclose(f);
  return found;
}

/* Adds our entry to the user's catalog without touching their other entries.
 * auto_start stays false: the daemon asks for the load itself, and only while
 * the field is on, so switching the field off leaves nothing running in the
 * next title by surprise. The title allowlist is a prefix so the entry does
 * not have to be rewritten per game; nothing loads without the daemon asking.
 */
bool ensure_catalog_entry() {
  if (catalog_has_entry())
    return true;
  (void)::mkdir(sprx_plugins::kSprxDir, 0777);
  FILE *f = std::fopen(sprx_plugins::kCatalogPath, "ab");
  if (f == nullptr) {
    LOG_INFO("draw-stat: cannot append to %s (%s)", sprx_plugins::kCatalogPath,
             std::strerror(errno));
    return false;
  }
  const int n = std::fprintf(f,
                             "\n[plugin.%s]\n"
                             "path=%s\n"
                             "title_id_prefixes=PPSA,PPSA0,CUSA\n"
                             "enabled=true\n"
                             "auto_start=false\n"
                             "priority=0\n",
                             kPluginId, kPrxPath);
  (void)std::fclose(f);
  if (n <= 0) {
    LOG_INFO("draw-stat: failed to append the catalog entry");
    return false;
  }
  LOG_INFO("draw-stat: added [plugin.%s] to %s", kPluginId,
           sprx_plugins::kCatalogPath);
  return true;
}

/* ---- the plugin's block ------------------------------------------------- */

/* "<pid> 0x<address>", written by the plugin once it is up. */
bool read_published_address(pid_t pid, uint64_t *va) {
  FILE *f = std::fopen(kAddrPath, "rb");
  if (f == nullptr)
    return false;
  long long file_pid = -1;
  unsigned long long addr = 0;
  const int got = std::fscanf(f, "%lld %llx", &file_pid, &addr);
  (void)std::fclose(f);
  if (got != 2 || addr == 0)
    return false;
  if (static_cast<pid_t>(file_pid) != pid)
    return false; /* left over from an earlier title */
  *va = static_cast<uint64_t>(addr);
  return true;
}

/* Reads @bytes at @va from the title, a page at a time (the block may straddle
 * a page boundary, and each page translates separately). */
bool read_remote(onion_proc_dmap_ctx *ctx, uint64_t va, void *dst,
                 size_t bytes) {
  constexpr uint64_t kPage = 0x1000u;
  uint8_t *out = static_cast<uint8_t *>(dst);
  size_t done = 0;
  while (done < bytes) {
    const uint64_t cur = va + done;
    uint64_t chunk = kPage - (cur & (kPage - 1));
    if (chunk > bytes - done)
      chunk = bytes - done;
    uint64_t phys = 0;
    if (onion_proc_translate(ctx, cur, &phys, nullptr) != 0)
      return false;
    if (onion_proc_copyout_phys(ctx, phys, out + done,
                                static_cast<size_t>(chunk)) != 0)
      return false;
    done += static_cast<size_t>(chunk);
  }
  return true;
}

bool read_block(pid_t pid, uint64_t va, OnionDrawStat *out) {
  onion_proc_dmap_ctx ctx{};
  if (onion_proc_dmap_init(pid, &ctx) != 0)
    return false;
  if (!read_remote(&ctx, va, out, sizeof(*out)))
    return false;
  return out->magic == ONION_DRAWSTAT_MAGIC &&
         out->version == ONION_DRAWSTAT_VERSION;
}

/* ---- install ------------------------------------------------------------ */

/* Logs which way the sprx manager will go. It passes the host path straight
 * to the title when the file is visible inside the title's sandbox
 * (/mnt/sandbox/<TID>_NNN + path), and stages a copy otherwise — so a
 * 0x8002000d (EACCES) answer means something different in each case. Same
 * slot choice as the manager: the newest <TID>_NNN directory. */
void log_sandbox_view(std::string_view title_id) {
  std::string best;
  time_t best_mtime = 0;
  for (int slot = 0; slot <= 50; ++slot) {
    char dir[96];
    std::snprintf(dir, sizeof(dir), "/mnt/sandbox/%.*s_%03d",
                  static_cast<int>(title_id.size()), title_id.data(), slot);
    struct stat st{};
    if (::stat(dir, &st) == 0 && S_ISDIR(st.st_mode) &&
        (best.empty() || st.st_mtime >= best_mtime)) {
      best = dir;
      best_mtime = st.st_mtime;
    }
  }
  if (best.empty()) {
    LOG_INFO("draw-stat: no /mnt/sandbox/%.*s_NNN directory",
             static_cast<int>(title_id.size()), title_id.data());
    return;
  }
  const std::string inside = best + kPrxPath;
  struct stat st{};
  const bool visible = ::stat(inside.c_str(), &st) == 0 && S_ISREG(st.st_mode);
  LOG_INFO("draw-stat: sandbox %s: the module is %s", best.c_str(),
           visible ? "visible inside it, so the manager passes the /data path "
                     "straight through"
                   : "not visible inside it, so the manager stages a copy");
}

/* The one load this title process gets, once it has settled. */
void maybe_install(pid_t pid, std::string_view title_id, uint64_t age_ns,
                   uint64_t now) {
  if (g_st.gave_up)
    return;

  if (g_st.load_asked) {
    /* The loader said yes; wait for the plugin to publish its block. */
    if (now - g_st.load_ns >= kPublishWaitNs) {
      g_st.gave_up = true;
      g_load_failed = true;
      LOG_INFO("draw-stat: the loader accepted the plugin in pid=%d but it "
               "published nothing in %llus; not loading again until DRAWS is "
               "switched off and on",
               static_cast<int>(pid),
               static_cast<unsigned long long>(kPublishWaitNs / kNsPerSec));
    }
    return;
  }

  if (g_load_failed) {
    g_st.gave_up = true;
    if (!g_logged_held) {
      g_logged_held = true;
      LOG_INFO("draw-stat: an earlier load failed; not loading into %s until "
               "DRAWS is switched off and on",
               std::string(title_id).c_str());
    }
    return;
  }

  /* How long the title has been up: the process start time when kinfo gives a
   * sane one, else the time since this field first saw the process. */
  uint64_t up = age_ns;
  if (up == 0 || up > kMaxSaneAgeNs)
    up = now - g_st.first_seen_ns;
  if (up < kSettleNs) {
    if (!g_st.logged_wait) {
      g_st.logged_wait = true;
      LOG_INFO("draw-stat: %s up %llus (%s); loading the plugin once it has "
               "been up %llus",
               std::string(title_id).c_str(),
               static_cast<unsigned long long>(up / kNsPerSec),
               up == age_ns ? "process start" : "since first seen",
               static_cast<unsigned long long>(kSettleNs / kNsPerSec));
    }
    return;
  }

  g_st.load_asked = true;
  g_st.load_ns = now;

  if (embedded_bytes() == 0) {
    g_st.gave_up = true;
    LOG_INFO("draw-stat: this build has no embedded plugin "
             "(build plugins/drawstat and reconfigure); DRAWS unavailable");
    return;
  }
  if (!ensure_prx_on_disk() || !ensure_catalog_entry()) {
    g_st.gave_up = true;
    g_load_failed = true;
    return;
  }

  log_sandbox_view(title_id);
  (void)sprx_plugins::reload_catalog();
  const auto result = sprx_plugins::load_now(kPluginId);
  g_st.load_ok = result.success;
  LOG_INFO("draw-stat: load into pid=%d title=%s after %llus: ok=%d%s%s",
           static_cast<int>(pid), std::string(title_id).c_str(),
           static_cast<unsigned long long>(up / kNsPerSec),
           result.success ? 1 : 0, result.error.empty() ? "" : " err=",
           result.error.c_str());
  if (!result.success) {
    g_st.gave_up = true;
    g_load_failed = true;
    LOG_INFO("draw-stat: no retry, in this title or the next; switch DRAWS off "
             "and on to allow one more load");
  }
}

void log_summary(const OnionDrawStat &b, const onion::draws::Rate::Out &out,
                 uint64_t flips) {
  LOG_INFO("draw-stat: state=0x%x sites=%u submits=%llu draws=%llu "
           "multi=%llu disp=%llu reject=%llu unread=%llu trunc=%llu "
           "maxwords=%u flips=%llu per_frame=%u subs_frame=%u multi%%=%u "
           "scan=%ums/%lluMiB/%uregions tsc=%lluM",
           b.state, b.sites, static_cast<unsigned long long>(b.submits),
           static_cast<unsigned long long>(b.draws),
           static_cast<unsigned long long>(b.multi),
           static_cast<unsigned long long>(b.dispatches),
           static_cast<unsigned long long>(b.rejected),
           static_cast<unsigned long long>(b.unreadable),
           static_cast<unsigned long long>(b.truncated), b.max_words,
           static_cast<unsigned long long>(flips), out.per_frame, out.submits,
           out.multi_pct, b.scan_ms,
           static_cast<unsigned long long>(b.scan_bytes >> 20), b.regions,
           static_cast<unsigned long long>(b.hook_tsc >> 20));
}

} // namespace

void reset() {
  g_dce.close();
  g_st = State{};
}

void field_off() {
  if (g_load_failed || g_logged_held)
    LOG_INFO("draw-stat: DRAWS switched off; switching it on again allows one "
             "more load");
  g_load_failed = false;
  g_logged_held = false;
  /* The running title may try again too — unless the loader already took the
   * plugin, which would then be in the process twice. */
  if (!g_st.load_ok && !g_st.install_done) {
    g_st.load_asked = false;
    g_st.gave_up = false;
    g_st.logged_wait = false;
  }
}

bool probe(pid_t pid, std::string_view title_id, uint64_t title_age_ns,
           OnionSysStats *rec) {
  if (pid <= 0 || rec == nullptr)
    return false;

  const uint64_t now = mono_ns();
  if (pid != g_st.pid) {
    reset();
    g_st.pid = pid;
    g_st.title_id.assign(title_id);
    g_st.first_seen_ns = now;
    /* The block address file is NOT removed here: read_published_address()
     * already rejects one written by another pid, and keeping it lets a
     * restarted daemon find a plugin that is still loaded instead of loading
     * a second copy into the same title. */
  }

  /* Has the plugin published its block yet? */
  if (!g_st.install_done) {
    uint64_t va = 0;
    if (read_published_address(pid, &va)) {
      g_st.block_va = va;
      g_st.install_done = true;
    } else {
      maybe_install(pid, title_id, title_age_ns, now);
      return false;
    }
  }

  OnionDrawStat b{};
  if (!read_block(pid, g_st.block_va, &b)) {
    /* The plugin was unloaded, or the title restarted under the same pid. */
    g_st.install_done = false;
    g_st.block_va = 0;
    g_st.rate.reset();
    return false;
  }

  if (!g_st.logged_block) {
    g_st.logged_block = true;
    LOG_INFO("draw-stat: plugin up in pid=%d block=0x%llx submit=0x%llx%s "
             "sites=%u state=0x%x",
             static_cast<int>(pid),
             static_cast<unsigned long long>(g_st.block_va),
             static_cast<unsigned long long>(b.submit_addr),
             (b.state & ONION_DRAWSTAT_NID) ? " (nid)" : " (name)", b.sites,
             b.state);
  }
  if ((b.state & ONION_DRAWSTAT_RESOLVED) == 0 && !g_st.logged_unbound &&
      now - g_st.load_ns >= 10ull * kNsPerSec) {
    g_st.logged_unbound = true;
    LOG_INFO("draw-stat: the plugin is up but sceAgcDriverSubmitDcb did not "
             "bind under either spelling; nothing is being counted");
  }
  if ((b.state & ONION_DRAWSTAT_SCANNED) != 0 && b.sites == 0 &&
      !g_st.logged_no_site) {
    g_st.logged_no_site = true;
    LOG_INFO("draw-stat: the plugin found no call site for 0x%llx; nothing is "
             "being counted",
             static_cast<unsigned long long>(b.submit_addr));
  }
  g_st.last_state = b.state;

  /* Frames: the scanout counter the FPS field already trusts. */
  if (!g_st.dce_tried) {
    g_st.dce_tried = true;
    if (!g_dce.open())
      LOG_INFO("draw-stat: /dev/dce did not open (errno=%d); without a flip "
               "count there is no per-frame figure",
               g_dce.last_errno());
  }
  uint64_t flips = 0;
  if (!g_dce.is_open() || !g_dce.sample(&flips))
    return false;

  onion::draws::Rate::Out out;
  const bool have = g_st.rate.on_poll(now, b.draws, b.multi, b.submits, flips,
                                      &out);

  if (g_st.summary_logs < kSummaryMaxLogs && now >= g_st.next_summary_ns) {
    ++g_st.summary_logs;
    g_st.next_summary_ns = now + kSummaryGapNs;
    log_summary(b, out, flips);
  }

  if (!have || !out.valid)
    return false;
  rec->draw_calls = out.per_frame;
  rec->draw_submits = out.submits;
  rec->draw_multi_pct = out.multi_pct;
  rec->draw_state = static_cast<uint8_t>(b.state & 0xFFu);
  return true;
}

} // namespace onion::daemon::draw_stat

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

/* How long to keep waiting for the plugin to publish its block before saying
 * so: it sleeps a few seconds on purpose, then retries the call-site scan. */
constexpr uint64_t kInstallRetryNs = 15ull * kNsPerSec;
constexpr int kInstallAttempts = 4;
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
  bool install_done = false;  /* the plugin has published its block */
  bool install_failed = false;/* give up until the title changes */
  int install_attempts = 0;
  uint64_t next_install_ns = 0;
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

/* ---- writing the plugin out -------------------------------------------- */

bool file_size(const char *path, size_t *out) {
  struct stat st{};
  if (::stat(path, &st) != 0)
    return false;
  *out = static_cast<size_t>(st.st_size);
  return true;
}

/* Writes the embedded PRX only when it is missing or a different size, so a
 * title restart does not rewrite it every time. */
bool ensure_prx_on_disk() {
  const size_t want = embedded_bytes();
  if (want == 0)
    return false;
  size_t have = 0;
  if (file_size(kPrxPath, &have) && have == want)
    return true;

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

void try_install(pid_t pid, std::string_view title_id, uint64_t now) {
  if (g_st.install_attempts >= kInstallAttempts) {
    if (!g_st.install_failed) {
      g_st.install_failed = true;
      LOG_INFO("draw-stat: the plugin did not come up in %s after %d tries; "
               "DRAWS stays empty",
               std::string(title_id).c_str(), kInstallAttempts);
    }
    return;
  }
  ++g_st.install_attempts;
  g_st.next_install_ns = now + kInstallRetryNs;

  if (embedded_bytes() == 0) {
    g_st.install_attempts = kInstallAttempts;
    LOG_INFO("draw-stat: this build has no embedded plugin "
             "(build plugins/drawstat and reconfigure); DRAWS unavailable");
    return;
  }
  if (!ensure_prx_on_disk() || !ensure_catalog_entry()) {
    g_st.install_attempts = kInstallAttempts;
    return;
  }

  /* First attempt only: the catalog on disk changed, so re-read it. */
  if (g_st.install_attempts == 1)
    (void)sprx_plugins::reload_catalog();
  const auto result = sprx_plugins::load_now(kPluginId);
  LOG_INFO("draw-stat: load attempt %d for pid=%d title=%s ok=%d%s%s",
           g_st.install_attempts, static_cast<int>(pid),
           std::string(title_id).c_str(), result.success ? 1 : 0,
           result.error.empty() ? "" : " err=", result.error.c_str());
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

bool probe(pid_t pid, std::string_view title_id, OnionSysStats *rec) {
  if (pid <= 0 || rec == nullptr)
    return false;

  const uint64_t now = mono_ns();
  if (pid != g_st.pid) {
    reset();
    g_st.pid = pid;
    g_st.title_id.assign(title_id);
    /* A block address left over from the previous title must not be read. */
    (void)::unlink(kAddrPath);
  }

  /* Has the plugin published its block yet? */
  if (!g_st.install_done) {
    uint64_t va = 0;
    if (read_published_address(pid, &va)) {
      g_st.block_va = va;
      g_st.install_done = true;
    } else {
      if (!g_st.install_failed && now >= g_st.next_install_ns)
        try_install(pid, title_id, now);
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

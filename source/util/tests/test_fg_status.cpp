/* OnionHEN Mod: FG / UPS overlay fields (onion/fg_status.hpp).
 *
 * Parses status lines written to the contract, checks the staleness rule on a
 * synthetic clock and pins the text both fields show. No PS5 involved. */
#include "test_harness.h"

#include <onion/fg_status.hpp>
#include <onion/overlay_fields.hpp>
#include <onion/overlay_stats.h>

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace {

namespace fs = onion::fg_status;
constexpr uint64_t kSec = 1000000000ull;

bool parse_str(const char *s, fs::Status *st) {
  return fs::parse(s, std::strlen(s), st);
}

const char *kSample = "v=1 seq=812 fg=1 eng=mvfg gens=2 base=3995 out=11985 "
                      "hz=11988 ups=taa rin=2560x1440 rout=2560x1440\n";

int test_parses_the_contract_example(void) {
  fs::Status st;
  TEST_ASSERT_TRUE(parse_str(kSample, &st));
  TEST_ASSERT_EQ_INT(1, static_cast<int>(st.v));
  TEST_ASSERT_TRUE(st.have_seq);
  TEST_ASSERT_EQ_U64(812, st.seq);
  TEST_ASSERT_EQ_INT(1, st.fg);
  TEST_ASSERT_EQ_INT(fs::kEngMvfg, st.eng);
  TEST_ASSERT_EQ_INT(2, st.gens);
  TEST_ASSERT_EQ_INT(3995, static_cast<int>(st.base_x100));
  TEST_ASSERT_EQ_INT(11985, static_cast<int>(st.out_x100));
  TEST_ASSERT_EQ_INT(11988, static_cast<int>(st.hz_x100));
  TEST_ASSERT_EQ_INT(fs::kUpsTaa, st.ups);
  TEST_ASSERT_EQ_INT(2560, st.rin_w);
  TEST_ASSERT_EQ_INT(1440, st.rin_h);
  TEST_ASSERT_EQ_INT(2560, st.rout_w);
  TEST_ASSERT_EQ_INT(1440, st.rout_h);
  return 0;
}

int test_dash_and_unknown_keys(void) {
  fs::Status st;
  TEST_ASSERT_TRUE(parse_str("v=1 seq=3 fg=1 eng=- gens=- base=- out=12000 "
                             "future=xyz ups=- rin=- rout=-",
                             &st));
  TEST_ASSERT_EQ_INT(fs::kEngUnknown, st.eng);
  TEST_ASSERT_EQ_INT(-1, st.gens);
  TEST_ASSERT_EQ_INT(0, static_cast<int>(st.base_x100));
  TEST_ASSERT_EQ_INT(12000, static_cast<int>(st.out_x100));
  TEST_ASSERT_EQ_INT(fs::kUpsUnknown, st.ups);
  TEST_ASSERT_EQ_INT(0, st.rin_w);
  return 0;
}

int test_rejects_lines_without_fg(void) {
  fs::Status st;
  TEST_ASSERT_TRUE(!parse_str("", &st));
  TEST_ASSERT_TRUE(!parse_str("v=1 seq=1 eng=mvfg", &st));
  TEST_ASSERT_TRUE(!parse_str("v=1 seq=1 fg=-", &st));
  TEST_ASSERT_TRUE(!parse_str("v=1 seq=1 fg=2", &st));
  TEST_ASSERT_TRUE(!parse_str("v=0 seq=1 fg=1", &st));
  TEST_ASSERT_TRUE(!parse_str("garbage without pairs", &st));
  /* Only the first line counts. */
  TEST_ASSERT_TRUE(!parse_str("v=1 seq=1\nfg=1", &st));
  return 0;
}

int test_malformed_values_are_skipped(void) {
  fs::Status st;
  TEST_ASSERT_TRUE(parse_str("fg=1 seq=12a gens=99 base=-5 out=1e3 "
                             "rin=2560x rout=x1440 hz=999999 eng=dlss "
                             "=7 noeq",
                             &st));
  TEST_ASSERT_TRUE(!st.have_seq);
  TEST_ASSERT_EQ_INT(-1, st.gens);
  TEST_ASSERT_EQ_INT(0, static_cast<int>(st.base_x100));
  TEST_ASSERT_EQ_INT(0, static_cast<int>(st.out_x100));
  TEST_ASSERT_EQ_INT(0, static_cast<int>(st.hz_x100));
  TEST_ASSERT_EQ_INT(0, st.rin_w);
  TEST_ASSERT_EQ_INT(0, st.rout_h);
  TEST_ASSERT_EQ_INT(fs::kEngUnknown, st.eng);
  return 0;
}

int test_crlf_and_extra_spaces(void) {
  fs::Status st;
  TEST_ASSERT_TRUE(parse_str("  v=1   fg=0\tseq=9 ups=FSR4 \r\n", &st));
  TEST_ASSERT_EQ_INT(0, st.fg);
  TEST_ASSERT_EQ_U64(9, st.seq);
  TEST_ASSERT_EQ_INT(fs::kUpsFsr4, st.ups);
  /* Not NUL-terminated: the length bounds the read. */
  const char buf[] = {'f', 'g', '=', '1', 'X', 'X'};
  TEST_ASSERT_TRUE(fs::parse(buf, 4, &st));
  TEST_ASSERT_EQ_INT(1, st.fg);
  return 0;
}

fs::Status with_seq(uint64_t seq) {
  fs::Status st;
  st.fg = 1;
  st.have_seq = true;
  st.seq = seq;
  return st;
}

int test_fresh_while_seq_moves(void) {
  fs::Freshness f;
  uint64_t t = 100 * kSec;
  for (uint64_t seq = 1; seq < 10; ++seq, t += kSec)
    TEST_ASSERT_TRUE(f.on_read(t, kSec / 2, with_seq(seq)));
  return 0;
}

int test_stale_when_seq_stops(void) {
  fs::Freshness f;
  const fs::Status st = with_seq(40);
  TEST_ASSERT_TRUE(f.on_read(10 * kSec, 0, st));
  TEST_ASSERT_TRUE(f.on_read(12 * kSec, 0, st));
  TEST_ASSERT_TRUE(f.on_read(13 * kSec, 0, st));
  TEST_ASSERT_TRUE(!f.on_read(13 * kSec + 1, 0, st));
  /* The writer comes back. */
  TEST_ASSERT_TRUE(f.on_read(20 * kSec, 0, with_seq(41)));
  return 0;
}

int test_stale_when_mtime_is_old(void) {
  fs::Freshness f;
  TEST_ASSERT_TRUE(f.on_read(10 * kSec, 3 * kSec, with_seq(1)));
  TEST_ASSERT_TRUE(!f.on_read(11 * kSec, 3 * kSec + 1, with_seq(2)));
  /* No seq: the mtime alone decides. */
  fs::Status noseq;
  noseq.fg = 0;
  TEST_ASSERT_TRUE(f.on_read(12 * kSec, kSec, noseq));
  TEST_ASSERT_TRUE(f.on_read(60 * kSec, kSec, noseq));
  TEST_ASSERT_TRUE(!f.on_read(61 * kSec, 10 * kSec, noseq));
  return 0;
}

OnionSysStats rec_from(const char *line) {
  OnionSysStats rec;
  std::memset(&rec, 0, sizeof(rec));
  fs::Status st;
  if (parse_str(line, &st))
    fs::fill(st, &rec);
  return rec;
}

int test_fg_text(void) {
  char buf[48];
  OnionSysStats r = rec_from(kSample);
  fs::format_fg(r, buf, sizeof(buf));
  TEST_ASSERT_STREQ("40.0 \xE2\x86\x92 119.9 (x3 MVFG)", buf);

  r = rec_from("v=1 seq=1 fg=0 eng=mvfg base=6000 out=6000");
  fs::format_fg(r, buf, sizeof(buf));
  TEST_ASSERT_STREQ("OFF", buf);

  /* gens unknown: the multiplier comes from out / base. */
  r = rec_from("fg=1 eng=lsfg base=3000 out=6000");
  fs::format_fg(r, buf, sizeof(buf));
  TEST_ASSERT_STREQ("30.0 \xE2\x86\x92 60.0 (x2 LSFG)", buf);

  r = rec_from("fg=1 out=12000");
  fs::format_fg(r, buf, sizeof(buf));
  TEST_ASSERT_STREQ("120.0", buf);

  /* On, no frame rate yet: the FG tool's own "FRAME GEN STARTING". */
  r = rec_from("fg=1 eng=fsr3");
  fs::format_fg(r, buf, sizeof(buf));
  TEST_ASSERT_STREQ("STARTING (FSR3)", buf);

  r = rec_from("fg=1");
  fs::format_fg(r, buf, sizeof(buf));
  TEST_ASSERT_STREQ("STARTING", buf);

  /* A tiny buffer truncates without overrunning. */
  char tiny[6];
  r = rec_from(kSample);
  fs::format_fg(r, tiny, sizeof(tiny));
  TEST_ASSERT_TRUE(std::strlen(tiny) < sizeof(tiny));
  return 0;
}

int test_ups_text(void) {
  char buf[48];
  OnionSysStats r =
      rec_from("fg=1 ups=fsr4 rin=1920x1080 rout=2560x1440");
  TEST_ASSERT_TRUE(fs::format_ups(r, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("FSR4-SOLIZ 1080p \xE2\x86\x92 1440p", buf);

  /* The full network: ups=fsr4full (12-06, hidden before this). */
  r = rec_from("fg=1 ups=fsr4full rin=1920x1080 rout=2560x1440");
  TEST_ASSERT_EQ_INT(fs::kUpsFsr4Full, r.fg_ups);
  TEST_ASSERT_TRUE(fs::format_ups(r, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("FSR4 1080p \xE2\x86\x92 1440p", buf);
  /* No sizes yet: the name alone still shows. */
  r = rec_from("fg=1 ups=fsr4full rin=0x0 rout=0x0");
  TEST_ASSERT_TRUE(fs::format_ups(r, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("FSR4", buf);
  /* A value this reader does not know: shown as sent, not hidden. */
  r = rec_from("fg=1 ups=xess2 rin=1920x1080 rout=2560x1440");
  TEST_ASSERT_EQ_INT(fs::kUpsUnknown, r.fg_ups);
  TEST_ASSERT_TRUE(fs::format_ups(r, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("XESS2 1080p \xE2\x86\x92 1440p", buf);
  r = rec_from("fg=1 ups=very-long-name<>");
  TEST_ASSERT_TRUE(fs::format_ups(r, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("VERY-LO", buf);
  /* A known value leaves no raw name behind. */
  r = rec_from("fg=1 ups=taa rin=2560x1440 rout=2560x1440");
  TEST_ASSERT_EQ_INT(0, r.fg_ups_raw[0]);

  r = rec_from(kSample);
  TEST_ASSERT_TRUE(fs::format_ups(r, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("TAA 1440p", buf);

  r = rec_from("fg=0 ups=off");
  TEST_ASSERT_TRUE(fs::format_ups(r, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("OFF", buf);

  /* Not 16:9: the full size is shown. */
  r = rec_from("fg=1 ups=pssr rin=1600x1200 rout=3840x2160");
  TEST_ASSERT_TRUE(fs::format_ups(r, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("PSSR 1600x1200 \xE2\x86\x92 2160p", buf);

  r = rec_from("fg=1 eng=mvfg");
  TEST_ASSERT_TRUE(!fs::format_ups(r, buf, sizeof(buf)));
  return 0;
}

/* The line the first writer (mvfg f2, 12-04) emits while FG is off. */
int test_mvfg_f2_line(void) {
  fs::Status st;
  TEST_ASSERT_TRUE(parse_str("v=1 seq=57 fg=0 eng=- gens=0 base=3000 out=3000 "
                             "hz=- ups=taa rin=2560x1440 rout=2560x1440\n",
                             &st));
  TEST_ASSERT_EQ_INT(0, st.fg);
  TEST_ASSERT_EQ_INT(0, st.gens);
  TEST_ASSERT_EQ_INT(0, static_cast<int>(st.hz_x100));
  OnionSysStats r;
  std::memset(&r, 0, sizeof(r));
  fs::fill(st, &r);
  char buf[48];
  fs::format_fg(r, buf, sizeof(buf));
  TEST_ASSERT_STREQ("OFF", buf);
  TEST_ASSERT_TRUE(fs::format_ups(r, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("TAA 1440p", buf);
  return 0;
}

/* RENDER takes rin from a fresh line, and leaves the GPU vote alone while rin
 * is unknown. The real line read from the PS5 after the F2b r2 run (12-04). */
int test_render_from_status(void) {
  OnionSysStats r = rec_from("v=1 seq=364 fg=0 eng=- gens=0 base=3052 "
                             "out=3052 hz=- ups=off rin=2560x1440 "
                             "rout=2560x1440");
  r.render_w = 1280; /* what the vote held back, e.g. a 720p pass */
  r.render_h = 720;
  TEST_ASSERT_TRUE(fs::render_from_status(&r));
  TEST_ASSERT_EQ_INT(2560, r.render_w);
  TEST_ASSERT_EQ_INT(1440, r.render_h);

  /* The mvfg menu switches to 1080p: the next line carries it straight. */
  r = rec_from("v=1 seq=365 fg=0 ups=taa rin=1920x1080 rout=2560x1440");
  r.render_w = 2560;
  r.render_h = 1440;
  TEST_ASSERT_TRUE(fs::render_from_status(&r));
  TEST_ASSERT_EQ_INT(1920, r.render_w);
  TEST_ASSERT_EQ_INT(1080, r.render_h);

  /* rin unknown or 0x0: the vote stays. */
  r = rec_from("v=1 seq=366 fg=0 ups=off rin=- rout=2560x1440");
  r.render_w = 2560;
  r.render_h = 1440;
  TEST_ASSERT_TRUE(!fs::render_from_status(&r));
  TEST_ASSERT_EQ_INT(2560, r.render_w);
  r = rec_from("v=1 seq=367 fg=0 rin=0x0");
  TEST_ASSERT_TRUE(!fs::render_from_status(&r));
  TEST_ASSERT_TRUE(!fs::render_from_status(nullptr));

  /* ups=fsr4 from the F4 build: the small network, FSR4-SOLIZ. */
  char buf[48];
  r = rec_from("v=1 seq=368 fg=0 ups=fsr4 rin=1920x1080 rout=3840x2160");
  TEST_ASSERT_TRUE(fs::format_ups(r, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("FSR4-SOLIZ 1080p \xE2\x86\x92 2160p", buf);
  return 0;
}

/* The sensor line ps5-fg F4r9 writes (12-06). */
int test_sensor_line(void) {
  fs::Sensors st;
  TEST_ASSERT_TRUE(fs::parse_sensors(
      "t=1765000000 cpu_c=46 gpu_c=44 cpu_pct=13 gpu_mhz=900 fan_pct=10 "
      "power_w=121\n",
      std::strlen("t=1765000000 cpu_c=46 gpu_c=44 cpu_pct=13 gpu_mhz=900 "
                  "fan_pct=10 power_w=121\n"),
      &st));
  TEST_ASSERT_TRUE(st.have_t);
  TEST_ASSERT_EQ_U64(1765000000ull, st.t);
  TEST_ASSERT_EQ_INT(121, st.power_w);
  TEST_ASSERT_EQ_INT(900, st.gpu_mhz);
  TEST_ASSERT_EQ_INT(46, st.cpu_c);

  OnionSysStats r;
  std::memset(&r, 0, sizeof(r));
  fs::fill_sensors(st, &r);
  char buf[32];
  TEST_ASSERT_TRUE(fs::format_apu_w(r, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("121W", buf);
  TEST_ASSERT_TRUE(fs::format_gpu_mhz(r, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("900MHz", buf);

  /* -1 = not read: that value hides, the other one stays. */
  const char *half = "t=5 gpu_mhz=-1 power_w=118.6 future=1";
  TEST_ASSERT_TRUE(fs::parse_sensors(half, std::strlen(half), &st));
  TEST_ASSERT_EQ_INT(-1, st.gpu_mhz);
  TEST_ASSERT_EQ_INT(119, st.power_w); /* decimals round */
  std::memset(&r, 0, sizeof(r));
  fs::fill_sensors(st, &r);
  TEST_ASSERT_TRUE(!fs::format_gpu_mhz(r, buf, sizeof(buf)));
  TEST_ASSERT_TRUE(fs::format_apu_w(r, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("119W", buf);

  /* No value read at all: not a usable line. */
  const char *none = "t=6 gpu_mhz=-1 power_w=- cpu_c=-1 gpu_c=- fan_pct=-1";
  TEST_ASSERT_TRUE(!fs::parse_sensors(none, std::strlen(none), &st));
  /* A temperature alone is enough: CPU TEMP falls back to it. */
  const char *temp = "t=6 gpu_mhz=-1 power_w=- cpu_c=40";
  TEST_ASSERT_TRUE(fs::parse_sensors(temp, std::strlen(temp), &st));
  std::memset(&r, 0, sizeof(r));
  fs::fill_sensors(st, &r);
  TEST_ASSERT_EQ_INT(40, r.sens_cpu_c);
  TEST_ASSERT_EQ_INT(fs::kByteUnknown, r.sens_gpu_c);
  TEST_ASSERT_EQ_INT(fs::kByteUnknown, r.sens_fan_pct);
  TEST_ASSERT_TRUE(!fs::format_apu_w(r, buf, sizeof(buf)));

  /* t moves once a second and plays the part of seq. */
  fs::Freshness f;
  fs::Sensors a;
  a.power_w = 120;
  a.have_t = true;
  a.t = 100;
  TEST_ASSERT_TRUE(f.on_read(10 * kSec, 0, a));
  TEST_ASSERT_TRUE(f.on_read(13 * kSec, 0, a));
  TEST_ASSERT_TRUE(!f.on_read(13 * kSec + 1, 0, a)); /* payload stopped */
  a.t = 104;
  TEST_ASSERT_TRUE(f.on_read(14 * kSec, 0, a));
  return 0;
}

/* FRAME / REAL: measured total= / real= first, out= / base= otherwise. */
int test_frames_prefer_measured(void) {
  char buf[48];
  /* Today's F4r9 line: out is base x 2, computed. */
  OnionSysStats r = rec_from("v=1 seq=530 fg=1 eng=mvfg gens=1 base=3954 "
                             "out=7908 hz=11988 ups=fsr4 rin=1920x1080 "
                             "rout=2560x1440");
  TEST_ASSERT_TRUE(fs::format_frames(r, true, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("79.1", buf);
  TEST_ASSERT_TRUE(fs::format_frames(r, false, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("39.5", buf);

  /* The next FSR4 build adds the banner's measured counters. */
  r = rec_from("v=1 seq=531 fg=1 eng=mvfg gens=1 base=3954 out=7908 "
               "real=3900 total=6900 hz=11988 ups=fsr4 rin=1920x1080 "
               "rout=2560x1440");
  TEST_ASSERT_TRUE(fs::format_frames(r, true, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("69.0", buf);
  TEST_ASSERT_TRUE(fs::format_frames(r, false, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("39.0", buf);
  fs::format_fg(r, buf, sizeof(buf));
  TEST_ASSERT_STREQ("39.0 \xE2\x86\x92 69.0 (x2 MVFG)", buf);

  /* Nothing known: hidden. */
  r = rec_from("v=1 seq=1 fg=0");
  TEST_ASSERT_TRUE(!fs::format_frames(r, true, buf, sizeof(buf)));
  TEST_ASSERT_TRUE(!fs::format_frames(r, false, buf, sizeof(buf)));
  return 0;
}

/* GEN and the output format, the FG tool's menu chips ("39 REAL  30 GEN  SDR
 * 8-BIT"). */
int test_gen_and_hdr(void) {
  char buf[48];
  OnionSysStats r = rec_from("v=1 seq=9 fg=1 eng=mvfg gens=1 base=3954 "
                             "out=7908 real=3900 total=6900 hdr=0");
  TEST_ASSERT_TRUE(fs::format_gen(r, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("30.0", buf); /* FRAME 69.0 - REAL 39.0 */
  TEST_ASSERT_TRUE(fs::format_hdr(r, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("SDR 8-BIT", buf);

  /* Computed out= only: still FRAME - REAL as both fields round them. */
  r = rec_from("fg=1 base=3954 out=7908 hdr=1");
  TEST_ASSERT_TRUE(fs::format_gen(r, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("39.6", buf); /* FRAME 79.1 - REAL 39.5 */
  TEST_ASSERT_TRUE(fs::format_hdr(r, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("HDR 10-BIT", buf);

  /* Off: nothing generated. */
  r = rec_from("fg=0 base=3000 out=3000");
  TEST_ASSERT_TRUE(fs::format_gen(r, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("0.0", buf);

  /* On but still measuring, or no hdr= sent / a bad value: hidden. */
  r = rec_from("fg=1 eng=mvfg hdr=- ");
  TEST_ASSERT_TRUE(!fs::format_gen(r, buf, sizeof(buf)));
  TEST_ASSERT_TRUE(!fs::format_hdr(r, buf, sizeof(buf)));
  r = rec_from("fg=1 hdr=2");
  TEST_ASSERT_EQ_INT(fs::kByteUnknown, r.fg_hdr);
  TEST_ASSERT_TRUE(!fs::format_hdr(r, buf, sizeof(buf)));
  return 0;
}

/* The line FSR4 build F4s2 writes (fork 5a2cda9, 12-06): real= / total= while
 * frame generation presents, hdr= and ul= always. Run A on the console read
 * real=6040 total=11982. */
int test_f4s2_line(void) {
  char buf[48];
  OnionSysStats r = rec_from("v=1 seq=77 fg=1 eng=mvfg gens=1 base=6040 "
                             "out=12080 real=6040 total=11982 hz=11988 hdr=0 "
                             "ul=0 ups=fsr4 rin=1920x1080 rout=2560x1440\n");
  fs::format_fg(r, buf, sizeof(buf));
  TEST_ASSERT_STREQ("60.4 \xE2\x86\x92 119.8 (x2 MVFG)", buf);
  TEST_ASSERT_TRUE(fs::format_frames(r, true, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("119.8", buf);
  TEST_ASSERT_TRUE(fs::format_frames(r, false, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("60.4", buf);
  TEST_ASSERT_TRUE(fs::format_gen(r, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("59.4", buf);
  TEST_ASSERT_TRUE(fs::format_hdr(r, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("SDR 8-BIT", buf);
  TEST_ASSERT_TRUE(fs::format_ups(r, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("FSR4-SOLIZ 1080p \xE2\x86\x92 1440p", buf);

  /* Switching to 1440p in its menu, HDR on, FG not presenting (no real= /
   * total=: out= / base= stand in). */
  r = rec_from("v=1 seq=78 fg=1 eng=mvfg gens=1 base=4000 out=8000 hz=11988 "
               "hdr=1 ul=1 ups=fsr4 rin=1920x1080 rout=2560x1440");
  TEST_ASSERT_TRUE(fs::format_hdr(r, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("HDR 10-BIT", buf);
  TEST_ASSERT_TRUE(fs::format_ups(r, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("FSR4-SOLIZ 1080p \xE2\x86\x92 1440p (APPLYING)", buf);
  TEST_ASSERT_TRUE(fs::format_frames(r, true, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("80.0", buf);
  return 0;
}

/* ul=: the FG tool's "APPLYING CHANGES" / "CHANGE NOT APPLIED" banner. */
int test_ups_apply_state(void) {
  char buf[48];
  OnionSysStats r = rec_from("fg=0 ups=fsr4 rin=1920x1080 rout=2560x1440 ul=1");
  TEST_ASSERT_TRUE(fs::format_ups(r, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("FSR4-SOLIZ 1080p \xE2\x86\x92 1440p (APPLYING)", buf);
  r = rec_from("fg=0 ups=fsr4full rin=1920x1080 rout=2560x1440 ul=1");
  TEST_ASSERT_TRUE(fs::format_ups(r, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("FSR4 1080p \xE2\x86\x92 1440p (APPLYING)", buf);
  r = rec_from("fg=0 ups=off ul=2");
  TEST_ASSERT_TRUE(fs::format_ups(r, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("OFF (NOT APPLIED)", buf);
  r = rec_from("fg=0 ups=taa rin=2560x1440 rout=2560x1440 ul=0");
  TEST_ASSERT_TRUE(fs::format_ups(r, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("TAA 1440p", buf);
  /* Not sent, or out of range: no suffix. */
  r = rec_from("fg=0 ups=taa rin=2560x1440 rout=2560x1440 ul=7");
  TEST_ASSERT_EQ_INT(fs::kByteUnknown, r.fg_ul);
  TEST_ASSERT_TRUE(fs::format_ups(r, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("TAA 1440p", buf);
  return 0;
}

/* Warm / hot colours, as the FG tool's overlay paints them. */
int test_level_colours(void) {
  namespace of = onion::overlay_fields;
  TEST_ASSERT_EQ_INT(0, static_cast<int>(of::level_rgb(69, of::kTempWarnC,
                                                      of::kTempHotC)));
  TEST_ASSERT_EQ_INT(static_cast<int>(of::kWarnRgb),
                     static_cast<int>(of::level_rgb(70, of::kTempWarnC,
                                                    of::kTempHotC)));
  TEST_ASSERT_EQ_INT(static_cast<int>(of::kHotRgb),
                     static_cast<int>(of::level_rgb(85, of::kTempWarnC,
                                                    of::kTempHotC)));
  TEST_ASSERT_EQ_INT(static_cast<int>(of::kWarnRgb),
                     static_cast<int>(of::level_rgb(89, of::kFanWarnPct,
                                                    of::kFanHotPct)));
  TEST_ASSERT_EQ_INT(static_cast<int>(of::kHotRgb),
                     static_cast<int>(of::level_rgb(90, of::kFanWarnPct,
                                                    of::kFanHotPct)));
  /* The sensor fallbacks need the sys record even with no Sys field shown. */
  TEST_ASSERT_TRUE(of::mask_needs_sensors(of::bit(of::kCpuTemp)));
  TEST_ASSERT_TRUE(of::mask_needs_sensors(of::bit(of::kFan)));
  TEST_ASSERT_TRUE(!of::mask_needs_sensors(of::bit(of::kFps)));
  return 0;
}

int test_record_layout_and_fields(void) {
  TEST_ASSERT_EQ_INT(ONION_SYS_STATS_BYTES,
                     static_cast<int>(sizeof(OnionSysStats)));
  OnionSysStats r = rec_from("fg=1 gens=- base=70000 out=99999");
  TEST_ASSERT_EQ_INT(fs::kGensUnknown, r.fg_gens);
  TEST_ASSERT_EQ_INT(0xFFFF, r.fg_base_x100); /* clamped, not wrapped */
  namespace of = onion::overlay_fields;
  TEST_ASSERT_STREQ("fg", of::kFields[of::kFg].id);
  TEST_ASSERT_STREQ("ups", of::kFields[of::kUps].id);
  /* FG shows nothing without a status file, so it is on by default. */
  TEST_ASSERT_TRUE(of::has(of::kDefaultBarMask, of::kFg));
  TEST_ASSERT_TRUE(!of::has(of::kDefaultBarMask, of::kUps));
  TEST_ASSERT_TRUE(of::has(of::kDefaultDetailMask, of::kFg));
  TEST_ASSERT_STREQ("apu_w", of::kFields[of::kApuW].id);
  TEST_ASSERT_STREQ("gpu_mhz", of::kFields[of::kGpuMhz].id);
  TEST_ASSERT_STREQ("fg_total", of::kFields[of::kFgTotal].id);
  TEST_ASSERT_STREQ("fg_real", of::kFields[of::kFgReal].id);
  /* The bar layout stays as it was; the detail layout shows them. */
  TEST_ASSERT_TRUE(!of::has(of::kDefaultBarMask, of::kApuW));
  TEST_ASSERT_TRUE(of::has(of::kDefaultDetailMask, of::kFgReal));
  TEST_ASSERT_STREQ("fg_gen", of::kFields[of::kFgGen].id);
  TEST_ASSERT_STREQ("hdr", of::kFields[of::kHdr].id);
  TEST_ASSERT_TRUE(of::has(of::kDefaultDetailMask, of::kFgGen));
  TEST_ASSERT_TRUE(of::has(of::kDefaultDetailMask, of::kHdr));
  TEST_ASSERT_TRUE(!of::has(of::kDefaultBarMask, of::kHdr));
  /* A record the daemon zeroes still says "unknown" only through the valid
   * bits; fill() writes 0xFF for what the line did not carry. */
  r = rec_from("fg=1");
  TEST_ASSERT_EQ_INT(fs::kByteUnknown, r.fg_hdr);
  TEST_ASSERT_EQ_INT(fs::kByteUnknown, r.fg_ul);
  return 0;
}

/* The daemon's own APU readings, PrefBar's formula. The buffer is the one
 * the 12-06 log printed (u64 words 0..13); PrefBar summed it to 28113 mW. */
int test_own_apu_sensors(void) {
  const uint64_t words[16] = {0x30c00001022ull, 0xab4000014c6ull,
                              0xaf8000003d0ull, 0x3ea0000389eull,
                              0x1a5d00003937ull, 0x1ab0000003dcull,
                              0, 0, 0, 0, 0, 0,
                              0xb3b000002f2dull, 0x2f000052fcull, 0, 0};
  uint32_t raw[32];
  std::memcpy(raw, words, sizeof(raw));
  TEST_ASSERT_EQ_INT(28, static_cast<int>(fs::soc_power_w(raw, 32)));
  TEST_ASSERT_EQ_INT(0, static_cast<int>(fs::soc_power_w(nullptr, 32)));
  TEST_ASSERT_EQ_INT(0, static_cast<int>(fs::soc_power_w(raw, 8)));
  uint32_t zero[32] = {};
  TEST_ASSERT_EQ_INT(0, static_cast<int>(fs::soc_power_w(zero, 32)));

  uint32_t dom[32] = {};
  dom[20] = 2230;
  TEST_ASSERT_EQ_INT(2230, static_cast<int>(fs::soc_gpu_mhz(dom, 32)));
  dom[20] = 7;
  TEST_ASSERT_EQ_INT(0, static_cast<int>(fs::soc_gpu_mhz(dom, 32)));
  TEST_ASSERT_EQ_INT(0, static_cast<int>(fs::soc_gpu_mhz(dom, 20)));
  return 0;
}

/* FRAME / REAL / GEN / FG / GPU TIME sit right after FPS and FT, PRIMS right
 * after DRAWS, everything else in registry order. */
int test_display_order(void) {
  namespace of = onion::overlay_fields;
  const of::Field *o = of::kDisplayOrder.f;
  TEST_ASSERT_EQ_INT(of::kFps, o[0]);
  TEST_ASSERT_EQ_INT(of::kFt, o[1]);
  TEST_ASSERT_EQ_INT(of::kFgTotal, o[2]);
  TEST_ASSERT_EQ_INT(of::kFgReal, o[3]);
  TEST_ASSERT_EQ_INT(of::kFgGen, o[4]);
  TEST_ASSERT_EQ_INT(of::kFg, o[5]);
  TEST_ASSERT_EQ_INT(of::kGpuMs, o[6]);
  TEST_ASSERT_TRUE(of::detail::display_order_is_permutation(of::kDisplayOrder));
  /* The rest keep their order, PRIMS following DRAWS. */
  int prev = -1;
  bool after_draws = false;
  for (int i = 7; i < of::kFieldCount; ++i) {
    if (after_draws) {
      TEST_ASSERT_EQ_INT(of::kPrims, o[i]);
      after_draws = false;
      continue;
    }
    TEST_ASSERT_TRUE(static_cast<int>(o[i]) > prev);
    prev = static_cast<int>(o[i]);
    after_draws = o[i] == of::kDraws;
  }
  return 0;
}

/* The stat-unit keys (design 6.1): the design's example line pinned whole. */
int test_rstat_example_line(void) {
  fs::Status st;
  TEST_ASSERT_TRUE(parse_str(
      "v=1 seq=812 fg=1 eng=mvfg gens=1 base=3824 out=7648 real=3824 "
      "total=7648 hz=11988 hdr=1 ul=0 ups=fsr4 rin=1920x1080 rout=2560x1440 "
      "draws=5123 dapx=0 prims=2345678 papx=3 gpu=2140 gb=85 gfg=360\n",
      &st));
  TEST_ASSERT_EQ_INT(5123, static_cast<int>(st.draws));
  TEST_ASSERT_EQ_INT(0, st.dapx);
  TEST_ASSERT_EQ_INT(2345678, static_cast<int>(st.prims));
  TEST_ASSERT_EQ_INT(3, st.papx);
  TEST_ASSERT_EQ_INT(2140, static_cast<int>(st.gpu_x100));
  TEST_ASSERT_EQ_INT(85, st.gb);
  TEST_ASSERT_EQ_INT(360, static_cast<int>(st.gfg_x100));

  OnionSysStats r;
  std::memset(&r, 0, sizeof(r));
  fs::fill(st, &r);
  TEST_ASSERT_EQ_INT(5123, static_cast<int>(r.draw_calls));
  TEST_ASSERT_EQ_INT(0, r.draw_submits);
  TEST_ASSERT_EQ_INT(0, r.draw_multi_pct);
  TEST_ASSERT_EQ_INT(fs::kDrawStateFgTool, r.draw_state);
  TEST_ASSERT_EQ_INT(static_cast<int>(ONION_SYS_DRAWS | ONION_SYS_PRIMS |
                                      ONION_SYS_GPU_MS),
                     static_cast<int>(fs::rstat_bits(r)));
  char buf[48];
  TEST_ASSERT_TRUE(fs::format_gpu_ms(r, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("21.4ms +3.6 FG", buf);
  TEST_ASSERT_TRUE(fs::format_prims(r, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("2.35M", buf);
  return 0;
}

/* What FSR4 build F4s4 writes (fork 2b7aa77, 12-06): prims / papx still "-". */
int test_rstat_f4s4_line(void) {
  OnionSysStats r = rec_from(
      "v=1 seq=40 fg=1 eng=mvfg gens=1 base=4000 out=8000 hz=11988 hdr=0 ul=0 "
      "ups=fsr4 rin=1920x1080 rout=2560x1440 draws=4870 dapx=7 prims=- "
      "papx=- gpu=1985 gb=30 gfg=412");
  TEST_ASSERT_EQ_INT(static_cast<int>(ONION_SYS_DRAWS | ONION_SYS_GPU_MS),
                     static_cast<int>(fs::rstat_bits(r)));
  TEST_ASSERT_EQ_INT(7, r.draw_multi_pct); /* overlay shows "~4870" */
  TEST_ASSERT_EQ_INT(fs::kByteUnknown, r.prim_apx_pct);
  char buf[48];
  /* Not GPU-bound: the span is only a ceiling. */
  TEST_ASSERT_TRUE(fs::format_gpu_ms(r, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("<19.9ms +4.1 FG", buf);
  TEST_ASSERT_TRUE(!fs::format_prims(r, buf, sizeof(buf)));

  /* GPU-bound unknown, no FG block. */
  r = rec_from("fg=0 gpu=2500 gb=- gfg=-");
  TEST_ASSERT_TRUE(fs::format_gpu_ms(r, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("25.0ms?", buf);
  /* Exactly 50 %: counted as GPU-bound. */
  r = rec_from("fg=0 gpu=2500 gb=50");
  TEST_ASSERT_TRUE(fs::format_gpu_ms(r, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("25.0ms", buf);
  return 0;
}

/* "-", missing, past the cap and garbage are all "not known"; a line without
 * the keys leaves the three fields hidden. */
int test_rstat_unknowns(void) {
  OnionSysStats r = rec_from(kSample);
  TEST_ASSERT_EQ_INT(0, static_cast<int>(fs::rstat_bits(r)));
  TEST_ASSERT_EQ_INT(0, r.draw_state);
  TEST_ASSERT_EQ_INT(fs::kByteUnknown, r.gpu_bound_pct);
  TEST_ASSERT_EQ_INT(fs::kByteUnknown, r.prim_apx_pct);

  r = rec_from("fg=1 draws=- dapx=- prims=- papx=- gpu=- gb=- gfg=-");
  TEST_ASSERT_EQ_INT(0, static_cast<int>(fs::rstat_bits(r)));

  fs::Status st;
  TEST_ASSERT_TRUE(parse_str("fg=1 draws=1000001 prims=4000000001 gpu=100001 "
                             "gfg=100001 dapx=101 papx=101 gb=101",
                             &st));
  TEST_ASSERT_EQ_INT(-1, static_cast<int>(st.draws));
  TEST_ASSERT_EQ_INT(-1, static_cast<int>(st.prims));
  TEST_ASSERT_EQ_INT(-1, static_cast<int>(st.gpu_x100));
  TEST_ASSERT_EQ_INT(-1, static_cast<int>(st.gfg_x100));
  TEST_ASSERT_EQ_INT(-1, st.dapx);
  TEST_ASSERT_EQ_INT(-1, st.papx);
  TEST_ASSERT_EQ_INT(-1, st.gb);
  /* The caps themselves are accepted. */
  TEST_ASSERT_TRUE(parse_str("fg=1 draws=1000000 prims=4000000000 gpu=100000",
                             &st));
  TEST_ASSERT_EQ_INT(1000000, static_cast<int>(st.draws));
  TEST_ASSERT_TRUE(st.prims == 4000000000ll);
  TEST_ASSERT_EQ_INT(100000, static_cast<int>(st.gpu_x100));
  /* 1000 ms does not fit the record: it saturates rather than wraps. */
  r = rec_from("fg=1 gpu=100000");
  TEST_ASSERT_EQ_INT(0xFFFF, r.gpu_ms_x100);

  TEST_ASSERT_TRUE(parse_str("fg=1 draws=12a gpu=-5 gb=x", &st));
  TEST_ASSERT_EQ_INT(-1, static_cast<int>(st.draws));
  TEST_ASSERT_EQ_INT(-1, static_cast<int>(st.gpu_x100));
  TEST_ASSERT_EQ_INT(-1, st.gb);

  /* Mostly guessed primitives: PRIMS hidden. */
  r = rec_from("fg=1 prims=2000000 papx=51");
  TEST_ASSERT_EQ_INT(0, static_cast<int>(r.prim_count));
  r = rec_from("fg=1 prims=2000000 papx=50");
  TEST_ASSERT_EQ_INT(2000000, static_cast<int>(r.prim_count));
  /* draws=0 is a value the writer sent, and is shown as such. */
  r = rec_from("fg=1 draws=0");
  TEST_ASSERT_EQ_INT(static_cast<int>(ONION_SYS_DRAWS),
                     static_cast<int>(fs::rstat_bits(r)));
  return 0;
}

int test_prims_text(void) {
  char buf[32];
  OnionSysStats r;
  std::memset(&r, 0, sizeof(r));
  r.prim_apx_pct = fs::kByteUnknown;
  const struct {
    uint32_t v;
    const char *want;
  } cases[] = {{845, "845"},           {999, "999"},
               {1000, "1K"},           {845000, "845K"},
               {999499, "999K"},       {999500, "1.00M"},
               {2345678, "2.35M"},     {4000000000u, "4000.00M"}};
  for (const auto &c : cases) {
    r.prim_count = c.v;
    TEST_ASSERT_TRUE(fs::format_prims(r, buf, sizeof(buf)));
    TEST_ASSERT_STREQ(c.want, buf);
  }
  r.prim_count = 2345678;
  r.prim_apx_pct = 4;
  TEST_ASSERT_TRUE(fs::format_prims(r, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("2.35M", buf);
  r.prim_apx_pct = 5;
  TEST_ASSERT_TRUE(fs::format_prims(r, buf, sizeof(buf)));
  TEST_ASSERT_STREQ("~2.35M", buf);
  r.prim_count = 0;
  TEST_ASSERT_TRUE(!fs::format_prims(r, buf, sizeof(buf)));
  /* A tiny buffer truncates without overrunning. */
  char tiny[4];
  r.prim_count = 2345678;
  TEST_ASSERT_TRUE(fs::format_prims(r, tiny, sizeof(tiny)));
  TEST_ASSERT_TRUE(std::strlen(tiny) < sizeof(tiny));
  r.gpu_ms_x100 = 2140;
  r.gpu_fg_ms_x100 = 360;
  r.gpu_bound_pct = 85;
  TEST_ASSERT_TRUE(fs::format_gpu_ms(r, tiny, sizeof(tiny)));
  TEST_ASSERT_TRUE(std::strlen(tiny) < sizeof(tiny));
  return 0;
}

/* The two new fields: ids, groups, off by default, read with the status
 * line. */
int test_rstat_fields(void) {
  namespace of = onion::overlay_fields;
  TEST_ASSERT_STREQ("gpu_ms", of::kFields[of::kGpuMs].id);
  TEST_ASSERT_STREQ("prims", of::kFields[of::kPrims].id);
  TEST_ASSERT_STREQ("GPU TIME", of::kFields[of::kGpuMs].detail_label);
  TEST_ASSERT_STREQ("PRIMS", of::kFields[of::kPrims].detail_label);
  TEST_ASSERT_TRUE(of::kFields[of::kGpuMs].group == of::Group::Perf);
  TEST_ASSERT_TRUE(of::kFields[of::kPrims].group == of::Group::Gpu);
  TEST_ASSERT_TRUE(!of::has(of::kDefaultBarMask, of::kGpuMs));
  TEST_ASSERT_TRUE(!of::has(of::kDefaultDetailMask, of::kGpuMs));
  TEST_ASSERT_TRUE(!of::has(of::kDefaultBarMask, of::kPrims));
  TEST_ASSERT_TRUE(!of::has(of::kDefaultDetailMask, of::kPrims));
  /* DRAWS is on the line again (own count off after the 12-07 reboots). */
  TEST_ASSERT_TRUE(of::has(of::kFgStatusFieldsMask, of::kDraws));
  TEST_ASSERT_TRUE(of::has(of::kFgStatusFieldsMask, of::kGpuMs));
  TEST_ASSERT_TRUE(of::has(of::kFgStatusFieldsMask, of::kPrims));
  TEST_ASSERT_TRUE(of::has(of::kFgStatusFieldsMask, of::kHdr));
  TEST_ASSERT_TRUE(!of::has(of::kFgStatusFieldsMask, of::kApuW));
  TEST_ASSERT_EQ_INT(51, of::kFieldCount);
  /* The record grew to 320 bytes under a new magic. */
  TEST_ASSERT_EQ_INT(320, static_cast<int>(sizeof(OnionSysStats)));
  TEST_ASSERT_EQ_INT(256, static_cast<int>(offsetof(OnionSysStats, prim_count)));
  TEST_ASSERT_EQ_INT(static_cast<int>(0x4F535932u),
                     static_cast<int>(ONION_SYS_STATS_MAGIC));
  return 0;
}

} // namespace

extern "C" int test_fg_status_suite(void) {
  int failures = 0;
  failures += onion_test_run("fg_status.contract_example",
                             test_parses_the_contract_example);
  failures +=
      onion_test_run("fg_status.dash_unknown", test_dash_and_unknown_keys);
  failures += onion_test_run("fg_status.needs_fg", test_rejects_lines_without_fg);
  failures += onion_test_run("fg_status.malformed",
                             test_malformed_values_are_skipped);
  failures += onion_test_run("fg_status.crlf_spaces", test_crlf_and_extra_spaces);
  failures += onion_test_run("fg_status.fresh_seq", test_fresh_while_seq_moves);
  failures += onion_test_run("fg_status.stale_seq", test_stale_when_seq_stops);
  failures +=
      onion_test_run("fg_status.stale_mtime", test_stale_when_mtime_is_old);
  failures += onion_test_run("fg_status.fg_text", test_fg_text);
  failures += onion_test_run("fg_status.ups_text", test_ups_text);
  failures += onion_test_run("fg_status.mvfg_f2_line", test_mvfg_f2_line);
  failures +=
      onion_test_run("fg_status.render_from_status", test_render_from_status);
  failures += onion_test_run("fg_status.sensor_line", test_sensor_line);
  failures += onion_test_run("fg_status.frames_prefer_measured",
                             test_frames_prefer_measured);
  failures += onion_test_run("fg_status.gen_and_hdr", test_gen_and_hdr);
  failures += onion_test_run("fg_status.f4s2_line", test_f4s2_line);
  failures += onion_test_run("fg_status.ups_apply_state", test_ups_apply_state);
  failures += onion_test_run("fg_status.level_colours", test_level_colours);
  failures +=
      onion_test_run("fg_status.layout", test_record_layout_and_fields);
  failures += onion_test_run("fg_status.own_apu", test_own_apu_sensors);
  failures += onion_test_run("fg_status.display_order", test_display_order);
  failures +=
      onion_test_run("fg_status.rstat_example_line", test_rstat_example_line);
  failures += onion_test_run("fg_status.rstat_f4s4_line", test_rstat_f4s4_line);
  failures += onion_test_run("fg_status.rstat_unknowns", test_rstat_unknowns);
  failures += onion_test_run("fg_status.prims_text", test_prims_text);
  failures += onion_test_run("fg_status.rstat_fields", test_rstat_fields);
  return failures;
}

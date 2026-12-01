/* OnionHEN Mod: PM4 command-stream scanner for the RENDER field.
 *
 * Synthetic DCB streams exercise viewport-scale and screen-scissor extraction,
 * INDIRECT_BUFFER following, the mode picker's aspect/width filter, and
 * rejection of non-PM4 input. No PS5 or GPU is involved. */
#include "test_harness.h"

#include <onion/pm4_scan.hpp>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <map>
#include <vector>

namespace {

namespace pm4 = onion::pm4;

uint32_t type3(uint32_t op, uint32_t nbody) {
  return (pm4::kType3 << pm4::kTypeShift) | (((nbody - 1) & 0x3FFFu) << 16) |
         ((op & 0xFFu) << 8);
}

uint32_t f32_bits(float f) {
  uint32_t b;
  std::memcpy(&b, &f, sizeof(b));
  return b;
}

/* Append SET_CONTEXT_REG(base, vals...). */
void set_ctx(std::vector<uint32_t> &s, uint32_t base,
             std::initializer_list<uint32_t> vals) {
  s.push_back(type3(pm4::kOpSetContextReg, 1 + vals.size()));
  s.push_back(base);
  for (uint32_t v : vals)
    s.push_back(v);
}

void emit_draw(std::vector<uint32_t> &s) {
  s.push_back(type3(0x2D /* DRAW_INDEX_AUTO */, 2));
  s.push_back(3u); /* index count */
  s.push_back(0u); /* draw initiator */
}

void emit_ib(std::vector<uint32_t> &s, uint64_t va, uint32_t size_dwords) {
  s.push_back(type3(pm4::kOpIndirectBuffer, 3));
  s.push_back(static_cast<uint32_t>(va & 0xFFFFFFFFu));
  s.push_back(static_cast<uint32_t>((va >> 32) & 0xFFFFu));
  s.push_back(size_dwords & 0xFFFFFu);
}

/* Reader over a set of buffers placed at fixed VAs. */
struct MapReader {
  std::map<uint64_t, std::vector<uint32_t>> *bufs;
  bool operator()(uint64_t va, uint32_t *out, uint32_t n) const {
    for (const auto &kv : *bufs) {
      const uint64_t base = kv.first;
      const uint64_t end = base + kv.second.size() * 4u;
      if (va >= base && va + static_cast<uint64_t>(n) * 4u <= end) {
        std::memcpy(out, kv.second.data() + (va - base) / 4u, n * 4u);
        return true;
      }
    }
    return false;
  }
};

bool has_vote(const pm4::ScanResult &r, uint16_t w, uint16_t h, uint8_t src) {
  for (const auto &v : r.votes)
    if (v.w == w && v.h == h && v.src == src)
      return true;
  return false;
}

int test_pm4_scissor_vote() {
  std::map<uint64_t, std::vector<uint32_t>> bufs;
  std::vector<uint32_t> &s = bufs[0x1000];
  /* screen scissor BR = (h<<16)|w => 1920x1080 */
  set_ctx(s, pm4::kRegScreenScissorBr, {(1080u << 16) | 1920u});
  emit_draw(s);

  pm4::ScanConfig cfg;
  pm4::ScanResult res;
  pm4::scan(0x1000, static_cast<uint32_t>(s.size()), cfg, res, MapReader{&bufs});

  TEST_ASSERT_TRUE(res.valid_pm4);
  TEST_ASSERT_EQ_INT(1, static_cast<int>(res.draws));
  TEST_ASSERT_TRUE(has_vote(res, 1920, 1080, /*src=*/1));
  return 0;
}

int test_pm4_viewport_vote() {
  std::map<uint64_t, std::vector<uint32_t>> bufs;
  std::vector<uint32_t> &s = bufs[0x2000];
  /* XSCALE=960 (w=1920), XOFFSET ignored, YSCALE=-540 (h=1080, sign flipped) */
  set_ctx(s, pm4::kRegVportXScale,
          {f32_bits(960.0f), f32_bits(960.0f), f32_bits(-540.0f)});
  emit_draw(s);

  pm4::ScanConfig cfg;
  pm4::ScanResult res;
  pm4::scan(0x2000, static_cast<uint32_t>(s.size()), cfg, res, MapReader{&bufs});

  TEST_ASSERT_TRUE(res.valid_pm4);
  TEST_ASSERT_TRUE(has_vote(res, 1920, 1080, /*src=*/2));
  return 0;
}

int test_pm4_indirect_buffer() {
  std::map<uint64_t, std::vector<uint32_t>> bufs;
  /* child IB holds the scissor + draw */
  std::vector<uint32_t> &child = bufs[0x50000];
  set_ctx(child, pm4::kRegScreenScissorBr, {(720u << 16) | 1280u});
  emit_draw(child);
  const uint32_t child_sz = static_cast<uint32_t>(child.size());

  std::vector<uint32_t> &root = bufs[0x1000];
  /* a NOP-ish reg write so the root alone has >=2 type-3 packets */
  set_ctx(root, pm4::kRegScreenScissorTl, {0u});
  emit_ib(root, 0x50000, child_sz);

  pm4::ScanConfig cfg;
  pm4::ScanResult res;
  pm4::scan(0x1000, static_cast<uint32_t>(root.size()), cfg, res,
            MapReader{&bufs});

  TEST_ASSERT_TRUE(res.valid_pm4);
  TEST_ASSERT_TRUE(res.ib_follows >= 1u);
  TEST_ASSERT_EQ_INT(1, static_cast<int>(res.draws));
  TEST_ASSERT_TRUE(has_vote(res, 1280, 720, /*src=*/1));
  return 0;
}

int test_pm4_pick_prefers_matching_aspect() {
  /* A higher-voted but wrong-aspect candidate must lose to the 16:9 one. */
  pm4::ScanResult res;
  res.votes.push_back(pm4::VoteEntry{1280, 1080, 9u, 1}); /* ~1.19, wrong */
  res.votes.push_back(pm4::VoteEntry{1920, 1080, 4u, 1}); /* 16:9, right */
  /* pick_mode expects votes pre-sorted by count desc (scan() does this). */
  uint16_t w = 0, h = 0;
  TEST_ASSERT_TRUE(pm4::pick_mode(res, 3840, 2160, &w, &h));
  TEST_ASSERT_EQ_INT(1920, static_cast<int>(w));
  TEST_ASSERT_EQ_INT(1080, static_cast<int>(h));
  return 0;
}

int test_pm4_pick_rejects_wider_than_output() {
  pm4::ScanResult res;
  /* Only candidate is wider than the output mode: implausible as render res. */
  res.votes.push_back(pm4::VoteEntry{5120, 2880, 10u, 2});
  uint16_t w = 0, h = 0;
  /* Falls back to the most-voted of any kind rather than returning false. */
  TEST_ASSERT_TRUE(pm4::pick_mode(res, 3840, 2160, &w, &h));
  TEST_ASSERT_EQ_INT(5120, static_cast<int>(w));
  return 0;
}

int test_pm4_rejects_garbage() {
  std::map<uint64_t, std::vector<uint32_t>> bufs;
  std::vector<uint32_t> &s = bufs[0x1000];
  for (int i = 0; i < 32; ++i)
    s.push_back(0xDEADBEEFu + static_cast<uint32_t>(i));

  pm4::ScanConfig cfg;
  pm4::ScanResult res;
  pm4::scan(0x1000, static_cast<uint32_t>(s.size()), cfg, res, MapReader{&bufs});

  TEST_ASSERT_TRUE(!res.valid_pm4);
  TEST_ASSERT_EQ_INT(0, static_cast<int>(res.draws));
  uint16_t w = 0, h = 0;
  TEST_ASSERT_TRUE(!pm4::pick_mode(res, 3840, 2160, &w, &h));
  return 0;
}

int test_pm4_missing_buffer_is_safe() {
  /* IB points at an unmapped VA: the reader fails, no draw, no crash. */
  std::map<uint64_t, std::vector<uint32_t>> bufs;
  std::vector<uint32_t> &root = bufs[0x1000];
  set_ctx(root, pm4::kRegScreenScissorTl, {0u});
  emit_ib(root, 0x90000, 16u); /* nothing mapped there */

  pm4::ScanConfig cfg;
  pm4::ScanResult res;
  pm4::scan(0x1000, static_cast<uint32_t>(root.size()), cfg, res,
            MapReader{&bufs});

  TEST_ASSERT_TRUE(res.valid_pm4);
  TEST_ASSERT_EQ_INT(0, static_cast<int>(res.draws));
  return 0;
}

int test_pm4_partial_read_overlong_size() {
  /* One mapped page, but the size guess runs four pages past it (the next
   * page is unmapped). The readable prefix must still be scanned. */
  std::map<uint64_t, std::vector<uint32_t>> bufs;
  std::vector<uint32_t> &s = bufs[0x10000];
  set_ctx(s, pm4::kRegScreenScissorBr, {(1440u << 16) | 2560u});
  emit_draw(s);
  while (s.size() < 1024u)
    s.push_back(0x80000000u); /* type-2 filler up to the page end */

  pm4::ScanConfig cfg;
  pm4::ScanResult res;
  pm4::scan(0x10000, 4096u, cfg, res, MapReader{&bufs});

  TEST_ASSERT_TRUE(res.valid_pm4);
  TEST_ASSERT_EQ_INT(1, static_cast<int>(res.draws));
  TEST_ASSERT_TRUE(has_vote(res, 2560, 1440, /*src=*/1));
  return 0;
}

int test_pm4_find_ibs_in_ring() {
  /* A ring snapshot: zero fill, kernel-ish noise, then two IB packets as
   * libSceAgcDriver builds them {0xC0023F00, lo, hi16, size} (one chained). */
  std::vector<uint32_t> ring(256, 0u);
  ring[3] = 0xC0023F00u; /* truncated look-alike: target in page 0 */
  ring[4] = 0x00000010u;
  ring[5] = 0u;
  ring[6] = 8u;
  std::vector<uint32_t> pk;
  emit_ib(pk, 0x0000000203A40000ull, 0x1234u);
  std::copy(pk.begin(), pk.end(), ring.begin() + 40);
  pk.clear();
  emit_ib(pk, 0x0000000210000100ull, 0x80u);
  pk[3] |= pm4::kIbChainBit;
  std::copy(pk.begin(), pk.end(), ring.begin() + 200);

  std::vector<pm4::IbRef> ibs;
  pm4::find_ibs(ring.data(), static_cast<uint32_t>(ring.size()), ibs, 16);
  TEST_ASSERT_EQ_INT(2, static_cast<int>(ibs.size()));
  TEST_ASSERT_EQ_INT(40, static_cast<int>(ibs[0].pos));
  TEST_ASSERT_TRUE(ibs[0].va == 0x0000000203A40000ull);
  TEST_ASSERT_EQ_INT(0x1234, static_cast<int>(ibs[0].size));
  TEST_ASSERT_TRUE(!ibs[0].chain);
  TEST_ASSERT_EQ_INT(200, static_cast<int>(ibs[1].pos));
  TEST_ASSERT_TRUE(ibs[1].chain);
  TEST_ASSERT_EQ_INT(0x80, static_cast<int>(ibs[1].size));
  return 0;
}

int test_pm4_chain_does_not_nest() {
  /* root -> CHAIN -> part2 -> CHAIN -> part3 (draw). With max_ib_depth 0 a
   * nested IB would be skipped, but chained parts are one logical buffer. */
  std::map<uint64_t, std::vector<uint32_t>> bufs;
  std::vector<uint32_t> &p3 = bufs[0x30000];
  set_ctx(p3, pm4::kRegScreenScissorTl, {0u});
  emit_draw(p3);
  std::vector<uint32_t> &p2 = bufs[0x20000];
  set_ctx(p2, pm4::kRegScreenScissorBr, {(1260u << 16) | 2240u});
  emit_ib(p2, 0x30000, static_cast<uint32_t>(p3.size()));
  p2.back() |= pm4::kIbChainBit;
  std::vector<uint32_t> &root = bufs[0x1000];
  set_ctx(root, pm4::kRegScreenScissorTl, {0u});
  emit_ib(root, 0x20000, static_cast<uint32_t>(p2.size()));
  root.back() |= pm4::kIbChainBit;

  pm4::ScanConfig cfg;
  cfg.max_ib_depth = 0;
  pm4::ScanResult res;
  pm4::scan(0x1000, static_cast<uint32_t>(root.size()), cfg, res,
            MapReader{&bufs});

  TEST_ASSERT_TRUE(res.valid_pm4);
  TEST_ASSERT_EQ_INT(2, static_cast<int>(res.ib_chains));
  TEST_ASSERT_EQ_INT(0, static_cast<int>(res.ib_follows));
  TEST_ASSERT_EQ_INT(1, static_cast<int>(res.draws));
  /* scissor set in part 2 is still in effect at the draw in part 3 */
  TEST_ASSERT_TRUE(has_vote(res, 2240, 1260, /*src=*/1));
  TEST_ASSERT_EQ_INT(1, static_cast<int>(res.op_hist[0x2D]));
  return 0;
}

int test_pm4_multi_root_accumulates() {
  /* A garbage root followed by a real DCB in the same result: the bad one must
   * not clear valid_pm4, and votes add up across roots. */
  std::map<uint64_t, std::vector<uint32_t>> bufs;
  std::vector<uint32_t> &bad = bufs[0x1000];
  for (int i = 0; i < 16; ++i)
    bad.push_back(0x12345678u);
  std::vector<uint32_t> &good = bufs[0x8000];
  set_ctx(good, pm4::kRegScreenScissorBr, {(1080u << 16) | 1920u});
  emit_draw(good);
  emit_draw(good);

  pm4::ScanConfig cfg;
  pm4::ScanResult res;
  pm4::scan(0x1000, static_cast<uint32_t>(bad.size()), cfg, res,
            MapReader{&bufs});
  pm4::scan(0x8000, static_cast<uint32_t>(good.size()), cfg, res,
            MapReader{&bufs});
  pm4::scan(0x8000, static_cast<uint32_t>(good.size()), cfg, res,
            MapReader{&bufs});

  TEST_ASSERT_TRUE(res.valid_pm4);
  TEST_ASSERT_EQ_INT(2, static_cast<int>(res.roots_ok));
  TEST_ASSERT_EQ_INT(4, static_cast<int>(res.draws));
  TEST_ASSERT_TRUE(!res.votes.empty());
  TEST_ASSERT_EQ_INT(4, static_cast<int>(res.votes.front().count));
  return 0;
}

} // namespace

extern "C" int test_pm4_scan_suite(void) {
  int failures = 0;
  failures += onion_test_run("pm4_scan.scissor_vote", test_pm4_scissor_vote);
  failures += onion_test_run("pm4_scan.viewport_vote", test_pm4_viewport_vote);
  failures +=
      onion_test_run("pm4_scan.indirect_buffer", test_pm4_indirect_buffer);
  failures += onion_test_run("pm4_scan.pick_aspect",
                             test_pm4_pick_prefers_matching_aspect);
  failures += onion_test_run("pm4_scan.pick_width",
                             test_pm4_pick_rejects_wider_than_output);
  failures += onion_test_run("pm4_scan.rejects_garbage", test_pm4_rejects_garbage);
  failures += onion_test_run("pm4_scan.missing_buffer",
                             test_pm4_missing_buffer_is_safe);
  failures += onion_test_run("pm4_scan.partial_read",
                             test_pm4_partial_read_overlong_size);
  failures += onion_test_run("pm4_scan.find_ibs", test_pm4_find_ibs_in_ring);
  failures +=
      onion_test_run("pm4_scan.chain_no_nest", test_pm4_chain_does_not_nest);
  failures += onion_test_run("pm4_scan.multi_root",
                             test_pm4_multi_root_accumulates);
  return failures;
}

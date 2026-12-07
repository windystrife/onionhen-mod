/* OnionHEN Mod: DRAWS read from the title's command stream by the daemon
 * (onion/draw_scan.hpp + onion/pm4_count.h).
 *
 * A synthetic "title memory" holds a complete frame (kick -> 2 segments), a
 * frame still being recorded and a stale frame whose kick slot was reused.
 * Scanning it for CHAIN links, picking the heads and walking them must give
 * the complete frame's draws as the maximum. No PS5 involved. */
#include "test_harness.h"

#include <onion/draw_scan.hpp>
#include <onion/pm4_count.h>

#include <cstdint>
#include <map>
#include <vector>

namespace {

namespace ds = onion::draw_scan;

uint32_t type3(uint32_t op, uint32_t nbody) {
  return (ONION_PM4_TYPE3 << 30) | (((nbody - 1) & 0x3FFFu) << 16) |
         ((op & 0xFFu) << 8);
}

void emit(std::vector<uint32_t> &s, uint32_t op, uint32_t nbody) {
  s.push_back(type3(op, nbody));
  for (uint32_t i = 0; i < nbody; ++i)
    s.push_back(0u);
}

void emit_ib(std::vector<uint32_t> &s, uint64_t va, uint32_t dwords,
             bool chain) {
  s.push_back(type3(ONION_PM4_OP_INDIRECT_BUFFER, 3));
  s.push_back(static_cast<uint32_t>(va & 0xFFFFFFFFu));
  s.push_back(static_cast<uint32_t>((va >> 32) & 0xFFFFu));
  s.push_back((dwords & ONION_PM4_IB_SIZE_MASK) |
              (chain ? ONION_PM4_IB_CHAIN_BIT : 0u));
}

/* Buffers by base VA. */
std::map<uint64_t, std::vector<uint32_t>> g_mem;

const uint32_t *resolve(void *, uint64_t va, uint32_t want, uint32_t *avail) {
  auto it = g_mem.upper_bound(va);
  if (it == g_mem.begin())
    return nullptr;
  --it;
  const uint64_t off = (va - it->first) / 4u;
  if (off >= it->second.size())
    return nullptr;
  const uint64_t left = it->second.size() - off;
  *avail = static_cast<uint32_t>(left < want ? left : want);
  return it->second.data() + off;
}

uint32_t size_of(uint64_t va) { return static_cast<uint32_t>(g_mem[va].size()); }

int test_decode_chain() {
  std::vector<uint32_t> s;
  emit_ib(s, 0x104b600000ull, 0x40, true);
  uint64_t t = 0;
  uint32_t d = 0;
  TEST_ASSERT_TRUE(ds::decode_chain(s.data(), &t, &d));
  TEST_ASSERT_EQ_U64(0x104b600000ull, t);
  TEST_ASSERT_EQ_INT(0x40, d);
  s[0] |= 2u; /* compute shader-type bit */
  TEST_ASSERT_TRUE(ds::decode_chain(s.data(), &t, &d));
  s.clear();
  emit_ib(s, 0x104b600000ull, 0x40, false); /* nested, not a chain */
  TEST_ASSERT_TRUE(!ds::decode_chain(s.data(), &t, &d));
  s.clear();
  emit_ib(s, 0x104b600002ull, 0x40, true); /* misaligned */
  TEST_ASSERT_TRUE(!ds::decode_chain(s.data(), &t, &d));
  s.clear();
  emit_ib(s, 0, 0x40, true); /* chain to 0: the end of a frame */
  TEST_ASSERT_TRUE(!ds::decode_chain(s.data(), &t, &d));
  s.clear();
  emit_ib(s, 0x104b600000ull, 0, true); /* empty */
  TEST_ASSERT_TRUE(!ds::decode_chain(s.data(), &t, &d));
  s.clear();
  emit_ib(s, 0x104b600000ull, 0x40, true);
  s[2] = 0x10000u; /* high dword past 16 bits */
  TEST_ASSERT_TRUE(!ds::decode_chain(s.data(), &t, &d));
  return 0;
}

int test_find_links_edges() {
  std::vector<uint32_t> s = {0xDEADBEEFu, 0xC0023F00u}; /* junk + bare header */
  emit(s, 0x10, 1);
  emit_ib(s, 0x20000000ull, 8, true);
  emit_ib(s, 0x30000000ull, 8, false);
  emit_ib(s, 0x40000000ull, 8, true);
  s.pop_back(); /* last packet cut by the block end */
  std::vector<ds::Link> out;
  TEST_ASSERT_EQ_INT(1, static_cast<int>(ds::find_links(0x1000, s.data(), s.size(), out, 16)));
  TEST_ASSERT_EQ_U64(0x20000000ull, out[0].target);
  TEST_ASSERT_EQ_U64(0x1000u + 4u * 4u, out[0].src);
  /* cap */
  std::vector<uint32_t> two;
  emit_ib(two, 0x20000000ull, 8, true);
  emit_ib(two, 0x20000100ull, 8, true);
  std::vector<ds::Link> capped;
  TEST_ASSERT_EQ_INT(1, static_cast<int>(ds::find_links(0, two.data(), two.size(), capped, 1)));
  return 0;
}

int test_target_index() {
  std::vector<ds::Link> l = {
      {0x0, 0x1000, 0x100}, /* [0x1000, 0x1400) */
      {0x0, 0x1100, 0x10},  /* nested */
      {0x0, 0x5000, 0x4},   /* [0x5000, 0x5010) */
  };
  ds::TargetIndex idx;
  idx.build(l);
  TEST_ASSERT_TRUE(!idx.contains(0xFFC));
  TEST_ASSERT_TRUE(idx.contains(0x1000));
  TEST_ASSERT_TRUE(idx.contains(0x13FC));
  TEST_ASSERT_TRUE(!idx.contains(0x1400)); /* after the nested one ended */
  TEST_ASSERT_TRUE(idx.contains(0x500C));
  TEST_ASSERT_TRUE(!idx.contains(0x5010));
  return 0;
}

int test_median3() {
  const uint32_t a[3] = {4407, 120, 3900};
  TEST_ASSERT_EQ_INT(3900, static_cast<int>(ds::median3(a, 3)));
  TEST_ASSERT_EQ_INT(4407, static_cast<int>(ds::median3(a, 2)));
  TEST_ASSERT_EQ_INT(4407, static_cast<int>(ds::median3(a, 1)));
  TEST_ASSERT_EQ_INT(0, static_cast<int>(ds::median3(a, 0)));
  return 0;
}

/* Kick -> S1 -> S2 (complete, 5 draws), kick2 -> S3 ending in a chain to 0
 * (being recorded, 1 draw), and S1b -> S2b whose kick is gone (stale, 2
 * draws in S2b). The heads are kick, kick2 and S1b; the most draws is 5. */
int test_frame_heads_and_walk() {
  g_mem.clear();
  const uint64_t kKick = 0x104b5000a0ull, kKick2 = 0x104b500120ull;
  const uint64_t kS1 = 0x104c000000ull, kS2 = 0x104c010000ull;
  const uint64_t kS3 = 0x104c020000ull;
  const uint64_t kS1b = 0x104c030000ull, kS2b = 0x104c040000ull;

  std::vector<uint32_t> s2;
  emit(s2, 0x2D, 2); /* DRAW_INDEX_AUTO */
  emit(s2, 0x24, 4); /* DRAW_INDIRECT */
  emit(s2, 0x15, 3); /* dispatch */
  g_mem[kS2] = s2;
  std::vector<uint32_t> s1;
  emit(s1, 0x2D, 2);
  emit(s1, 0x26, 1); /* INDEX_BASE: not a draw */
  emit(s1, 0x25, 4);
  emit(s1, 0x27, 4);
  emit_ib(s1, kS2, size_of(kS2), true);
  g_mem[kS1] = s1;
  std::vector<uint32_t> kick;
  emit(kick, 0x10, 1); /* NOP-ish preamble */
  emit(kick, 0x49, 4);
  emit_ib(kick, kS1, size_of(kS1), true);
  g_mem[kKick] = kick;

  std::vector<uint32_t> s3;
  emit(s3, 0x2D, 2);
  emit_ib(s3, 0, 16, true); /* not patched yet */
  g_mem[kS3] = s3;
  std::vector<uint32_t> kick2;
  emit(kick2, 0x10, 1);
  emit_ib(kick2, kS3, size_of(kS3), true);
  g_mem[kKick2] = kick2;

  std::vector<uint32_t> s2b;
  emit(s2b, 0x2D, 2);
  emit(s2b, 0x2D, 2);
  g_mem[kS2b] = s2b;
  std::vector<uint32_t> s1b;
  emit(s1b, 0x10, 1);
  emit_ib(s1b, kS2b, size_of(kS2b), true);
  g_mem[kS1b] = s1b;

  std::vector<ds::Link> links;
  for (const auto &kv : g_mem)
    ds::find_links(kv.first, kv.second.data(), kv.second.size(), links, 64);
  TEST_ASSERT_EQ_INT(4, static_cast<int>(links.size())); /* kick, S1, kick2, S1b */

  ds::TargetIndex idx;
  idx.build(links);
  const std::vector<ds::Link> heads = ds::find_heads(links, idx);
  TEST_ASSERT_EQ_INT(3, static_cast<int>(heads.size()));

  uint32_t best = 0;
  uint64_t best_src = 0;
  for (const ds::Link &h : heads) {
    onion_pm4_counts c{};
    TEST_ASSERT_EQ_INT(1, onion_pm4_count(h.target, h.dwords, 0, resolve, nullptr, &c));
    if (c.draws > best) {
      best = c.draws;
      best_src = h.src;
    }
    if (h.target == kS1) {
      TEST_ASSERT_EQ_INT(5, static_cast<int>(c.draws));
      TEST_ASSERT_EQ_INT(1, static_cast<int>(c.dispatches));
      TEST_ASSERT_EQ_INT(1, static_cast<int>(c.ib_chains));
    } else if (h.target == kS3) {
      TEST_ASSERT_EQ_INT(1, static_cast<int>(c.draws));
    } else {
      TEST_ASSERT_EQ_U64(kS2b, h.target);
      TEST_ASSERT_EQ_INT(2, static_cast<int>(c.draws));
    }
  }
  TEST_ASSERT_EQ_INT(5, static_cast<int>(best));
  TEST_ASSERT_TRUE(best_src >= kKick && best_src < kKick + 4u * size_of(kKick));
  return 0;
}

int test_looks_pm4() {
  /* A command stream: SET_SH_REG x4, a draw, a release. */
  std::vector<uint32_t> s;
  for (int i = 0; i < 4; ++i)
    emit(s, 0x76, 3);
  emit(s, 0x2D, 2);
  emit(s, 0x49, 6);
  TEST_ASSERT_TRUE(ds::looks_pm4(s.data(), s.size()));
  /* Sampled from inside a packet body: a later start still parses. */
  std::vector<uint32_t> mid(s.begin() + 2, s.end());
  for (int i = 0; i < 4; ++i)
    emit(mid, 0x76, 3);
  TEST_ASSERT_TRUE(ds::looks_pm4(mid.data(), mid.size()));
  /* Too few packets. */
  std::vector<uint32_t> few;
  emit(few, 0x76, 3);
  emit(few, 0x2D, 2);
  TEST_ASSERT_TRUE(!ds::looks_pm4(few.data(), few.size()));
  /* Zeros, all-ones, floats, a counter: never. */
  std::vector<uint32_t> z(128, 0u), ff(128, 0xFFFFFFFFu), fl(128), ctr(128);
  for (size_t i = 0; i < 128; ++i) {
    fl[i] = 0x3F800000u + static_cast<uint32_t>(i) * 0x1000u; /* 1.0f.. */
    ctr[i] = 0xC0000000u + static_cast<uint32_t>(i);
  }
  TEST_ASSERT_TRUE(!ds::looks_pm4(z.data(), z.size()));
  TEST_ASSERT_TRUE(!ds::looks_pm4(ff.data(), ff.size()));
  TEST_ASSERT_TRUE(!ds::looks_pm4(fl.data(), fl.size()));
  TEST_ASSERT_TRUE(!ds::looks_pm4(ctr.data(), ctr.size()));
  return 0;
}

} // namespace

extern "C" int test_draw_scan_suite(void) {
  int failures = 0;
  failures += onion_test_run("draw_scan.decode_chain", test_decode_chain);
  failures += onion_test_run("draw_scan.find_links_edges", test_find_links_edges);
  failures += onion_test_run("draw_scan.target_index", test_target_index);
  failures += onion_test_run("draw_scan.median3", test_median3);
  failures += onion_test_run("draw_scan.looks_pm4", test_looks_pm4);
  failures += onion_test_run("draw_scan.frame_heads_and_walk",
                             test_frame_heads_and_walk);
  return failures;
}

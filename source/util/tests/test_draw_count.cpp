/* OnionHEN Mod: PM4 draw counter (DRAWS field) and the per-frame rate.
 *
 * Synthetic command streams exercise the settled opcode set, nested
 * INDIRECT_BUFFER, CHAIN, the dword budget, the depth limit and an IB target
 * the resolver refuses. The rate tests drive a synthetic timeline of the
 * counters the PRX publishes. No PS5 and no GPU is involved. */
#include "test_harness.h"

#include <onion/draw_rate.hpp>
#include <onion/pm4_count.h>

#include <cstdint>
#include <cstring>
#include <map>
#include <vector>

namespace {

constexpr uint64_t kSec = 1000000000ull;

uint32_t type3(uint32_t op, uint32_t nbody) {
  return (ONION_PM4_TYPE3 << 30) | (((nbody - 1) & 0x3FFFu) << 16) |
         ((op & 0xFFu) << 8);
}

/* A type-3 packet with @nbody zero body dwords. */
void emit(std::vector<uint32_t> &s, uint32_t op, uint32_t nbody) {
  s.push_back(type3(op, nbody));
  for (uint32_t i = 0; i < nbody; ++i)
    s.push_back(0u);
}

void emit_ib(std::vector<uint32_t> &s, uint64_t va, uint32_t dwords,
             bool chain = false) {
  s.push_back(type3(ONION_PM4_OP_INDIRECT_BUFFER, 3));
  s.push_back(static_cast<uint32_t>(va & 0xFFFFFFFFu));
  s.push_back(static_cast<uint32_t>((va >> 32) & 0xFFFFu));
  s.push_back((dwords & ONION_PM4_IB_SIZE_MASK) |
              (chain ? ONION_PM4_IB_CHAIN_BIT : 0u));
}

/* Two leading packets so onion_pm4_looks_like() accepts the buffer. */
void emit_preamble(std::vector<uint32_t> &s) {
  emit(s, 0x10 /* NOP */, 1);
  emit(s, 0x69 /* SET_CONTEXT_REG */, 2);
}

struct Map {
  std::map<uint64_t, std::vector<uint32_t>> bufs;
  /* VAs the resolver pretends are unmapped even when a buffer exists. */
  std::map<uint64_t, bool> refuse;
};

const uint32_t *resolve(void *ctx, uint64_t va, uint32_t want,
                        uint32_t *avail) {
  Map *m = static_cast<Map *>(ctx);
  *avail = 0;
  if (m->refuse.count(va) != 0)
    return nullptr;
  for (auto &kv : m->bufs) {
    const uint64_t base = kv.first;
    const uint64_t end = base + kv.second.size() * 4u;
    if (va >= base && va < end) {
      const uint64_t off = (va - base) / 4u;
      uint64_t have = kv.second.size() - off;
      if (have > want)
        have = want;
      *avail = static_cast<uint32_t>(have);
      return kv.second.data() + off;
    }
  }
  return nullptr;
}

int count(Map &m, uint64_t va, uint32_t dwords, onion_pm4_counts *out,
          uint32_t budget = 0) {
  return onion_pm4_count(va, dwords, budget, resolve, &m, out);
}

/* ---- the opcode set ----------------------------------------------------- */

int test_draw_opcode_set() {
  Map m;
  std::vector<uint32_t> s;
  emit_preamble(s);
  /* draws */
  emit(s, 0x24, 3); /* DRAW_INDIRECT */
  emit(s, 0x25, 3); /* DRAW_INDEX_INDIRECT */
  emit(s, 0x27, 4); /* DRAW_INDEX_2 */
  emit(s, 0x2D, 2); /* DRAW_INDEX_AUTO */
  emit(s, 0x35, 2); /* DRAW_INDEX_OFFSET_2 */
  /* state packets the first hand count mistook for draws */
  emit(s, 0x26, 2); /* INDEX_BASE */
  emit(s, 0x2F, 1); /* NUM_INSTANCES */
  emit(s, 0x34, 4); /* STRMOUT_BUFFER_UPDATE */
  emit(s, 0x36, 1); /* DRAW_PREAMBLE */
  emit(s, 0x13, 1); /* INDEX_BUFFER_SIZE */
  emit(s, 0x11, 2); /* SET_BASE */
  /* compute */
  emit(s, 0x15, 3); /* DISPATCH_DIRECT */
  emit(s, 0x16, 3); /* DISPATCH_INDIRECT */
  m.bufs[0x10000] = s;

  onion_pm4_counts c;
  TEST_ASSERT_TRUE(count(m, 0x10000, static_cast<uint32_t>(s.size()), &c) == 1);
  TEST_ASSERT_TRUE(c.valid != 0);
  TEST_ASSERT_EQ_INT(5, static_cast<int>(c.draws));
  TEST_ASSERT_EQ_INT(0, static_cast<int>(c.multi));
  TEST_ASSERT_EQ_INT(2, static_cast<int>(c.dispatches));
  TEST_ASSERT_EQ_INT(0, static_cast<int>(c.resync));
  return 0;
}

int test_multi_draw_is_flagged() {
  Map m;
  std::vector<uint32_t> s;
  emit_preamble(s);
  emit(s, 0x2D, 2); /* exact */
  emit(s, 0x2C, 6); /* DRAW_INDIRECT_MULTI */
  emit(s, 0x38, 6); /* DRAW_INDEX_INDIRECT_MULTI */
  m.bufs[0x20000] = s;

  onion_pm4_counts c;
  TEST_ASSERT_TRUE(count(m, 0x20000, static_cast<uint32_t>(s.size()), &c) == 1);
  TEST_ASSERT_EQ_INT(3, static_cast<int>(c.draws));
  TEST_ASSERT_EQ_INT(2, static_cast<int>(c.multi));
  return 0;
}

/* ---- indirect buffers --------------------------------------------------- */

int test_follows_nested_ib() {
  Map m;
  std::vector<uint32_t> child;
  emit_preamble(child);
  emit(child, 0x2D, 2);
  emit(child, 0x2D, 2);
  m.bufs[0x40000] = child;

  std::vector<uint32_t> root;
  emit_preamble(root);
  emit(root, 0x2D, 2);
  emit_ib(root, 0x40000, static_cast<uint32_t>(child.size()));
  emit(root, 0x2D, 2); /* reached after the nested buffer returns */
  m.bufs[0x30000] = root;

  onion_pm4_counts c;
  TEST_ASSERT_TRUE(count(m, 0x30000, static_cast<uint32_t>(root.size()), &c) ==
                   1);
  TEST_ASSERT_EQ_INT(4, static_cast<int>(c.draws));
  TEST_ASSERT_EQ_INT(1, static_cast<int>(c.ib_follows));
  TEST_ASSERT_EQ_INT(0, static_cast<int>(c.ib_chains));
  return 0;
}

int test_chain_continues_without_nesting() {
  Map m;
  std::vector<uint32_t> second;
  emit_preamble(second);
  emit(second, 0x2D, 2);
  m.bufs[0x60000] = second;

  std::vector<uint32_t> root;
  emit_preamble(root);
  emit(root, 0x2D, 2);
  emit_ib(root, 0x60000, static_cast<uint32_t>(second.size()), /*chain=*/true);
  emit(root, 0x2D, 2); /* after a CHAIN this is never reached */
  m.bufs[0x50000] = root;

  onion_pm4_counts c;
  TEST_ASSERT_TRUE(count(m, 0x50000, static_cast<uint32_t>(root.size()), &c) ==
                   1);
  TEST_ASSERT_EQ_INT(2, static_cast<int>(c.draws));
  TEST_ASSERT_EQ_INT(1, static_cast<int>(c.ib_chains));
  TEST_ASSERT_EQ_INT(0, static_cast<int>(c.ib_follows));
  return 0;
}

int test_self_chain_terminates() {
  Map m;
  std::vector<uint32_t> root;
  emit_preamble(root);
  emit(root, 0x2D, 2);
  emit_ib(root, 0x70000, 8, /*chain=*/true); /* chains to itself */
  m.bufs[0x70000] = root;

  onion_pm4_counts c;
  TEST_ASSERT_TRUE(count(m, 0x70000, static_cast<uint32_t>(root.size()), &c) ==
                   1);
  TEST_ASSERT_EQ_INT(1, static_cast<int>(c.draws));
  return 0;
}

int test_unreadable_ib_is_counted_not_fatal() {
  Map m;
  std::vector<uint32_t> root;
  emit_preamble(root);
  emit(root, 0x2D, 2);
  emit_ib(root, 0x999000, 64); /* nothing mapped there */
  emit(root, 0x2D, 2);
  m.bufs[0x80000] = root;

  onion_pm4_counts c;
  TEST_ASSERT_TRUE(count(m, 0x80000, static_cast<uint32_t>(root.size()), &c) ==
                   1);
  TEST_ASSERT_EQ_INT(2, static_cast<int>(c.draws));
  TEST_ASSERT_EQ_INT(1, static_cast<int>(c.unreadable));
  return 0;
}

int test_depth_limit() {
  Map m;
  /* A chain of nested buffers deeper than ONION_PM4_MAX_DEPTH; each holds one
   * draw, so the count shows where the walk stopped. */
  const int kLevels = ONION_PM4_MAX_DEPTH + 3;
  for (int i = kLevels - 1; i >= 0; --i) {
    const uint64_t va = 0x100000 + static_cast<uint64_t>(i) * 0x10000;
    std::vector<uint32_t> b;
    emit_preamble(b);
    emit(b, 0x2D, 2);
    if (i + 1 < kLevels)
      emit_ib(b, va + 0x10000, 32);
    m.bufs[va] = b;
  }
  onion_pm4_counts c;
  TEST_ASSERT_TRUE(count(m, 0x100000,
                         static_cast<uint32_t>(m.bufs[0x100000].size()),
                         &c) == 1);
  TEST_ASSERT_TRUE(c.draws >= 1);
  TEST_ASSERT_TRUE(c.draws <= static_cast<uint32_t>(ONION_PM4_MAX_DEPTH));
  return 0;
}

/* ---- robustness --------------------------------------------------------- */

int test_rejects_garbage() {
  Map m;
  std::vector<uint32_t> s(64, 0x11223344u); /* type 0, never valid PM4 */
  m.bufs[0x200000] = s;

  onion_pm4_counts c;
  TEST_ASSERT_TRUE(count(m, 0x200000, static_cast<uint32_t>(s.size()), &c) ==
                   0);
  TEST_ASSERT_EQ_INT(0, static_cast<int>(c.valid));
  TEST_ASSERT_EQ_INT(0, static_cast<int>(c.draws));
  return 0;
}

int test_missing_root_is_safe() {
  Map m;
  onion_pm4_counts c;
  TEST_ASSERT_TRUE(count(m, 0x300000, 64, &c) == 0);
  TEST_ASSERT_EQ_INT(0, static_cast<int>(c.valid));
  TEST_ASSERT_EQ_INT(1, static_cast<int>(c.unreadable));
  return 0;
}

int test_budget_truncates() {
  Map m;
  std::vector<uint32_t> s;
  emit_preamble(s);
  for (int i = 0; i < 200; ++i)
    emit(s, 0x2D, 2);
  m.bufs[0x400000] = s;

  onion_pm4_counts c;
  TEST_ASSERT_TRUE(count(m, 0x400000, static_cast<uint32_t>(s.size()), &c,
                         /*budget=*/40) == 1);
  TEST_ASSERT_TRUE(c.dwords <= 42);
  TEST_ASSERT_TRUE(c.draws < 200);
  TEST_ASSERT_TRUE(c.truncated >= 1);
  return 0;
}

int test_short_read_stops_cleanly() {
  Map m;
  std::vector<uint32_t> s;
  emit_preamble(s);
  emit(s, 0x2D, 2);
  m.bufs[0x500000] = s;

  /* The caller claims far more dwords than are mapped. */
  onion_pm4_counts c;
  TEST_ASSERT_TRUE(count(m, 0x500000, 4096, &c) == 1);
  TEST_ASSERT_EQ_INT(1, static_cast<int>(c.draws));
  TEST_ASSERT_TRUE(c.truncated >= 1);
  return 0;
}

int test_type2_filler_is_skipped() {
  Map m;
  std::vector<uint32_t> s;
  emit_preamble(s);
  s.push_back(ONION_PM4_TYPE2 << 30); /* filler */
  s.push_back(ONION_PM4_TYPE2 << 30);
  emit(s, 0x2D, 2);
  m.bufs[0x600000] = s;

  onion_pm4_counts c;
  TEST_ASSERT_TRUE(count(m, 0x600000, static_cast<uint32_t>(s.size()), &c) ==
                   1);
  TEST_ASSERT_EQ_INT(1, static_cast<int>(c.draws));
  TEST_ASSERT_EQ_INT(0, static_cast<int>(c.resync));
  return 0;
}

/* ---- draws per frame ---------------------------------------------------- */

int test_rate_needs_two_polls() {
  onion::draws::Rate r;
  onion::draws::Rate::Out o;
  TEST_ASSERT_TRUE(!r.on_poll(kSec, 0, 0, 0, 0, &o));
  TEST_ASSERT_TRUE(!o.valid);
  return 0;
}

int test_rate_divides_by_flips() {
  onion::draws::Rate r;
  onion::draws::Rate::Out o;
  (void)r.on_poll(1 * kSec, 0, 0, 0, 0, &o);
  /* 30 flips, 90000 draws, 600 submits => 3000 draws and 20 submits a frame */
  TEST_ASSERT_TRUE(r.on_poll(2 * kSec, 90000, 0, 600, 30, &o));
  TEST_ASSERT_TRUE(o.valid);
  TEST_ASSERT_EQ_INT(3000, static_cast<int>(o.per_frame));
  TEST_ASSERT_EQ_INT(20, static_cast<int>(o.submits));
  TEST_ASSERT_EQ_INT(0, static_cast<int>(o.multi_pct));
  return 0;
}

int test_rate_reports_multi_share() {
  onion::draws::Rate r;
  onion::draws::Rate::Out o;
  (void)r.on_poll(1 * kSec, 0, 0, 0, 0, &o);
  TEST_ASSERT_TRUE(r.on_poll(2 * kSec, 1000, 250, 300, 10, &o));
  TEST_ASSERT_EQ_INT(100, static_cast<int>(o.per_frame));
  TEST_ASSERT_EQ_INT(25, static_cast<int>(o.multi_pct));
  return 0;
}

int test_rate_holds_then_expires_without_flips() {
  onion::draws::Rate r;
  onion::draws::Rate::Out o;
  (void)r.on_poll(1 * kSec, 0, 0, 0, 0, &o);
  TEST_ASSERT_TRUE(r.on_poll(2 * kSec, 2000, 0, 200, 20, &o));
  TEST_ASSERT_EQ_INT(100, static_cast<int>(o.per_frame));
  /* Paused: the counters stand still. The value is held ... */
  TEST_ASSERT_TRUE(r.on_poll(5 * kSec, 2000, 0, 200, 20, &o));
  TEST_ASSERT_EQ_INT(100, static_cast<int>(o.per_frame));
  /* ... and then dropped. */
  TEST_ASSERT_TRUE(!r.on_poll(
      2 * kSec + onion::draws::Rate::kHoldNs + kSec, 2000, 0, 200, 20, &o));
  return 0;
}

int test_rate_resets_when_counters_go_back() {
  onion::draws::Rate r;
  onion::draws::Rate::Out o;
  (void)r.on_poll(1 * kSec, 0, 0, 0, 0, &o);
  TEST_ASSERT_TRUE(r.on_poll(2 * kSec, 2000, 0, 200, 20, &o));
  /* The PRX was reloaded: counters restart from zero. */
  TEST_ASSERT_TRUE(!r.on_poll(3 * kSec, 5, 0, 1, 1, &o));
  TEST_ASSERT_TRUE(!o.valid);
  /* And it picks up again from the new marks. */
  TEST_ASSERT_TRUE(r.on_poll(4 * kSec, 1005, 0, 101, 11, &o));
  TEST_ASSERT_EQ_INT(100, static_cast<int>(o.per_frame));
  return 0;
}

int test_rate_resyncs_after_a_long_gap() {
  onion::draws::Rate r;
  onion::draws::Rate::Out o;
  (void)r.on_poll(1 * kSec, 0, 0, 0, 0, &o);
  TEST_ASSERT_TRUE(r.on_poll(2 * kSec, 2000, 0, 200, 20, &o));
  /* Suspended for a minute: do not average draws across the gap. */
  const uint64_t late = 2 * kSec + 60 * kSec;
  (void)r.on_poll(late, 500000, 0, 50000, 5000, &o);
  TEST_ASSERT_TRUE(r.on_poll(late + kSec, 503000, 0, 50300, 5030, &o));
  TEST_ASSERT_EQ_INT(100, static_cast<int>(o.per_frame));
  return 0;
}

int test_rate_waits_for_enough_flips() {
  onion::draws::Rate r;
  onion::draws::Rate::Out o;
  (void)r.on_poll(1 * kSec, 0, 0, 0, 0, &o);
  /* Two flips is too few to divide by. */
  TEST_ASSERT_TRUE(!r.on_poll(1 * kSec + kSec / 10, 200, 0, 20, 2, &o));
  TEST_ASSERT_TRUE(!o.valid);
  /* The marks stayed put, so the next poll covers the whole stretch. */
  TEST_ASSERT_TRUE(r.on_poll(2 * kSec, 2000, 0, 200, 20, &o));
  TEST_ASSERT_EQ_INT(100, static_cast<int>(o.per_frame));
  return 0;
}

} // namespace

extern "C" int test_draw_count_suite(void) {
  int failures = 0;
  failures += onion_test_run("draw_count.opcode_set", test_draw_opcode_set);
  failures +=
      onion_test_run("draw_count.multi_flagged", test_multi_draw_is_flagged);
  failures += onion_test_run("draw_count.nested_ib", test_follows_nested_ib);
  failures +=
      onion_test_run("draw_count.chain", test_chain_continues_without_nesting);
  failures +=
      onion_test_run("draw_count.self_chain", test_self_chain_terminates);
  failures += onion_test_run("draw_count.unreadable_ib",
                             test_unreadable_ib_is_counted_not_fatal);
  failures += onion_test_run("draw_count.depth_limit", test_depth_limit);
  failures += onion_test_run("draw_count.garbage", test_rejects_garbage);
  failures +=
      onion_test_run("draw_count.missing_root", test_missing_root_is_safe);
  failures += onion_test_run("draw_count.budget", test_budget_truncates);
  failures +=
      onion_test_run("draw_count.short_read", test_short_read_stops_cleanly);
  failures +=
      onion_test_run("draw_count.type2_filler", test_type2_filler_is_skipped);
  failures +=
      onion_test_run("draw_rate.needs_two_polls", test_rate_needs_two_polls);
  failures +=
      onion_test_run("draw_rate.divides_by_flips", test_rate_divides_by_flips);
  failures += onion_test_run("draw_rate.multi_share",
                             test_rate_reports_multi_share);
  failures += onion_test_run("draw_rate.hold_expire",
                             test_rate_holds_then_expires_without_flips);
  failures += onion_test_run("draw_rate.counter_reset",
                             test_rate_resets_when_counters_go_back);
  failures +=
      onion_test_run("draw_rate.resync", test_rate_resyncs_after_a_long_gap);
  failures += onion_test_run("draw_rate.min_flips",
                             test_rate_waits_for_enough_flips);
  return failures;
}

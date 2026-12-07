/* Copyright (C) 2026 OnionHEN Mod contributors — GPL-3.0-or-later.
 *
 * Allocation-free PM4 draw counter for the DRAWS overlay field.
 *
 * Plain C and header-only on purpose: the same walk runs inside the
 * onion_drawstat PRX (in the title's own process, on the command buffer
 * libSceAgcDriver was just handed) and in the host tests, which serve a
 * synthetic stream through the same resolve callback.
 *
 * It only reads dwords. It never writes the stream, never touches the GPU and
 * never follows an address the caller's resolve callback refuses, so a bogus
 * INDIRECT_BUFFER target in the stream costs one counted reject instead of a
 * fault in the title.
 *
 * Opcode truth (GFX10, confirmed on the 2026-12-03 GTA VI dumps ib1/ib4 —
 * BAO-CAO-PERF-STATS.md §2):
 *   draw      0x24 0x25 0x27 0x2D 0x35, multi 0x2C 0x30 0x38 0x9C 0x9D
 *   dispatch  0x15 0x16
 *   NOT draws 0x26 INDEX_BASE (runs 1:1 with 0x25), 0x2F NUM_INSTANCES,
 *             0x34 STRMOUT_BUFFER_UPDATE, 0x36 DRAW_PREAMBLE,
 *             0x13 INDEX_BUFFER_SIZE, 0x11 SET_BASE
 * Counting 0x26 as a draw is what inflated the first hand count by 58 on ib4.
 */
#ifndef ONION_PM4_COUNT_H
#define ONION_PM4_COUNT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- packet encoding ---------------------------------------------------- */

#define ONION_PM4_TYPE(h) ((h) >> 30)
#define ONION_PM4_TYPE2 2u /* single-dword filler */
#define ONION_PM4_TYPE3 3u
#define ONION_PM4_OP(h) (((h) >> 8) & 0xFFu)
#define ONION_PM4_BODY(h) ((((h) >> 16) & 0x3FFFu) + 1u) /* body dwords */

#define ONION_PM4_OP_INDIRECT_BUFFER 0x3Fu
#define ONION_PM4_OP_INDIRECT_BUFFER_CONST 0x33u

/* INDIRECT_BUFFER control dword: IB_SIZE[19:0] in dwords, CHAIN at bit 20.
 * A chain continues the same logical buffer instead of nesting. */
#define ONION_PM4_IB_SIZE_MASK 0xFFFFFu
#define ONION_PM4_IB_CHAIN_BIT (1u << 20)

/* Limits. max_dwords caps the whole walk, not each buffer. */
#define ONION_PM4_MAX_DEPTH 4
#define ONION_PM4_DEFAULT_MAX_DWORDS (1u << 21) /* 2 Mi dwords = 8 MiB */

static inline int onion_pm4_is_draw(uint32_t op) {
  switch (op) {
  case 0x24u: /* DRAW_INDIRECT */
  case 0x25u: /* DRAW_INDEX_INDIRECT */
  case 0x27u: /* DRAW_INDEX_2 */
  case 0x2Du: /* DRAW_INDEX_AUTO */
  case 0x35u: /* DRAW_INDEX_OFFSET_2 */
    return 1;
  default:
    return 0;
  }
}

/* Draw packets whose real draw count lives in GPU memory, not in the stream:
 * counted as one draw each and reported separately so a number that depends on
 * them is never presented as exact. */
static inline int onion_pm4_is_multi_draw(uint32_t op) {
  switch (op) {
  case 0x2Cu: /* DRAW_INDIRECT_MULTI */
  case 0x30u: /* DRAW_INDEX_MULTI_AUTO */
  case 0x38u: /* DRAW_INDEX_INDIRECT_MULTI */
  case 0x9Cu:
  case 0x9Du:
    return 1;
  default:
    return 0;
  }
}

static inline int onion_pm4_is_dispatch(uint32_t op) {
  return op == 0x15u || op == 0x16u; /* DISPATCH_DIRECT / _INDIRECT */
}

/* ---- results ------------------------------------------------------------ */

typedef struct {
  uint32_t draws;      /* draw packets, multi included */
  uint32_t multi;      /* of those, packets whose count is in GPU memory */
  uint32_t dispatches; /* compute */
  uint32_t packets;    /* type-3 packets seen */
  uint32_t dwords;     /* dwords walked */
  uint32_t ib_follows; /* nested INDIRECT_BUFFER entered */
  uint32_t ib_chains;  /* INDIRECT_BUFFER with the CHAIN bit */
  uint32_t resync;     /* dwords skipped that were not a packet header */
  uint32_t unreadable; /* IB targets the resolve callback refused */
  uint32_t truncated;  /* buffers cut short (unreadable tail or budget) */
  uint8_t valid;       /* the root buffer parsed as PM4 */
} onion_pm4_counts;

/**
 * Hands back a direct pointer to at most @want_dwords dwords at @va, and how
 * many are really readable there in *@avail_dwords (never more than @want).
 * Returns NULL when @va is not readable at all. The pointer must stay valid
 * for the rest of the walk.
 */
typedef const uint32_t *(*onion_pm4_resolve_fn)(void *ctx, uint64_t va,
                                                uint32_t want_dwords,
                                                uint32_t *avail_dwords);

/* ---- walk --------------------------------------------------------------- */

/* A few type-3 headers in a row with sane bodies: the test a buffer must pass
 * before anything it says is counted. */
static inline int onion_pm4_looks_like(const uint32_t *p, uint32_t n) {
  uint32_t i = 0, seen = 0;
  if (p == 0)
    return 0;
  while (i < n && seen < 8) {
    const uint32_t h = p[i];
    const uint32_t t = ONION_PM4_TYPE(h);
    if (t == ONION_PM4_TYPE3) {
      const uint32_t len = ONION_PM4_BODY(h) + 1u;
      if (i + len > n + 64u)
        return 0;
      i += len;
      ++seen;
    } else if (t == ONION_PM4_TYPE2) {
      ++i;
    } else {
      return 0;
    }
  }
  return seen >= 2;
}

typedef struct {
  uint64_t va;
  uint32_t dwords;
} onion_pm4_pending;

/**
 * Counts the draws in the command buffer at @va (@dwords dwords) and in every
 * INDIRECT_BUFFER it chains or nests into, up to ONION_PM4_MAX_DEPTH and
 * @max_dwords dwords in total (0 = ONION_PM4_DEFAULT_MAX_DWORDS).
 *
 * Returns 1 when the root buffer parsed as PM4 (so the numbers mean something),
 * 0 otherwise. @out is always written.
 */
static inline int onion_pm4_count(uint64_t va, uint32_t dwords,
                                  uint32_t max_dwords,
                                  onion_pm4_resolve_fn resolve, void *ctx,
                                  onion_pm4_counts *out) {
  onion_pm4_pending stack[ONION_PM4_MAX_DEPTH * 8];
  uint32_t depth_of[ONION_PM4_MAX_DEPTH * 8];
  uint32_t sp = 0;
  uint32_t depth = 0;
  int root = 1;

  if (out == 0)
    return 0;
  {
    const onion_pm4_counts zero = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    *out = zero;
  }
  if (resolve == 0 || dwords == 0)
    return 0;
  if (max_dwords == 0)
    max_dwords = ONION_PM4_DEFAULT_MAX_DWORDS;

  /* Member stores, not a compound literal: C++ includes this too. */
  stack[sp].va = va;
  stack[sp].dwords = dwords;
  depth_of[sp] = 0;
  ++sp;

  while (sp > 0) {
    onion_pm4_pending cur = stack[--sp];
    depth = depth_of[sp];

    /* CHAIN keeps the same logical buffer going: loop here, do not nest. */
    while (cur.va != 0 && cur.dwords != 0) {
      uint32_t want, avail = 0, i = 0;
      const uint32_t *buf;
      uint64_t chain_va = 0;
      uint32_t chain_dwords = 0;

      if (out->dwords >= max_dwords) {
        ++out->truncated;
        break;
      }
      want = cur.dwords;
      if (want > max_dwords - out->dwords)
        want = max_dwords - out->dwords;

      buf = resolve(ctx, cur.va, want, &avail);
      if (buf == 0 || avail == 0) {
        ++out->unreadable;
        break;
      }
      if (avail < cur.dwords)
        ++out->truncated;

      if (root) {
        root = 0;
        if (!onion_pm4_looks_like(buf, avail))
          return 0;
        out->valid = 1;
      }

      while (i < avail) {
        uint32_t h, t, op, nbody, body;
        if (out->dwords >= max_dwords) {
          ++out->truncated;
          break;
        }
        h = buf[i];
        t = ONION_PM4_TYPE(h);
        if (t != ONION_PM4_TYPE3) {
          /* type-2 filler, or a dword that is not a header: step by one. */
          if (t != ONION_PM4_TYPE2)
            ++out->resync;
          ++i;
          ++out->dwords;
          continue;
        }
        op = ONION_PM4_OP(h);
        nbody = ONION_PM4_BODY(h);
        body = i + 1u;
        if (body + nbody > avail) {
          ++out->truncated;
          break;
        }
        out->dwords += nbody + 1u;
        ++out->packets;

        if ((op == ONION_PM4_OP_INDIRECT_BUFFER ||
             op == ONION_PM4_OP_INDIRECT_BUFFER_CONST) &&
            nbody >= 3u) {
          const uint64_t lo = buf[body];
          const uint64_t hi = buf[body + 1] & 0xFFFFu;
          const uint64_t ib_va = (hi << 32) | lo;
          const uint32_t ctrl = buf[body + 2];
          const uint32_t ib_dwords = ctrl & ONION_PM4_IB_SIZE_MASK;
          if (ib_va >= 0x1000u && ib_dwords != 0u) {
            if ((ctrl & ONION_PM4_IB_CHAIN_BIT) != 0u) {
              ++out->ib_chains;
              if (ib_va != cur.va) {
                chain_va = ib_va;
                chain_dwords = ib_dwords;
              }
              break; /* the chain target ends this buffer */
            }
            if (depth + 1u < ONION_PM4_MAX_DEPTH &&
                sp < (uint32_t)(sizeof(stack) / sizeof(stack[0]))) {
              ++out->ib_follows;
              stack[sp].va = ib_va;
              stack[sp].dwords = ib_dwords;
              depth_of[sp] = depth + 1u;
              ++sp;
            }
          }
        } else if (onion_pm4_is_draw(op)) {
          ++out->draws;
        } else if (onion_pm4_is_multi_draw(op)) {
          ++out->draws;
          ++out->multi;
        } else if (onion_pm4_is_dispatch(op)) {
          ++out->dispatches;
        }

        i = body + nbody;
      }

      cur.va = chain_va;
      cur.dwords = chain_dwords;
    }
  }

  return out->valid ? 1 : 0;
}

#ifdef __cplusplus
}
#endif

#endif /* ONION_PM4_COUNT_H */

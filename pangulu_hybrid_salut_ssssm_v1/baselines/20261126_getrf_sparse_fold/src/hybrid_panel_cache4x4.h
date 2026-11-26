#ifndef PB_HYBRID_PANEL_CACHE4X4_H
#define PB_HYBRID_PANEL_CACHE4X4_H

#include "pb_csc_kernels.h"
#include <hls_stream.h>

/* Shared read-only L/U column cache used by the physical 4+4 pool.
 *
 * A cache line contains one packed CSC4 column.  A 1024-row block needs at
 * most 256 packed words per column; the larger 1024-word bound also permits
 * rectangular blocks with up to 4096 rows.  Four cache lines occupy sixteen
 * URAM288 blocks when the four 64-bit lanes are bound independently.
 */
#ifndef PB_P4X4_CACHE_SLOTS
#define PB_P4X4_CACHE_SLOTS 4U
#endif

/* The banked implementation keeps the historical total capacity of four
 * cache lines by default: one independently serviced line per bank.  This
 * can be raised without changing the request/response ABI. */
#ifndef PB_P4X4_CACHE_BANKS
#define PB_P4X4_CACHE_BANKS 4U
#endif

#ifndef PB_P4X4_CACHE_SLOTS_PER_BANK
#define PB_P4X4_CACHE_SLOTS_PER_BANK 1U
#endif

#ifndef PB_P4X4_TILE_WORDS
#define PB_P4X4_TILE_WORDS 1024U
#endif

#define PB_P4X4_CLIENTS 8U
#define PB_P4X4_NO_CLIENT 0xffffffffU

/* Avoid xor-only hashing: matrix_id==column is common for diagonal/panel
 * views and would collapse every request into bank zero. */
static inline pb_hls_u32 pb_p4x4_panel_bank(pb_hls_u32 matrix_id,
                                            pb_hls_u32 column)
{
    return (matrix_id+(column<<1U)+(matrix_id>>2U))&
        (PB_P4X4_CACHE_BANKS-1U);
}

enum pb_p4x4_cache_status {
    PB_P4X4_CACHE_OK = 0U,
    PB_P4X4_CACHE_BAD_REQUEST = 1U,
    PB_P4X4_CACHE_OVERSIZE = 2U
};

struct pb_p4x4_panel_request {
    pb_hls_u32 client;
    pb_hls_u32 matrix_id;
    pb_hls_u32 column;
    pb_hls_u32 lane_offset;
    pb_hls_u32 word_base;
    pb_hls_u32 word_count;
    /* Valid scalar records in these packed words.  The final CSC4 word can
     * contain up to three padding lanes. */
    pb_hls_u32 entry_count;
    pb_hls_u32 stop;
};

struct pb_p4x4_panel_word {
    /* Required by the shared response router.  A bank can complete requests
     * out of order with respect to other banks, so ownership must travel
     * with every returned vector packet. */
    pb_hls_u32 client;
    pb_hls_u32 matrix_id;
    pb_hls_u32 column;
    pb_hls_u32 index;
    pb_hls_u32 count;
    pb_hls_u32 entry_count;
    pb_hls_u32 status;
    pb_hls_u32 last;
    pb_hls_lword lane0;
    pb_hls_lword lane1;
    pb_hls_lword lane2;
    pb_hls_lword lane3;
};

/* A canonical target commit can overlap a cached L/U panel.  The target
 * service routes one tagged invalidation to the owning cache bank and waits
 * for this acknowledgement before exposing the commit ACK to the worker.
 * Thus DAG successors never observe stale panel data. */
struct pb_p4x4_panel_invalidate {
    pb_hls_u32 client;
    pb_hls_u32 matrix_id;
    pb_hls_u32 column;
    pb_hls_u32 word_base;
    pb_hls_u32 word_count;
    pb_hls_u32 stop;
};

struct pb_p4x4_panel_invalidate_ack {
    pb_hls_u32 client;
    pb_hls_u32 status;
};

void pb_p4x4_panel_cache_service(
    hls::stream<pb_p4x4_panel_request> &r0,
    hls::stream<pb_p4x4_panel_request> &r1,
    hls::stream<pb_p4x4_panel_request> &r2,
    hls::stream<pb_p4x4_panel_request> &r3,
    hls::stream<pb_p4x4_panel_request> &r4,
    hls::stream<pb_p4x4_panel_request> &r5,
    hls::stream<pb_p4x4_panel_request> &r6,
    hls::stream<pb_p4x4_panel_request> &r7,
    hls::stream<pb_p4x4_panel_word> &o0,
    hls::stream<pb_p4x4_panel_word> &o1,
    hls::stream<pb_p4x4_panel_word> &o2,
    hls::stream<pb_p4x4_panel_word> &o3,
    hls::stream<pb_p4x4_panel_word> &o4,
    hls::stream<pb_p4x4_panel_word> &o5,
    hls::stream<pb_p4x4_panel_word> &o6,
    hls::stream<pb_p4x4_panel_word> &o7,
    hls::stream<pb_p4x4_panel_invalidate> &i0,
    hls::stream<pb_p4x4_panel_invalidate> &i1,
    hls::stream<pb_p4x4_panel_invalidate> &i2,
    hls::stream<pb_p4x4_panel_invalidate> &i3,
    hls::stream<pb_p4x4_panel_invalidate_ack> &a0,
    hls::stream<pb_p4x4_panel_invalidate_ack> &a1,
    hls::stream<pb_p4x4_panel_invalidate_ack> &a2,
    hls::stream<pb_p4x4_panel_invalidate_ack> &a3,
    const pb_hls_lword *lane0_pool,
    const pb_hls_lword *lane1_pool,
    const pb_hls_lword *lane2_pool,
    const pb_hls_lword *lane3_pool,
    pb_hls_u32 lane_capacity,
    pb_hls_u32 &requests,
    pb_hls_u32 &hits,
    pb_hls_u32 &misses,
    pb_hls_u32 &errors);

#endif

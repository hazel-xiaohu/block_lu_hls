#ifndef PB_FAST_RTL_WORKER_H
#define PB_FAST_RTL_WORKER_H

#include "pb_csc_kernels.h"

/*
 * Fast-RTL latency model shared by the synthesized protocol worker and the
 * host-side rolling-DAG estimator.  The coefficients are intentionally a
 * small lookup table rather than one constant per kernel.  Every task is
 * evaluated from its real block shape and the number of packed CSC4 words
 * staged for A/L/U.
 *
 * This is a protocol-regression model, not the production performance
 * model.  PB_FAST_RTL_SCALE_SHIFT compresses the modeled latency so a wide
 * DAG can exercise ready/command/done/pool/commit handshakes in minutes.
 * Setting the shift to zero exposes the uncompressed lookup result to the
 * host event simulator.
 */
#ifndef PB_FAST_RTL_SCALE_SHIFT
#define PB_FAST_RTL_SCALE_SHIFT 6U
#endif
#ifndef PB_FAST_RTL_MIN_CYCLES
#define PB_FAST_RTL_MIN_CYCLES 8U
#endif
#ifndef PB_FAST_RTL_MAX_CYCLES
#define PB_FAST_RTL_MAX_CYCLES 4096U
#endif
#ifndef PB_FAST_RTL_BACKPRESSURE_MAX
#define PB_FAST_RTL_BACKPRESSURE_MAX 7U
#endif

static pb_hls_u64 pb_fast_small_weight(pb_hls_u64 value,pb_hls_u32 weight)
{
#pragma HLS INLINE
    /* All weights in the lookup are 2--12.  Spell them as shifts/adds so the
     * protocol-only build does not instantiate a DSP in every worker. */
    if(weight==2U)return value<<1U;
    if(weight==3U)return (value<<1U)+value;
    if(weight==4U)return value<<2U;
    if(weight==5U)return (value<<2U)+value;
    if(weight==6U)return (value<<2U)+(value<<1U);
    if(weight==8U)return value<<3U;
    if(weight==10U)return (value<<3U)+(value<<1U);
    return (value<<3U)+(value<<2U); /* 12 */
}

static pb_hls_u64 pb_fast_task_cycles_raw(
    pb_hls_u32 kind,
    pb_hls_u32 rows,
    pb_hls_u32 cols,
    pb_hls_u32 shared,
    pb_hls_u32 a_packed_words,
    pb_hls_u32 l_packed_words,
    pb_hls_u32 u_packed_words)
{
#pragma HLS INLINE
    const pb_hls_u64 dimensions=(pb_hls_u64)rows+(pb_hls_u64)cols+(pb_hls_u64)shared;
    pb_hls_u64 relevant_words=(pb_hls_u64)a_packed_words;
    if(kind==PB_LU_SHARED_GETRF)relevant_words+=(pb_hls_u64)l_packed_words+(pb_hls_u64)u_packed_words;
    else if(kind==PB_LU_SHARED_GESSM)relevant_words+=(pb_hls_u64)l_packed_words;
    else if(kind==PB_LU_SHARED_TSTRF)relevant_words+=(pb_hls_u64)u_packed_words;
    else relevant_words+=(pb_hls_u64)l_packed_words+(pb_hls_u64)u_packed_words;

    /* min(shared, packed words) is a multiplier-free coupling term: it
     * still distinguishes tasks with the same shape but different packed
     * occupancy, without reintroducing a variable multiplier/DSP. */
    const pb_hls_u64 interaction=(pb_hls_u64)shared<relevant_words?
        (pb_hls_u64)shared:relevant_words;
    if(kind==PB_LU_SHARED_GETRF)
        return 256U+pb_fast_small_weight(dimensions,6U)+
            pb_fast_small_weight(relevant_words,12U)+pb_fast_small_weight(interaction,2U);
    if(kind==PB_LU_SHARED_GESSM)
        return 192U+pb_fast_small_weight(dimensions,4U)+
            pb_fast_small_weight(relevant_words,10U)+pb_fast_small_weight(interaction,3U);
    if(kind==PB_LU_SHARED_TSTRF)
        return 224U+pb_fast_small_weight(dimensions,5U)+
            pb_fast_small_weight(relevant_words,12U)+pb_fast_small_weight(interaction,3U);
    return 160U+pb_fast_small_weight(dimensions,3U)+
        pb_fast_small_weight(relevant_words,8U)+pb_fast_small_weight(interaction,4U);
}

static pb_hls_u32 pb_fast_task_wait_cycles(
    pb_hls_u32 kind,
    pb_hls_u32 rows,
    pb_hls_u32 cols,
    pb_hls_u32 shared,
    pb_hls_u32 a_packed_words,
    pb_hls_u32 l_packed_words,
    pb_hls_u32 u_packed_words)
{
#pragma HLS INLINE
    const pb_hls_u64 raw=pb_fast_task_cycles_raw(kind,rows,cols,shared,
        a_packed_words,l_packed_words,u_packed_words);
#if PB_FAST_RTL_SCALE_SHIFT > 0
    const pb_hls_u64 rounded=(raw+(((pb_hls_u64)1U<<PB_FAST_RTL_SCALE_SHIFT)-1U))>>PB_FAST_RTL_SCALE_SHIFT;
#else
    const pb_hls_u64 rounded=raw;
#endif
    if(rounded<(pb_hls_u64)PB_FAST_RTL_MIN_CYCLES)return PB_FAST_RTL_MIN_CYCLES;
    if(rounded>(pb_hls_u64)PB_FAST_RTL_MAX_CYCLES)return PB_FAST_RTL_MAX_CYCLES;
    return (pb_hls_u32)rounded;
}

/* Deterministic phase-dependent stalls make workers consume responses and
 * commit acknowledgements at different rates.  This intentionally stresses
 * the pool server's arbitration and catches head-of-line blocking while
 * keeping the regression reproducible. */
static pb_hls_u32 pb_fast_backpressure_cycles(
    pb_hls_u32 task_id,pb_hls_u32 pe_id,pb_hls_u32 phase)
{
#pragma HLS INLINE
#if PB_FAST_RTL_BACKPRESSURE_MAX > 0
    pb_hls_u32 x=task_id^(pe_id<<24U)^(phase<<16U)^0x9e3779b9U;
    x^=x<<13U;x^=x>>17U;x^=x<<5U;
    return x%(PB_FAST_RTL_BACKPRESSURE_MAX+1U);
#else
    (void)task_id;(void)pe_id;(void)phase;
    return 0U;
#endif
}

#endif

#include "hybrid_parallel4x4_rolling.h"
#include "hybrid_worker_pool.h"
#include "pb_fast_rtl_worker.h"
#include <ap_utils.h>
#include <hls_stream.h>
#if defined(PB_ROLL_PAGED_PANELS) && (!defined(PB_ROLL_REAL_TILE_ADAPTER) || !defined(PB_ROLL_STREAMED_LU_TILES))
#error PB_ROLL_PAGED_PANELS requires the real tile adapter and streamed LU
#endif
#ifndef __SYNTHESIS__
#include <cstdio>
#endif

#define PB_ROLL_PES PB_ROLL_WORKER_COUNT
#define PB_ROLL_LU_PES 4U
#define PB_ROLL_SS_BASE 4U
#ifndef PB_ROLL_FIFO_DEPTH
#define PB_ROLL_FIFO_DEPTH 8U
#endif
#ifndef PB_ROLL_ACK_FIFO_DEPTH
#define PB_ROLL_ACK_FIFO_DEPTH 64U
#endif
/* A stage response contains a header, two pointer arrays and four lane
 * streams.  With the current ABI it can be more than 180 packets, so using
 * the small command FIFO depth for pool traffic creates head-of-line
 * blocking: the pool server can stop servicing another worker while its
 * response FIFO is full.  Keep command/done FIFOs small, but provision the
 * per-worker pool request/response channels independently. */
/* Exact-tile prefetch emits one header plus at most 64 data packets while
 * the worker is still computing the current tile.  Only the response side
 * must buffer that complete transaction.  The request side is consumed as
 * the worker emits a commit and can remain shallow.  PB_ROLL_POOL_FIFO_DEPTH
 * remains a backward-compatible override for old build scripts. */
#ifndef PB_ROLL_POOL_REQ_FIFO_DEPTH
# ifdef PB_ROLL_POOL_FIFO_DEPTH
#  define PB_ROLL_POOL_REQ_FIFO_DEPTH PB_ROLL_POOL_FIFO_DEPTH
# else
#  define PB_ROLL_POOL_REQ_FIFO_DEPTH 16U
# endif
#endif
#ifndef PB_ROLL_POOL_RSP_FIFO_DEPTH
# ifdef PB_ROLL_POOL_FIFO_DEPTH
#  define PB_ROLL_POOL_RSP_FIFO_DEPTH PB_ROLL_POOL_FIFO_DEPTH
# else
#  define PB_ROLL_POOL_RSP_FIFO_DEPTH 80U
# endif
#endif
/* The ready frontier is bounded by the DAG width, not by the total task
 * count.  Keeping this queue at 64 entries prevents a large MAX_TASKS value
 * from changing the scheduler's LUTRAM timing/handshake implementation. */
#ifndef PB_ROLL_READY_CAP
#define PB_ROLL_READY_CAP 64U
#endif
#define PB_ROLL_NO_TASK 0xffffffffU
#ifndef PB_ROLL_MAX_POLLS
#define PB_ROLL_MAX_POLLS 4000000000ULL
#endif

enum pb_roll_state {
    PB_ROLL_BLOCKED=0U,
    PB_ROLL_READY=1U,
    PB_ROLL_INFLIGHT=2U,
    PB_ROLL_COMPLETE=3U
};

struct pb_roll_done {
    pb_hls_u32 task_id;
    pb_hls_u32 pe_id;
    pb_hls_u32 kind;
    pb_hls_u32 status;
    pb_hls_u64 read_bytes;
    pb_hls_u64 write_bytes;
    /* Populated only on the worker's sentinel completion.  Keeping the
     * counters in the existing done FIFO preserves the command/done protocol
     * and avoids a second cross-worker statistics channel. */
    pb_hls_u32 task_count;
    pb_hls_u64 active_cycles;
    pb_hls_u64 compute_cycles;
    pb_hls_u64 pool_wait_cycles;
    pb_hls_u64 commit_wait_cycles;
    pb_hls_u64 backpressure_cycles;
};

#if defined(PB_ROLL_DONE_ARBITER)
/* Worker completion channel.  A worker emits one event only while its
 * registered done_valid slot is set; done_payload remains stable until the
 * matching done_ack arrives.  The arbiter selects a worker explicitly, so it
 * never needs empty()/read_nb() probing or heartbeat records. */
struct pb_roll_done_event {
    bool valid;
    pb_roll_done payload;
};
#endif

struct pb_roll_worker_stats {
    pb_hls_u32 task_count;
    /* In PB_ROLL_BUSY_TIMER builds this is a physical worker-occupancy
     * counter: command acceptance through the matching scheduler done_ack.
     * The timer runs as a separate II=1 DATAFLOW process, so it continues
     * counting while a blocking floating-point sub-kernel is active. */
    pb_hls_u64 active_cycles;
    pb_hls_u64 compute_cycles;
    pb_hls_u64 pool_wait_cycles;
    pb_hls_u64 commit_wait_cycles;
    pb_hls_u64 backpressure_cycles;
};

#if defined(PB_ROLL_BUSY_TIMER) && defined(PB_ROLL_DONE_ARBITER) && !defined(PB_ROLL_DONE_NO_ACK)
enum pb_roll_busy_op {
    PB_ROLL_BUSY_START=0U,
    PB_ROLL_BUSY_STOP=1U,
    PB_ROLL_BUSY_TERMINATE=2U,
    PB_ROLL_BUSY_POOL=3U,
    PB_ROLL_BUSY_COMPUTE=4U,
    PB_ROLL_BUSY_COMMIT=5U,
    PB_ROLL_BUSY_BACKPRESSURE=6U
};

struct pb_roll_busy_control { pb_hls_u32 op; };
struct pb_roll_busy_reply {
    pb_hls_u64 active_cycles;
    pb_hls_u64 compute_cycles;
    pb_hls_u64 pool_wait_cycles;
    pb_hls_u64 commit_wait_cycles;
    pb_hls_u64 backpressure_cycles;
};

static void pb_roll_busy_mark(
    hls::stream<pb_roll_busy_control> &control,pb_hls_u32 op)
{
#pragma HLS INLINE
    pb_roll_busy_control b={};b.op=op;control.write(b);
}

/* This timer deliberately lives in its own DATAFLOW process.  Incrementing a
 * counter in pb_roll_worker() only measures outer-FSM iterations and misses
 * the cycles spent inside pb_hybrid_*_dispatch().  Here the active loop is
 * pipelined at II=1, therefore its count is the worker occupancy in the RTL
 * clock domain.  START and STOP are issued by the worker immediately after a
 * command is accepted and immediately after its done_ack is observed. */
template<int PE>
static void pb_roll_busy_timer(hls::stream<pb_roll_busy_control> &control,
                               hls::stream<pb_roll_busy_reply> &reply)
{
#pragma HLS INLINE off
    bool active=false;
    pb_hls_u32 phase=PB_ROLL_BUSY_POOL;
    pb_roll_busy_reply counters={};
    for(pb_hls_u64 guard=0U;guard<PB_ROLL_MAX_POLLS;++guard){
#pragma HLS PIPELINE II=1
        if(active){
            ++counters.active_cycles;
            if(phase==PB_ROLL_BUSY_COMPUTE)++counters.compute_cycles;
            else if(phase==PB_ROLL_BUSY_COMMIT)++counters.commit_wait_cycles;
            else if(phase==PB_ROLL_BUSY_BACKPRESSURE)++counters.backpressure_cycles;
            else ++counters.pool_wait_cycles;
        }
        pb_roll_busy_control x={};
        if(!control.read_nb(x))continue;
        if(x.op==PB_ROLL_BUSY_START){
            /* The scheduler never issues a second command to an occupied
             * PE.  Resetting here also makes any protocol violation visible
             * as an anomalously short measurement rather than corrupting a
             * later task's result. */
            active=true;phase=PB_ROLL_BUSY_POOL;counters=pb_roll_busy_reply();
        }else if(x.op==PB_ROLL_BUSY_STOP){
            reply.write(counters);
            active=false;counters=pb_roll_busy_reply();
        }else if(x.op==PB_ROLL_BUSY_TERMINATE){
            /* termination is sent only after the final task has stopped */
            reply.write(counters);
            return;
        }else{
            phase=x.op;
        }
    }
    reply.write(counters);
}
#endif

#if defined(PB_ROLL_BUSY_TIMER) && defined(PB_ROLL_DONE_ARBITER) && !defined(PB_ROLL_DONE_NO_ACK)
#define PB_ROLL_BUSY_PARAM ,hls::stream<pb_roll_busy_control> &busy_control
#define PB_ROLL_BUSY_ARG ,busy_control
#define PB_ROLL_BUSY_MARK(OP) pb_roll_busy_mark(busy_control,(OP))
#else
#define PB_ROLL_BUSY_PARAM
#define PB_ROLL_BUSY_ARG
#define PB_ROLL_BUSY_MARK(OP) do{}while(0)
#endif

/* The scheduler must not write the top-level scalar result ports directly.
 * Those ports create a start-propagation dependency in Vitis HLS: the
 * generated wrapper starts the scheduler, waits for it to finish, and only
 * then starts the workers.  Since the scheduler waits for worker completions,
 * that ordering is a hardware deadlock.  A summary stream makes the result
 * handoff an ordinary DATAFLOW channel; scheduler and workers can start
 * together, while the small finish process writes the scalar ports after the
 * scheduler has emitted its summary. */
struct pb_roll_summary {
    pb_hls_u32 issued, completed, max_inflight, max_lu, max_ss, reissued;
    pb_hls_u64 read_bytes, write_bytes;
    pb_hls_u64 scheduler_cycles;
    pb_hls_u32 errors, status;
    pb_roll_worker_stats worker[PB_ROLL_PES];
};

/* Physical shared-pool activity.  Unlike pb_roll_done::read_bytes/write_bytes
 * (logical task traffic), these counters are produced at the coherence point
 * after panel-cache lookup and therefore expose actual canonical-pool/DDR
 * transfers and bank-contention cycles. */
struct pb_roll_pool_summary {
    pb_hls_u64 ddr_read_bytes;
    pb_hls_u64 ddr_write_bytes;
    pb_hls_u64 bank_conflict_cycles;
    pb_hls_u32 cache_hits;
    pb_hls_u32 cache_misses;
};

/* A scheduler-loop iteration is not a wall-clock cycle because the scheduler
 * can block while a worker and the pool continue to run.  Measure the entire
 * DATAFLOW transaction in an independent II=1 process so the utilization
 * denominator has the same RTL clock domain as the per-worker phase timers. */
struct pb_roll_makespan_control { bool stop; };

static void pb_roll_makespan_timer(
    hls::stream<pb_roll_makespan_control> &control,
    hls::stream<pb_hls_u64> &result)
{
#pragma HLS INLINE off
    pb_roll_makespan_control start=control.read();
    pb_hls_u64 cycles=0U;
    if(start.stop){result.write(cycles);return;}
    for(pb_hls_u64 guard=0U;guard<PB_ROLL_MAX_POLLS;++guard){
#pragma HLS PIPELINE II=1
        pb_roll_makespan_control x={};
        if(control.read_nb(x)&&x.stop){result.write(cycles);return;}
        ++cycles;
    }
    result.write(cycles);
}

static void pb_roll_makespan_mark(
    hls::stream<pb_roll_makespan_control> &control,bool stop)
{
#pragma HLS INLINE
    pb_roll_makespan_control x={};x.stop=stop;control.write(x);
}

/* Shared-pool protocol.  Each worker owns one req/rsp pair; only the pool
 * server touches the canonical DDR arrays.  A packet is deliberately fixed
 * width so it can be implemented as a small FIFO without an aggregate
 * pointer or an AXI-dependent side channel. */
enum pb_pool_op {
    PB_POOL_STAGE_REQ=0U, PB_POOL_STAGE_HDR=1U, PB_POOL_STAGE_PTR=2U,
    PB_POOL_STAGE_PACK=3U, PB_POOL_STAGE_L0=4U, PB_POOL_STAGE_L1=5U,
    PB_POOL_STAGE_L2=6U, PB_POOL_STAGE_L3=7U,
    PB_POOL_COMMIT_HDR=8U, PB_POOL_COMMIT_L0=9U, PB_POOL_COMMIT_L1=10U,
    PB_POOL_COMMIT_L2=11U, PB_POOL_COMMIT_L3=12U,
    PB_POOL_COMMIT_ACK=13U, PB_POOL_STOP=14U,
    /* One commit packet carries all four lane values for one index.  The
     * previous four-packets-per-index protocol could fill a worker request
     * FIFO while the server was waiting on another channel. */
    PB_POOL_COMMIT_VEC=15U,
    /* Column-tile protocol used by the exact GESSM/SSSSM adapter.  Metadata
     * is staged once; packed CSC4 lane words are then fetched and committed
     * in column-aligned ranges.  One TILE_VEC transports all four lanes so a
     * complete next tile can be buffered while the current tile computes. */
    PB_POOL_META_REQ=16U, PB_POOL_META_HDR=17U,
    PB_POOL_META_PTR=18U, PB_POOL_META_PACK=19U,
    PB_POOL_TILE_REQ=20U, PB_POOL_TILE_HDR=21U, PB_POOL_TILE_VEC=22U,
    PB_POOL_TILE_COMMIT_HDR=23U, PB_POOL_TILE_COMMIT_VEC=24U,
    PB_POOL_TILE_COMMIT_ACK=25U,
    /* Full-stage compatibility path.  Like TILE_VEC/COMMIT_VEC, one packet
     * transports the four CSC4 lane words at an index.  Keeping a distinct op
     * makes protocol errors visible and leaves the legacy L0..L3 op values
     * stable for old traces. */
    PB_POOL_STAGE_VEC=26U
};

#ifndef PB_ROLL_TILE_COLS
#define PB_ROLL_TILE_COLS 4U
#endif
#ifndef PB_ROLL_TILE_LANE_CAP
#define PB_ROLL_TILE_LANE_CAP PB_STAGED_LANE_CAP
#endif
/* Optimized builds may use a bounded worker window instead of allocating a
 * full PB_STAGED_LANE_CAP copy in every worker.  The canonical pool remains
 * in DDR; only the currently staged operand window is local to a worker. */
#ifndef PB_ROLL_WORKER_STAGE_CAP
#define PB_ROLL_WORKER_STAGE_CAP PB_STAGED_LANE_CAP
#endif
#ifndef PB_ROLL_PANEL_CACHE_WORDS
#define PB_ROLL_PANEL_CACHE_WORDS 256U
#endif
#ifndef PB_ROLL_PANEL_CACHE_BANKS
#define PB_ROLL_PANEL_CACHE_BANKS 4U
#endif

struct pb_pool_pkt {
    pb_hls_u32 worker;
    pb_hls_u32 op;
    pb_hls_u32 matrix;
    pb_hls_u32 index;
    pb_hls_u32 ptr_len;
    pb_hls_u32 pack_len;
    pb_hls_u32 lane_len;
    pb_hls_u32 value_u32;
    pb_hls_lword value_lane;
    pb_hls_lword value_lane1;
    pb_hls_lword value_lane2;
    pb_hls_lword value_lane3;
    pb_hls_u32 status;
};

static void pb_roll_emit_summary(
    hls::stream<pb_roll_summary> &out,
    pb_hls_u32 issued,pb_hls_u32 completed,pb_hls_u32 max_inflight,
    pb_hls_u32 max_lu,pb_hls_u32 max_ss,pb_hls_u32 reissued,
    pb_hls_u64 read_bytes,pb_hls_u64 write_bytes,
    pb_hls_u64 scheduler_cycles,pb_hls_u32 errors,pb_hls_u32 status,
    const pb_roll_worker_stats worker[PB_ROLL_PES])
{
#pragma HLS INLINE
    pb_roll_summary s={};
    s.issued=issued;s.completed=completed;s.max_inflight=max_inflight;
    s.max_lu=max_lu;s.max_ss=max_ss;s.reissued=reissued;
    s.read_bytes=read_bytes;s.write_bytes=write_bytes;
    s.scheduler_cycles=scheduler_cycles;
    s.errors=errors;s.status=status;
    for(pb_hls_u32 pe=0U;pe<PB_ROLL_PES;++pe){
#pragma HLS UNROLL
        s.worker[pe]=worker[pe];
    }
    out.write(s);
}

static void pb_roll_finish(
    hls::stream<pb_roll_summary> &in,
    hls::stream<pb_roll_pool_summary> &pool_in,
    hls::stream<pb_hls_u64> &makespan_in,
    pb_hls_u32 &issued,pb_hls_u32 &completed,pb_hls_u32 &max_inflight,
    pb_hls_u32 &max_lu,pb_hls_u32 &max_ss,pb_hls_u32 &reissued,
    pb_hls_u64 &read_bytes,pb_hls_u64 &write_bytes,
    pb_hls_u64 &ddr_read_bytes,pb_hls_u64 &ddr_write_bytes,
    pb_hls_u64 &pool_bank_conflict_cycles,
    pb_hls_u32 &panel_cache_hits,pb_hls_u32 &panel_cache_misses,
    pb_hls_u64 &scheduler_cycles,pb_hls_u64 &makespan_cycles,
    pb_hls_u32 &errors,pb_hls_u32 &status,
    pb_roll_stats_bus_t &worker_task_count,
    pb_roll_stats_bus_t &worker_active_cycles,
    pb_roll_stats_bus_t &worker_compute_cycles,
    pb_roll_stats_bus_t &worker_pool_wait_cycles,
    pb_roll_stats_bus_t &worker_commit_wait_cycles,
    pb_roll_stats_bus_t &worker_backpressure_cycles)
{
#pragma HLS INLINE off
    const pb_roll_summary s=in.read();
    const pb_roll_pool_summary p=pool_in.read();
    issued=s.issued;completed=s.completed;max_inflight=s.max_inflight;
    max_lu=s.max_lu;max_ss=s.max_ss;reissued=s.reissued;
    read_bytes=s.read_bytes;write_bytes=s.write_bytes;
    ddr_read_bytes=p.ddr_read_bytes;ddr_write_bytes=p.ddr_write_bytes;
    pool_bank_conflict_cycles=p.bank_conflict_cycles;
    panel_cache_hits=p.cache_hits;panel_cache_misses=p.cache_misses;
    scheduler_cycles=s.scheduler_cycles;
    makespan_cycles=makespan_in.read();
    errors=s.errors;status=s.status;
    worker_task_count=0;worker_active_cycles=0;worker_compute_cycles=0;
    worker_pool_wait_cycles=0;worker_commit_wait_cycles=0;worker_backpressure_cycles=0;
    for(pb_hls_u32 pe=0U;pe<PB_ROLL_PES;++pe){
#pragma HLS UNROLL
        const unsigned hi=(pe+1U)*64U-1U,lo=pe*64U;
        worker_task_count.range(hi,lo)=s.worker[pe].task_count;
        worker_active_cycles.range(hi,lo)=s.worker[pe].active_cycles;
        worker_compute_cycles.range(hi,lo)=s.worker[pe].compute_cycles;
        worker_pool_wait_cycles.range(hi,lo)=s.worker[pe].pool_wait_cycles;
        worker_commit_wait_cycles.range(hi,lo)=s.worker[pe].commit_wait_cycles;
        worker_backpressure_cycles.range(hi,lo)=s.worker[pe].backpressure_cycles;
    }
}

static bool pb_roll_kind_ok(pb_hls_u32 kind)
{ return kind<=PB_LU_SHARED_SSSSM; }

static bool pb_roll_is_ssssm(pb_hls_u32 kind)
{ return kind==PB_LU_SHARED_SSSSM; }

static pb_global_matrix_desc pb_roll_load_desc(
    const pb_hls_u32 words[PB_ROLL_MAX_MATRICES*PB_GLOBAL_DESC_WORDS],
    pb_hls_u32 id)
{
#pragma HLS INLINE
    pb_global_matrix_desc d={};
    const pb_hls_u32 b=id*PB_GLOBAL_DESC_WORDS;
    d.rows=words[b+0U];d.cols=words[b+1U];d.nnz=words[b+2U];
    d.packed_words=words[b+3U];d.ptr_offset=words[b+4U];
    d.ptr_length=words[b+5U];d.pack_ptr_offset=words[b+6U];
    d.pack_ptr_length=words[b+7U];d.lane_offset=words[b+8U];
    d.lane_length=words[b+9U];
    return d;
}

static pb_global_worker_cmd pb_roll_cmd(
    pb_hls_u32 t,pb_hls_u32 pe,
    const pb_hls_u32 kind[PB_ROLL_MAX_TASKS],
    const pb_hls_u32 aid[PB_ROLL_MAX_TASKS],
    const pb_hls_u32 lid[PB_ROLL_MAX_TASKS],
    const pb_hls_u32 uid[PB_ROLL_MAX_TASKS],
    const pb_hls_u32 rows[PB_ROLL_MAX_TASKS],
    const pb_hls_u32 cols[PB_ROLL_MAX_TASKS],
    const pb_hls_u32 shared[PB_ROLL_MAX_TASKS],
    const pb_hls_f32 eps[PB_ROLL_MAX_TASKS])
{
#pragma HLS INLINE
    pb_global_worker_cmd c={};
    c.task_id=t;c.kind=kind[t];c.pe_id=pe;
    c.a_matrix=aid[t];c.l_matrix=lid[t];c.u_matrix=uid[t];
    c.a_rows=rows[t];c.a_cols=cols[t];c.shared_dim=shared[t];
    c.pivot_eps=eps[t];
    return c;
}

static bool pb_roll_writes(pb_hls_u32 kind,pb_hls_u32 role)
{
#pragma HLS INLINE
    /* role: 0=A, 1=L, 2=U */
    return kind==PB_LU_SHARED_GETRF ? role!=0U : role==0U;
}

static pb_hls_u32 pb_roll_matrix(const pb_global_worker_cmd &c,pb_hls_u32 role)
{
#pragma HLS INLINE
    return role==0U?c.a_matrix:(role==1U?c.l_matrix:c.u_matrix);
}

static bool pb_roll_conflict(const pb_global_worker_cmd &a,
                             const pb_global_worker_cmd &b)
{
#pragma HLS INLINE
    for(pb_hls_u32 ar=0U;ar<3U;++ar){
#pragma HLS UNROLL
        for(pb_hls_u32 br=0U;br<3U;++br){
#pragma HLS UNROLL
            if(pb_roll_matrix(a,ar)==pb_roll_matrix(b,br) &&
               (pb_roll_writes(a.kind,ar)||pb_roll_writes(b.kind,br)))
                return true;
        }
    }
    return false;
}

#if defined(PB_ROLL_COST_BALANCE)
/* A small multiplier-free virtual-work estimate used only to order idle
 * workers.  The production kernel latency remains determined by the actual
 * packed operands; this estimate only prevents deterministic PE0/PE4 bias. */
static pb_hls_u64 pb_roll_predicted_cost(pb_hls_u32 kind,
                                         pb_hls_u32 rows,
                                         pb_hls_u32 cols,
                                         pb_hls_u32 shared)
{
#pragma HLS INLINE
    const pb_hls_u64 d=(pb_hls_u64)rows+(pb_hls_u64)cols+(pb_hls_u64)shared;
    if(kind==PB_LU_SHARED_GETRF)return 32U+(d<<2U)+(pb_hls_u64)(shared<<1U);
    if(kind==PB_LU_SHARED_GESSM)return 24U+(d<<1U)+(pb_hls_u64)shared;
    if(kind==PB_LU_SHARED_TSTRF)return 28U+(d<<1U)+(pb_hls_u64)(shared<<1U);
    return 20U+d+(pb_hls_u64)shared;
}
#endif

#if defined(PB_ROLL_PRIORITY_CRITICAL) || defined(PB_ROLL_PRIORITY_GUARDED_LOCALITY)
#ifndef PB_ROLL_SCHED_CACHE_LINES
#define PB_ROLL_SCHED_CACHE_LINES 16U
#endif

/* Scheduler-only task estimate.  It is the same multiplier-free lookup used
 * by the fast RTL worker, evaluated from the real matrix descriptors.  The
 * value orders ready tasks; it never replaces the floating-point kernel. */
static pb_hls_u64 pb_roll_priority_weight(
    pb_hls_u32 kind,pb_hls_u32 rows,pb_hls_u32 cols,pb_hls_u32 shared,
    pb_hls_u32 aid,pb_hls_u32 lid,pb_hls_u32 uid,
    const pb_global_matrix_desc desc[PB_ROLL_MAX_MATRICES],pb_hls_u32 matrices)
{
#pragma HLS INLINE
    const pb_hls_u32 aw=aid<matrices?desc[aid].packed_words:0U;
    const pb_hls_u32 lw=lid<matrices?desc[lid].packed_words:0U;
    const pb_hls_u32 uw=uid<matrices?desc[uid].packed_words:0U;
    return pb_fast_task_cycles_raw(kind,rows,cols,shared,aw,lw,uw);
}

static pb_hls_u64 pb_roll_desc_bytes(const pb_global_matrix_desc &d)
{
#pragma HLS INLINE
    return (pb_hls_u64)(d.ptr_length+d.pack_ptr_length)*4U+
           (pb_hls_u64)d.lane_length*4U*sizeof(pb_hls_lword);
}

static bool pb_roll_semantic_input(pb_hls_u32 kind,pb_hls_u32 role)
{
#pragma HLS INLINE
    if(role==0U)return true;
    if(role==1U)return kind==PB_LU_SHARED_GESSM||kind==PB_LU_SHARED_SSSSM;
    return kind==PB_LU_SHARED_TSTRF||kind==PB_LU_SHARED_SSSSM;
}

static pb_hls_u32 pb_roll_role_matrix(pb_hls_u32 role,pb_hls_u32 a,pb_hls_u32 l,pb_hls_u32 u)
{
#pragma HLS INLINE
    return role==0U?a:(role==1U?l:u);
}

static pb_hls_u64 pb_roll_locality_score(
    pb_hls_u32 kind,pb_hls_u32 a,pb_hls_u32 l,pb_hls_u32 u,
    const pb_global_matrix_desc desc[PB_ROLL_MAX_MATRICES],pb_hls_u32 matrices,
    const pb_hls_u32 tag[PB_ROLL_SCHED_CACHE_LINES],
    const bool valid[PB_ROLL_SCHED_CACHE_LINES])
{
#pragma HLS INLINE
    pb_hls_u64 score=0U;
    for(pb_hls_u32 role=0U;role<3U;++role){
#pragma HLS UNROLL
        if(!pb_roll_semantic_input(kind,role))continue;
        const pb_hls_u32 id=pb_roll_role_matrix(role,a,l,u);
        bool duplicate=false;
        for(pb_hls_u32 prior=0U;prior<role;++prior){
#pragma HLS UNROLL
            if(pb_roll_semantic_input(kind,prior)&&
               pb_roll_role_matrix(prior,a,l,u)==id)duplicate=true;
        }
        if(duplicate||id>=matrices)continue;
        bool hit=false;
        for(pb_hls_u32 line=0U;line<PB_ROLL_SCHED_CACHE_LINES;++line){
#pragma HLS UNROLL
            if(valid[line]&&tag[line]==id)hit=true;
        }
        if(hit)score+=pb_roll_desc_bytes(desc[id]);
    }
    return score;
}

static void pb_roll_locality_touch_one(
    pb_hls_u32 id,const pb_global_matrix_desc desc[PB_ROLL_MAX_MATRICES],
    pb_hls_u32 matrices,pb_hls_u32 tag[PB_ROLL_SCHED_CACHE_LINES],
    pb_hls_u32 line_words[PB_ROLL_SCHED_CACHE_LINES],
    pb_hls_u32 age[PB_ROLL_SCHED_CACHE_LINES],
    bool valid[PB_ROLL_SCHED_CACHE_LINES],pb_hls_u32 &used,pb_hls_u32 &tick)
{
#pragma HLS INLINE
    if(id>=matrices)return;
    const pb_hls_u32 words=desc[id].packed_words;
    ++tick;
    for(pb_hls_u32 line=0U;line<PB_ROLL_SCHED_CACHE_LINES;++line){
#pragma HLS UNROLL
        if(valid[line]&&tag[line]==id){age[line]=tick;return;}
    }
    if(words==0U||words>PB_ROLL_PANEL_CACHE_WORDS)return;
    while(used+words>PB_ROLL_PANEL_CACHE_WORDS){
        pb_hls_u32 victim=PB_ROLL_NO_TASK,oldest=0xffffffffU;
        for(pb_hls_u32 line=0U;line<PB_ROLL_SCHED_CACHE_LINES;++line){
            if(valid[line]&&(victim==PB_ROLL_NO_TASK||age[line]<oldest)){
                victim=line;oldest=age[line];
            }
        }
        if(victim==PB_ROLL_NO_TASK)break;
        used-=line_words[victim];valid[victim]=false;
    }
    pb_hls_u32 slot=PB_ROLL_NO_TASK;
    for(pb_hls_u32 line=0U;line<PB_ROLL_SCHED_CACHE_LINES;++line)
        if(slot==PB_ROLL_NO_TASK&&!valid[line])slot=line;
    if(slot==PB_ROLL_NO_TASK){
        pb_hls_u32 oldest=0xffffffffU;
        for(pb_hls_u32 line=0U;line<PB_ROLL_SCHED_CACHE_LINES;++line)
            if(age[line]<oldest){slot=line;oldest=age[line];}
        used-=line_words[slot];
    }
    valid[slot]=true;tag[slot]=id;line_words[slot]=words;age[slot]=tick;used+=words;
}

static void pb_roll_locality_touch_task(
    pb_hls_u32 kind,pb_hls_u32 a,pb_hls_u32 l,pb_hls_u32 u,
    const pb_global_matrix_desc desc[PB_ROLL_MAX_MATRICES],pb_hls_u32 matrices,
    pb_hls_u32 tag[PB_ROLL_SCHED_CACHE_LINES],
    pb_hls_u32 line_words[PB_ROLL_SCHED_CACHE_LINES],
    pb_hls_u32 age[PB_ROLL_SCHED_CACHE_LINES],
    bool valid[PB_ROLL_SCHED_CACHE_LINES],pb_hls_u32 &used,pb_hls_u32 &tick)
{
#pragma HLS INLINE
    for(pb_hls_u32 role=0U;role<3U;++role){
        if(!pb_roll_semantic_input(kind,role))continue;
        const pb_hls_u32 id=pb_roll_role_matrix(role,a,l,u);
        bool duplicate=false;
        for(pb_hls_u32 prior=0U;prior<role;++prior)
            if(pb_roll_semantic_input(kind,prior)&&pb_roll_role_matrix(prior,a,l,u)==id)duplicate=true;
        if(!duplicate)pb_roll_locality_touch_one(id,desc,matrices,tag,line_words,age,valid,used,tick);
    }
}
#endif

#if defined(PB_ROLL_DONE_ARBITER)
/* Registered round-robin completion arbiter.
 *
 * The scheduler supplies the id of an occupied worker.  The arbiter then
 * reads exactly that worker's registered done_valid/done_payload event,
 * forwards the payload, and returns done_ack to the same worker.  No
 * read_nb()/empty() probing and no all-worker blocking read are used. */
static void pb_roll_done_arbiter(
    hls::stream<pb_roll_done> &e0,hls::stream<pb_roll_done> &e1,
    hls::stream<pb_roll_done> &e2,hls::stream<pb_roll_done> &e3,
    hls::stream<pb_roll_done> &e4,hls::stream<pb_roll_done> &e5,
    hls::stream<pb_roll_done> &e6,hls::stream<pb_roll_done> &e7,
    hls::stream<bool> &a0,hls::stream<bool> &a1,
    hls::stream<bool> &a2,hls::stream<bool> &a3,
    hls::stream<bool> &a4,hls::stream<bool> &a5,
    hls::stream<bool> &a6,hls::stream<bool> &a7,
    hls::stream<pb_roll_done> &out)
{
#pragma HLS INLINE off
    pb_hls_u32 stop_count=0U;
    pb_hls_u32 rr=0U;
    while(stop_count<PB_ROLL_PES){
        pb_roll_done x={};
        pb_hls_u32 selected=PB_ROLL_NO_TASK;bool got=false;
#define PB_TRY_DONE(ID,STREAM) do { \
            if(!got){pb_roll_done y={}; if(STREAM.read_nb(y)){x=y;selected=ID;got=true;}} \
        } while(0)
        /* Static read_nb calls avoid the stale valid generated for a
         * runtime-selected FIFO mux in Vitis 2022.2.  The start point is
         * rotated explicitly, so this remains a registered round-robin
         * collector without an occupied-worker head-of-line wait. */
        if(rr==0U){PB_TRY_DONE(0U,e0);PB_TRY_DONE(1U,e1);PB_TRY_DONE(2U,e2);PB_TRY_DONE(3U,e3);PB_TRY_DONE(4U,e4);PB_TRY_DONE(5U,e5);PB_TRY_DONE(6U,e6);PB_TRY_DONE(7U,e7);}
        else if(rr==1U){PB_TRY_DONE(1U,e1);PB_TRY_DONE(2U,e2);PB_TRY_DONE(3U,e3);PB_TRY_DONE(4U,e4);PB_TRY_DONE(5U,e5);PB_TRY_DONE(6U,e6);PB_TRY_DONE(7U,e7);PB_TRY_DONE(0U,e0);}
        else if(rr==2U){PB_TRY_DONE(2U,e2);PB_TRY_DONE(3U,e3);PB_TRY_DONE(4U,e4);PB_TRY_DONE(5U,e5);PB_TRY_DONE(6U,e6);PB_TRY_DONE(7U,e7);PB_TRY_DONE(0U,e0);PB_TRY_DONE(1U,e1);}
        else if(rr==3U){PB_TRY_DONE(3U,e3);PB_TRY_DONE(4U,e4);PB_TRY_DONE(5U,e5);PB_TRY_DONE(6U,e6);PB_TRY_DONE(7U,e7);PB_TRY_DONE(0U,e0);PB_TRY_DONE(1U,e1);PB_TRY_DONE(2U,e2);}
        else if(rr==4U){PB_TRY_DONE(4U,e4);PB_TRY_DONE(5U,e5);PB_TRY_DONE(6U,e6);PB_TRY_DONE(7U,e7);PB_TRY_DONE(0U,e0);PB_TRY_DONE(1U,e1);PB_TRY_DONE(2U,e2);PB_TRY_DONE(3U,e3);}
        else if(rr==5U){PB_TRY_DONE(5U,e5);PB_TRY_DONE(6U,e6);PB_TRY_DONE(7U,e7);PB_TRY_DONE(0U,e0);PB_TRY_DONE(1U,e1);PB_TRY_DONE(2U,e2);PB_TRY_DONE(3U,e3);PB_TRY_DONE(4U,e4);}
        else if(rr==6U){PB_TRY_DONE(6U,e6);PB_TRY_DONE(7U,e7);PB_TRY_DONE(0U,e0);PB_TRY_DONE(1U,e1);PB_TRY_DONE(2U,e2);PB_TRY_DONE(3U,e3);PB_TRY_DONE(4U,e4);PB_TRY_DONE(5U,e5);}
        else {PB_TRY_DONE(7U,e7);PB_TRY_DONE(0U,e0);PB_TRY_DONE(1U,e1);PB_TRY_DONE(2U,e2);PB_TRY_DONE(3U,e3);PB_TRY_DONE(4U,e4);PB_TRY_DONE(5U,e5);PB_TRY_DONE(6U,e6);}
#undef PB_TRY_DONE
        if(!got){ap_wait();continue;}
        rr=(selected+1U)&(PB_ROLL_PES-1U);
        out.write(x);
        if(selected==0U)a0.write(true);else if(selected==1U)a1.write(true);
        else if(selected==2U)a2.write(true);else if(selected==3U)a3.write(true);
        else if(selected==4U)a4.write(true);else if(selected==5U)a5.write(true);
        else if(selected==6U)a6.write(true);else a7.write(true);
        if(x.task_id==PB_ROLL_NO_TASK){++stop_count;if(stop_count==PB_ROLL_PES)return;}
    }
}
#endif

static void pb_roll_send(pb_hls_u32 pe,const pb_global_worker_cmd &c,
    hls::stream<pb_global_worker_cmd> &q0,
    hls::stream<pb_global_worker_cmd> &q1,
    hls::stream<pb_global_worker_cmd> &q2,
    hls::stream<pb_global_worker_cmd> &q3,
    hls::stream<pb_global_worker_cmd> &q4,
    hls::stream<pb_global_worker_cmd> &q5,
    hls::stream<pb_global_worker_cmd> &q6,
    hls::stream<pb_global_worker_cmd> &q7)
{
#pragma HLS INLINE
    if(pe==0U)q0.write(c);else if(pe==1U)q1.write(c);
    else if(pe==2U)q2.write(c);else if(pe==3U)q3.write(c);
    else if(pe==4U)q4.write(c);else if(pe==5U)q5.write(c);
    else if(pe==6U)q6.write(c);else q7.write(c);
}

static void pb_roll_stops(
    hls::stream<pb_global_worker_cmd> &q0,
    hls::stream<pb_global_worker_cmd> &q1,
    hls::stream<pb_global_worker_cmd> &q2,
    hls::stream<pb_global_worker_cmd> &q3,
    hls::stream<pb_global_worker_cmd> &q4,
    hls::stream<pb_global_worker_cmd> &q5,
    hls::stream<pb_global_worker_cmd> &q6,
    hls::stream<pb_global_worker_cmd> &q7)
{
    pb_global_worker_cmd stop={};stop.task_id=PB_ROLL_NO_TASK;
    for(pb_hls_u32 pe=0U;pe<PB_ROLL_PES;++pe){
#pragma HLS UNROLL
        stop.pe_id=pe;pb_roll_send(pe,stop,q0,q1,q2,q3,q4,q5,q6,q7);
    }
}

/* The pool protocol deliberately uses one request and one response FIFO per
 * worker.  A single FIFO with eight writers would violate HLS dataflow's
 * single-writer rule; routing here keeps ownership explicit and makes the
 * pool_server the only process which dereferences the DDR pools. */
static void pb_pool_req_read(
    pb_hls_u32 worker, pb_pool_pkt &p,
    hls::stream<pb_pool_pkt> &q0,hls::stream<pb_pool_pkt> &q1,
    hls::stream<pb_pool_pkt> &q2,hls::stream<pb_pool_pkt> &q3,
    hls::stream<pb_pool_pkt> &q4,hls::stream<pb_pool_pkt> &q5,
    hls::stream<pb_pool_pkt> &q6,hls::stream<pb_pool_pkt> &q7)
{
#pragma HLS INLINE
    if(worker==0U)q0.read(p); else if(worker==1U)q1.read(p);
    else if(worker==2U)q2.read(p); else if(worker==3U)q3.read(p);
    else if(worker==4U)q4.read(p); else if(worker==5U)q5.read(p);
    else if(worker==6U)q6.read(p); else q7.read(p);
}

static void pb_pool_rsp_write(
    pb_hls_u32 worker, const pb_pool_pkt &p,
    hls::stream<pb_pool_pkt> &q0,hls::stream<pb_pool_pkt> &q1,
    hls::stream<pb_pool_pkt> &q2,hls::stream<pb_pool_pkt> &q3,
    hls::stream<pb_pool_pkt> &q4,hls::stream<pb_pool_pkt> &q5,
    hls::stream<pb_pool_pkt> &q6,hls::stream<pb_pool_pkt> &q7)
{
#pragma HLS INLINE
    if(worker==0U)q0.write(p); else if(worker==1U)q1.write(p);
    else if(worker==2U)q2.write(p); else if(worker==3U)q3.write(p);
    else if(worker==4U)q4.write(p); else if(worker==5U)q5.write(p);
    else if(worker==6U)q6.write(p); else q7.write(p);
}

static bool pb_pool_req_read_nb(
    pb_hls_u32 worker, pb_pool_pkt &p,
    hls::stream<pb_pool_pkt> &q0,hls::stream<pb_pool_pkt> &q1,
    hls::stream<pb_pool_pkt> &q2,hls::stream<pb_pool_pkt> &q3,
    hls::stream<pb_pool_pkt> &q4,hls::stream<pb_pool_pkt> &q5,
    hls::stream<pb_pool_pkt> &q6,hls::stream<pb_pool_pkt> &q7)
{
#pragma HLS INLINE
    /* empty()+read is used instead of read_nb here.  In Vitis HLS 2022.2
     * read_nb on a stream selected through a runtime mux can be lowered to a
     * combinational probe that never observes a token in RTL, although CSim
     * accepts it.  The explicit probe/read pair preserves nonblocking
     * arbitration while generating a registered FIFO-valid check. */
    if(worker==0U){if(q0.empty())return false;q0.read(p);return true;}
    if(worker==1U){if(q1.empty())return false;q1.read(p);return true;}
    if(worker==2U){if(q2.empty())return false;q2.read(p);return true;}
    if(worker==3U){if(q3.empty())return false;q3.read(p);return true;}
    if(worker==4U){if(q4.empty())return false;q4.read(p);return true;}
    if(worker==5U){if(q5.empty())return false;q5.read(p);return true;}
    if(worker==6U){if(q6.empty())return false;q6.read(p);return true;}
    if(q7.empty())return false;q7.read(p);return true;
}

/* One owner for all DDR pools.  Workers never receive a pool pointer.  The
 * server serializes stage/commit transactions, while the arithmetic kernels
 * execute on worker-local BRAM/LUTRAM staging arrays. */
static void pb_pool_server(
    const pb_global_matrix_desc desc[PB_ROLL_MAX_MATRICES], pb_hls_u32 matrices,
    const pb_hls_u32 *ptr_pool,pb_hls_u32 ptr_count,
    const pb_hls_u32 *pack_pool,pb_hls_u32 pack_count,
    pb_hls_lword *lane0_pool,pb_hls_lword *lane1_pool,
    pb_hls_lword *lane2_pool,pb_hls_lword *lane3_pool,pb_hls_u32 lane_count,
    hls::stream<pb_pool_pkt> &q0,hls::stream<pb_pool_pkt> &q1,
    hls::stream<pb_pool_pkt> &q2,hls::stream<pb_pool_pkt> &q3,
    hls::stream<pb_pool_pkt> &q4,hls::stream<pb_pool_pkt> &q5,
    hls::stream<pb_pool_pkt> &q6,hls::stream<pb_pool_pkt> &q7,
    hls::stream<pb_pool_pkt> &r0,hls::stream<pb_pool_pkt> &r1,
    hls::stream<pb_pool_pkt> &r2,hls::stream<pb_pool_pkt> &r3,
    hls::stream<pb_pool_pkt> &r4,hls::stream<pb_pool_pkt> &r5,
    hls::stream<pb_pool_pkt> &r6,hls::stream<pb_pool_pkt> &r7,
    hls::stream<pb_roll_pool_summary> &summary_out)
{
#pragma HLS INLINE off
    pb_roll_pool_summary pool_stats={};
#if defined(PB_ROLL_SHARED_PANEL_CACHE)
    /* Four address-hashed read-only panel banks.  This is the cache-storage
     * half of the banked data plane: a panel is kept once in shared URAM and
     * workers retain only their A accumulator tile.  The current transport
     * server remains the coherence point; the next integration step gives
     * each bank its own request arbiter without changing these tags/data. */
    pb_hls_lword panel_cache0[PB_ROLL_PANEL_CACHE_BANKS][PB_ROLL_PANEL_CACHE_WORDS];
    pb_hls_lword panel_cache1[PB_ROLL_PANEL_CACHE_BANKS][PB_ROLL_PANEL_CACHE_WORDS];
    pb_hls_lword panel_cache2[PB_ROLL_PANEL_CACHE_BANKS][PB_ROLL_PANEL_CACHE_WORDS];
    pb_hls_lword panel_cache3[PB_ROLL_PANEL_CACHE_BANKS][PB_ROLL_PANEL_CACHE_WORDS];
    pb_hls_u32 panel_matrix[PB_ROLL_PANEL_CACHE_BANKS];
    pb_hls_u32 panel_begin[PB_ROLL_PANEL_CACHE_BANKS];
    pb_hls_u32 panel_len[PB_ROLL_PANEL_CACHE_BANKS];
    bool panel_valid[PB_ROLL_PANEL_CACHE_BANKS];
#pragma HLS ARRAY_PARTITION variable=panel_cache0 complete dim=1
#pragma HLS ARRAY_PARTITION variable=panel_cache1 complete dim=1
#pragma HLS ARRAY_PARTITION variable=panel_cache2 complete dim=1
#pragma HLS ARRAY_PARTITION variable=panel_cache3 complete dim=1
#pragma HLS ARRAY_PARTITION variable=panel_matrix complete
#pragma HLS ARRAY_PARTITION variable=panel_begin complete
#pragma HLS ARRAY_PARTITION variable=panel_len complete
#pragma HLS ARRAY_PARTITION variable=panel_valid complete
#pragma HLS BIND_STORAGE variable=panel_cache0 type=ram_2p impl=uram
#pragma HLS BIND_STORAGE variable=panel_cache1 type=ram_2p impl=uram
#pragma HLS BIND_STORAGE variable=panel_cache2 type=ram_2p impl=uram
#pragma HLS BIND_STORAGE variable=panel_cache3 type=ram_2p impl=uram
    for(pb_hls_u32 bank=0U;bank<PB_ROLL_PANEL_CACHE_BANKS;++bank){
#pragma HLS UNROLL
        panel_valid[bank]=false;panel_matrix[bank]=PB_ROLL_NO_TASK;
        panel_begin[bank]=0U;panel_len[bank]=0U;
    }
#endif
#if defined(PB_ROLL_LOCAL_POOL_CACHE) && !defined(PB_ROLL_EXTERNAL_POOL_CACHE)
    /* Keep DDR ownership in pool_server, but make the transaction loop use a
     * local cache.  This removes concurrent AXI response back-pressure while
     * preserving the pool_req/rsp/commit/ack protocol. */
    pb_hls_u32 ptr_cache[PB_ROLL_PTR_POOL_CAP];
    pb_hls_u32 pack_cache[PB_ROLL_PACK_POOL_CAP];
    pb_hls_lword lane0_cache[PB_ROLL_LANE_POOL_CAP];
    pb_hls_lword lane1_cache[PB_ROLL_LANE_POOL_CAP];
    pb_hls_lword lane2_cache[PB_ROLL_LANE_POOL_CAP];
    pb_hls_lword lane3_cache[PB_ROLL_LANE_POOL_CAP];
#pragma HLS BIND_STORAGE variable=ptr_cache type=ram_2p impl=bram
#pragma HLS BIND_STORAGE variable=pack_cache type=ram_2p impl=bram
#pragma HLS BIND_STORAGE variable=lane0_cache type=ram_2p impl=uram
#pragma HLS BIND_STORAGE variable=lane1_cache type=ram_2p impl=uram
#pragma HLS BIND_STORAGE variable=lane2_cache type=ram_2p impl=uram
#pragma HLS BIND_STORAGE variable=lane3_cache type=ram_2p impl=uram
    for(pb_hls_u32 i=0U;i<ptr_count;++i){
#pragma HLS PIPELINE II=1
#if !defined(PB_ROLL_CACHE_SKIP_LOAD)
        ptr_cache[i]=ptr_pool[i];
#else
        ptr_cache[i]=0U;
#endif
    }
    for(pb_hls_u32 i=0U;i<pack_count;++i){
#pragma HLS PIPELINE II=1
#if !defined(PB_ROLL_CACHE_SKIP_LOAD)
        pack_cache[i]=pack_pool[i];
#else
        pack_cache[i]=0U;
#endif
    }
    for(pb_hls_u32 i=0U;i<lane_count;++i){
#pragma HLS PIPELINE II=1
#if !defined(PB_ROLL_CACHE_SKIP_LOAD)
        lane0_cache[i]=lane0_pool[i]; lane1_cache[i]=lane1_pool[i];
        lane2_cache[i]=lane2_pool[i]; lane3_cache[i]=lane3_pool[i];
#else
        lane0_cache[i]=0U; lane1_cache[i]=0U; lane2_cache[i]=0U; lane3_cache[i]=0U;
#endif
    }
    const pb_hls_u32 *pool_ptr=ptr_cache, *pool_pack=pack_cache;
    pb_hls_lword *pool_l0=lane0_cache, *pool_l1=lane1_cache;
    pb_hls_lword *pool_l2=lane2_cache, *pool_l3=lane3_cache;
#else
    const pb_hls_u32 *pool_ptr=ptr_pool, *pool_pack=pack_pool;
    pb_hls_lword *pool_l0=lane0_pool, *pool_l1=lane1_pool;
    pb_hls_lword *pool_l2=lane2_pool, *pool_l3=lane3_pool;
#endif
    /*
     * A commit must never make the shared server wait synchronously for all
     * of one worker's vector packets.  With real tile adapters, another
     * worker may need a TILE response while a conventional LU task is still
     * streaming its writeback.  The former implementation consumed a
     * COMMIT_HDR and then blocked in pb_pool_req_read(owner,...), producing a
     * head-of-line deadlock: the tile requester waited for s0 while the
     * server waited for an unrelated r1 packet.  Keep the small commit
     * descriptor per worker and consume each vector through the normal
     * arbiter instead.  This changes only transport scheduling; every packet
     * is still applied in the original per-worker order.
     */
    bool commit_active[PB_ROLL_PES];
    bool commit_tile[PB_ROLL_PES];
    pb_hls_u32 commit_matrix[PB_ROLL_PES];
    pb_hls_u32 commit_base[PB_ROLL_PES];
    pb_hls_u32 commit_count[PB_ROLL_PES];
    pb_hls_u32 commit_next[PB_ROLL_PES];
#pragma HLS ARRAY_PARTITION variable=commit_active complete
#pragma HLS ARRAY_PARTITION variable=commit_tile complete
#pragma HLS ARRAY_PARTITION variable=commit_matrix complete
#pragma HLS ARRAY_PARTITION variable=commit_base complete
#pragma HLS ARRAY_PARTITION variable=commit_count complete
#pragma HLS ARRAY_PARTITION variable=commit_next complete
    for(pb_hls_u32 w=0U;w<PB_ROLL_PES;++w){
#pragma HLS UNROLL
        commit_active[w]=false; commit_tile[w]=false;
        commit_matrix[w]=0U; commit_base[w]=0U;
        commit_count[w]=0U; commit_next[w]=0U;
    }
    pb_pool_pkt pending[PB_ROLL_PES];
    bool pending_valid[PB_ROLL_PES];
#pragma HLS ARRAY_PARTITION variable=pending complete
#pragma HLS ARRAY_PARTITION variable=pending_valid complete
    for(pb_hls_u32 w=0U;w<PB_ROLL_PES;++w){
#pragma HLS UNROLL
        pending_valid[w]=false;
    }
    pb_hls_u32 stopped=0U,rr=0U;
    while(stopped<PB_ROLL_PES){
        /* One registered head packet per worker removes fixed-priority
         * starvation and makes contention measurable.  Only local registers
         * are runtime-selected; all stream probes remain structurally
         * static, avoiding the Vitis 2022.2 stale-valid issue. */
        if(!pending_valid[0]&&!q0.empty()){q0.read(pending[0]);pending_valid[0]=true;}
        if(!pending_valid[1]&&!q1.empty()){q1.read(pending[1]);pending_valid[1]=true;}
        if(!pending_valid[2]&&!q2.empty()){q2.read(pending[2]);pending_valid[2]=true;}
        if(!pending_valid[3]&&!q3.empty()){q3.read(pending[3]);pending_valid[3]=true;}
        if(!pending_valid[4]&&!q4.empty()){q4.read(pending[4]);pending_valid[4]=true;}
        if(!pending_valid[5]&&!q5.empty()){q5.read(pending[5]);pending_valid[5]=true;}
        if(!pending_valid[6]&&!q6.empty()){q6.read(pending[6]);pending_valid[6]=true;}
        if(!pending_valid[7]&&!q7.empty()){q7.read(pending[7]);pending_valid[7]=true;}
        pb_hls_u32 bank_demand[PB_ROLL_PANEL_CACHE_BANKS]={};
#pragma HLS ARRAY_PARTITION variable=bank_demand complete
        for(pb_hls_u32 w=0U;w<PB_ROLL_PES;++w){
#pragma HLS UNROLL
            if(!pending_valid[w]||pending[w].op==PB_POOL_STOP)continue;
            const bool commit=pending[w].op==PB_POOL_COMMIT_HDR||
                pending[w].op==PB_POOL_COMMIT_VEC||
                pending[w].op==PB_POOL_TILE_COMMIT_HDR||
                pending[w].op==PB_POOL_TILE_COMMIT_VEC;
            const pb_hls_u32 bank=commit?(pending[w].matrix&(PB_ROLL_PANEL_CACHE_BANKS-1U)):
                ((pending[w].matrix^(pending[w].index/PB_ROLL_PANEL_CACHE_WORDS))&
                 (PB_ROLL_PANEL_CACHE_BANKS-1U));
            ++bank_demand[bank];
        }
        for(pb_hls_u32 bank=0U;bank<PB_ROLL_PANEL_CACHE_BANKS;++bank){
#pragma HLS UNROLL
            if(bank_demand[bank]>1U)++pool_stats.bank_conflict_cycles;
        }
        pb_pool_pkt p={}; bool got=false; pb_hls_u32 owner=0U;
        for(pb_hls_u32 off=0U;off<PB_ROLL_PES;++off){
#pragma HLS UNROLL
            const pb_hls_u32 candidate=(rr+off)&(PB_ROLL_PES-1U);
            if(!got&&pending_valid[candidate]){
                owner=candidate;p=pending[candidate];got=true;
            }
        }
        if(!got)continue;
        pending_valid[owner]=false;rr=(owner+1U)&(PB_ROLL_PES-1U);
        p.worker=owner;
        if(p.op==PB_POOL_STOP){++stopped;continue;}
        pb_pool_pkt out={};out.worker=owner;out.matrix=p.matrix;
        out.op=PB_POOL_STAGE_HDR;out.status=PB_HLS_OK;
        if(p.matrix>=matrices){out.status=PB_HLS_BAD_SIZE;pb_pool_rsp_write(owner,out,r0,r1,r2,r3,r4,r5,r6,r7);continue;}
        const pb_global_matrix_desc d=desc[p.matrix];
        const bool full_lane_op=p.op==PB_POOL_STAGE_REQ||p.op==PB_POOL_COMMIT_HDR;
        if(d.ptr_offset+d.ptr_length>ptr_count || d.pack_ptr_offset+d.pack_ptr_length>pack_count ||
           d.lane_offset+d.lane_length>lane_count || d.ptr_length>PB_STAGED_PTR_CAP ||
           d.pack_ptr_length>PB_STAGED_PTR_CAP ||
           (full_lane_op&&d.lane_length>PB_ROLL_WORKER_STAGE_CAP)){
            out.status=PB_HLS_BAD_SIZE;pb_pool_rsp_write(owner,out,r0,r1,r2,r3,r4,r5,r6,r7);continue;
        }
        if(p.op==PB_POOL_META_REQ){
            out.op=PB_POOL_META_HDR;
            out.ptr_len=d.ptr_length;out.pack_len=d.pack_ptr_length;out.lane_len=d.lane_length;
            pool_stats.ddr_read_bytes+=(pb_hls_u64)(d.ptr_length+d.pack_ptr_length)*sizeof(pb_hls_u32);
            pb_pool_rsp_write(owner,out,r0,r1,r2,r3,r4,r5,r6,r7);
            for(pb_hls_u32 i=0U;i<d.ptr_length;++i){pb_pool_pkt z={};z.worker=owner;z.op=PB_POOL_META_PTR;z.matrix=p.matrix;z.index=i;z.value_u32=pool_ptr[d.ptr_offset+i];pb_pool_rsp_write(owner,z,r0,r1,r2,r3,r4,r5,r6,r7);}
            for(pb_hls_u32 i=0U;i<d.pack_ptr_length;++i){pb_pool_pkt z={};z.worker=owner;z.op=PB_POOL_META_PACK;z.matrix=p.matrix;z.index=i;z.value_u32=pool_pack[d.pack_ptr_offset+i];pb_pool_rsp_write(owner,z,r0,r1,r2,r3,r4,r5,r6,r7);}
        } else if(p.op==PB_POOL_TILE_REQ){
            out.op=PB_POOL_TILE_HDR;out.index=p.index;out.lane_len=p.lane_len;
            if(p.index>d.lane_length||p.lane_len>d.lane_length-p.index){out.status=PB_HLS_BAD_SIZE;out.lane_len=0U;}
#if defined(PB_ROLL_SHARED_PANEL_CACHE)
            const pb_hls_u32 bank=(p.matrix^(p.index/PB_ROLL_PANEL_CACHE_WORDS))&
                (PB_ROLL_PANEL_CACHE_BANKS-1U);
            bool hit=panel_valid[bank] && panel_matrix[bank]==p.matrix &&
                p.index>=panel_begin[bank] &&
                p.index+p.lane_len<=panel_begin[bank]+panel_len[bank];
            if(out.status==PB_HLS_OK){
                if(hit)++pool_stats.cache_hits;
                else {
                    ++pool_stats.cache_misses;
                    pool_stats.ddr_read_bytes+=(pb_hls_u64)p.lane_len*4U*sizeof(pb_hls_lword);
                    if(p.lane_len<=PB_ROLL_PANEL_CACHE_WORDS){
                        panel_valid[bank]=false;
                        for(pb_hls_u32 j=0U;j<p.lane_len;++j){
#pragma HLS PIPELINE II=1
                            const pb_hls_u32 cq=d.lane_offset+p.index+j;
                            panel_cache0[bank][j]=pool_l0[cq];panel_cache1[bank][j]=pool_l1[cq];
                            panel_cache2[bank][j]=pool_l2[cq];panel_cache3[bank][j]=pool_l3[cq];
                        }
                        panel_matrix[bank]=p.matrix;panel_begin[bank]=p.index;
                        panel_len[bank]=p.lane_len;panel_valid[bank]=true;hit=true;
                    }
                }
            }
#else
            const bool hit=false;
            if(out.status==PB_HLS_OK){
                ++pool_stats.cache_misses;
                pool_stats.ddr_read_bytes+=(pb_hls_u64)p.lane_len*4U*sizeof(pb_hls_lword);
            }
#endif
            pb_pool_rsp_write(owner,out,r0,r1,r2,r3,r4,r5,r6,r7);
            if(out.status==PB_HLS_OK)for(pb_hls_u32 i=0U;i<p.lane_len;++i){
                pb_pool_pkt z={};z.worker=owner;z.op=PB_POOL_TILE_VEC;z.matrix=p.matrix;z.index=i;
                const pb_hls_u32 q=d.lane_offset+p.index+i;
#if defined(PB_ROLL_SHARED_PANEL_CACHE)
                if(hit && panel_valid[bank] && panel_matrix[bank]==p.matrix &&
                   p.index>=panel_begin[bank] &&
                   p.index+i<panel_begin[bank]+panel_len[bank]){
                    const pb_hls_u32 pi=p.index+i-panel_begin[bank];
                    z.value_lane=panel_cache0[bank][pi];z.value_lane1=panel_cache1[bank][pi];
                    z.value_lane2=panel_cache2[bank][pi];z.value_lane3=panel_cache3[bank][pi];
                } else {
                    z.value_lane=pool_l0[q];z.value_lane1=pool_l1[q];
                    z.value_lane2=pool_l2[q];z.value_lane3=pool_l3[q];
                }
#else
                z.value_lane=pool_l0[q];z.value_lane1=pool_l1[q];z.value_lane2=pool_l2[q];z.value_lane3=pool_l3[q];
#endif
                pb_pool_rsp_write(owner,z,r0,r1,r2,r3,r4,r5,r6,r7);
            }
        } else if(p.op==PB_POOL_TILE_COMMIT_HDR){
            if(commit_active[owner] || p.index>d.lane_length ||
               p.lane_len>d.lane_length-p.index){
                out.op=PB_POOL_TILE_COMMIT_ACK;out.status=PB_HLS_BAD_SIZE;
                pb_pool_rsp_write(owner,out,r0,r1,r2,r3,r4,r5,r6,r7);
            } else if(p.lane_len==0U){
                // Empty CSC column: no VEC follows. The empty range has no
                // writes or cache invalidations to drain before acknowledging.
                out.op=PB_POOL_TILE_COMMIT_ACK;
                pb_pool_rsp_write(owner,out,r0,r1,r2,r3,r4,r5,r6,r7);
            } else {
                commit_active[owner]=true;commit_tile[owner]=true;
                commit_matrix[owner]=p.matrix;commit_base[owner]=p.index;
                commit_count[owner]=p.lane_len;commit_next[owner]=0U;
            }
        } else if(p.op==PB_POOL_TILE_COMMIT_VEC){
            if(!commit_active[owner] || !commit_tile[owner] ||
               p.matrix!=commit_matrix[owner] || p.index!=commit_next[owner]){
                out.op=PB_POOL_TILE_COMMIT_ACK;out.status=PB_HLS_BAD_PATTERN;
                commit_active[owner]=false;
                pb_pool_rsp_write(owner,out,r0,r1,r2,r3,r4,r5,r6,r7);
            } else {
                const pb_global_matrix_desc cd=desc[commit_matrix[owner]];
                const pb_hls_u32 q=cd.lane_offset+commit_base[owner]+p.index;
                pool_l0[q]=p.value_lane;pool_l1[q]=p.value_lane1;
                pool_l2[q]=p.value_lane2;pool_l3[q]=p.value_lane3;
                pool_stats.ddr_write_bytes+=4U*sizeof(pb_hls_lword);
#if defined(PB_ROLL_SHARED_PANEL_CACHE)
                /* Do not mutate a nominally read-only cache line while a
                 * target transaction is being committed.  The future split
                 * data plane has an independent target server, so coherence
                 * is expressed as invalidate-before-ACK rather than as an
                 * in-place cache update.  Keeping the same rule here makes
                 * the single-server and split-server dependency-release
                 * points identical. */
#endif
                ++commit_next[owner];
                if(commit_next[owner]==commit_count[owner]){
                    /* This loop is the single-server equivalent of the
                     * panel-bank invalidation/ACK handshake: all overlapping
                     * cache lines are invalid before COMMIT_ACK is visible to
                     * the worker and hence before a successor can be freed. */
#if defined(PB_ROLL_SHARED_PANEL_CACHE)
                    const pb_hls_u32 committed_begin=commit_base[owner];
                    const pb_hls_u32 committed_end=committed_begin+commit_count[owner];
                    for(pb_hls_u32 bank=0U;bank<PB_ROLL_PANEL_CACHE_BANKS;++bank){
#pragma HLS UNROLL
                        const pb_hls_u32 cached_end=panel_begin[bank]+panel_len[bank];
                        if(panel_valid[bank] && panel_matrix[bank]==commit_matrix[owner] &&
                           committed_begin<cached_end && panel_begin[bank]<committed_end)
                            panel_valid[bank]=false;
                    }
#endif
                    commit_active[owner]=false;out.op=PB_POOL_TILE_COMMIT_ACK;
                    pb_pool_rsp_write(owner,out,r0,r1,r2,r3,r4,r5,r6,r7);
                }
            }
        } else if(p.op==PB_POOL_STAGE_REQ){
#if defined(PB_ROLL_POOL_STUB_MEMORY)
            /* Protocol-only smoke build: exercise req/rsp/commit/ack without
             * issuing AXI traffic.  This separates a stream handshake issue
             * from the DDR adapter; production builds do not define it. */
            out.ptr_len=0U;out.pack_len=0U;out.lane_len=0U;
            pb_pool_rsp_write(owner,out,r0,r1,r2,r3,r4,r5,r6,r7);
#else
            out.ptr_len=d.ptr_length;out.pack_len=d.pack_ptr_length;out.lane_len=d.lane_length;
            pool_stats.ddr_read_bytes+=(pb_hls_u64)(d.ptr_length+d.pack_ptr_length)*sizeof(pb_hls_u32)+
                (pb_hls_u64)d.lane_length*4U*sizeof(pb_hls_lword);
            pb_pool_rsp_write(owner,out,r0,r1,r2,r3,r4,r5,r6,r7);
            for(pb_hls_u32 i=0U;i<d.ptr_length;++i){pb_pool_pkt z={};z.worker=owner;z.op=PB_POOL_STAGE_PTR;z.matrix=p.matrix;z.index=i;z.value_u32=pool_ptr[d.ptr_offset+i];pb_pool_rsp_write(owner,z,r0,r1,r2,r3,r4,r5,r6,r7);}
            for(pb_hls_u32 i=0U;i<d.pack_ptr_length;++i){pb_pool_pkt z={};z.worker=owner;z.op=PB_POOL_STAGE_PACK;z.matrix=p.matrix;z.index=i;z.value_u32=pool_pack[d.pack_ptr_offset+i];pb_pool_rsp_write(owner,z,r0,r1,r2,r3,r4,r5,r6,r7);}
            for(pb_hls_u32 i=0U;i<d.lane_length;++i){
                pb_pool_pkt z={};z.worker=owner;z.matrix=p.matrix;z.index=i;
                const pb_hls_u32 q=d.lane_offset+i;
                z.op=PB_POOL_STAGE_VEC;
                z.value_lane=pool_l0[q];z.value_lane1=pool_l1[q];
                z.value_lane2=pool_l2[q];z.value_lane3=pool_l3[q];
                pb_pool_rsp_write(owner,z,r0,r1,r2,r3,r4,r5,r6,r7);
            }
#endif
        } else if(p.op==PB_POOL_COMMIT_HDR){
#if defined(PB_ROLL_POOL_STUB_MEMORY)
            out.op=PB_POOL_COMMIT_ACK;out.status=PB_HLS_OK;pb_pool_rsp_write(owner,out,r0,r1,r2,r3,r4,r5,r6,r7);
#else
            if(commit_active[owner] || p.lane_len!=d.lane_length ||
               p.lane_len>PB_ROLL_WORKER_STAGE_CAP){
                out.op=PB_POOL_COMMIT_ACK;out.status=PB_HLS_BAD_SIZE;
                pb_pool_rsp_write(owner,out,r0,r1,r2,r3,r4,r5,r6,r7);
            } else if(p.lane_len==0U){
                out.op=PB_POOL_COMMIT_ACK;
                pb_pool_rsp_write(owner,out,r0,r1,r2,r3,r4,r5,r6,r7);
            } else {
                commit_active[owner]=true;commit_tile[owner]=false;
                commit_matrix[owner]=p.matrix;commit_base[owner]=0U;
                commit_count[owner]=p.lane_len;commit_next[owner]=0U;
            }
#endif
        } else if(p.op==PB_POOL_COMMIT_VEC){
#if defined(PB_ROLL_POOL_STUB_MEMORY)
            out.op=PB_POOL_COMMIT_ACK;out.status=PB_HLS_BAD_PATTERN;
            pb_pool_rsp_write(owner,out,r0,r1,r2,r3,r4,r5,r6,r7);
#else
            if(!commit_active[owner] || commit_tile[owner] ||
               p.matrix!=commit_matrix[owner] || p.index!=commit_next[owner]){
                out.op=PB_POOL_COMMIT_ACK;out.status=PB_HLS_BAD_PATTERN;
                commit_active[owner]=false;
                pb_pool_rsp_write(owner,out,r0,r1,r2,r3,r4,r5,r6,r7);
            } else {
                const pb_global_matrix_desc cd=desc[commit_matrix[owner]];
                const pb_hls_u32 q=cd.lane_offset+p.index;
                pool_l0[q]=p.value_lane;pool_l1[q]=p.value_lane1;
                pool_l2[q]=p.value_lane2;pool_l3[q]=p.value_lane3;
                pool_stats.ddr_write_bytes+=4U*sizeof(pb_hls_lword);
                ++commit_next[owner];
                if(commit_next[owner]==commit_count[owner]){
#if defined(PB_ROLL_SHARED_PANEL_CACHE)
                    const pb_hls_u32 committed_begin=0U;
                    const pb_hls_u32 committed_end=commit_count[owner];
                    for(pb_hls_u32 bank=0U;bank<PB_ROLL_PANEL_CACHE_BANKS;++bank){
#pragma HLS UNROLL
                        const pb_hls_u32 cached_end=panel_begin[bank]+panel_len[bank];
                        if(panel_valid[bank] && panel_matrix[bank]==commit_matrix[owner] &&
                           committed_begin<cached_end && panel_begin[bank]<committed_end)
                            panel_valid[bank]=false;
                    }
#endif
                    commit_active[owner]=false;out.op=PB_POOL_COMMIT_ACK;
                    pb_pool_rsp_write(owner,out,r0,r1,r2,r3,r4,r5,r6,r7);
                }
            }
#endif
        } else {out.status=PB_HLS_BAD_PATTERN;pb_pool_rsp_write(owner,out,r0,r1,r2,r3,r4,r5,r6,r7);}
    }
#if defined(PB_ROLL_LOCAL_POOL_CACHE) && !defined(PB_ROLL_EXTERNAL_POOL_CACHE)
    for(pb_hls_u32 i=0U;i<lane_count;++i){
#pragma HLS PIPELINE II=1
        lane0_pool[i]=lane0_cache[i]; lane1_pool[i]=lane1_cache[i];
        lane2_pool[i]=lane2_cache[i]; lane3_pool[i]=lane3_cache[i];
    }
#endif
    summary_out.write(pool_stats);
}

static pb_hls_u32 pb_pool_worker_stage(
    pb_hls_u32 worker,pb_hls_u32 matrix,
    hls::stream<pb_pool_pkt> &req,hls::stream<pb_pool_pkt> &rsp,
    pb_hls_u32 *pp,pb_hls_u32 *kp,pb_hls_lword *v0,pb_hls_lword *v1,
    pb_hls_lword *v2,pb_hls_lword *v3,pb_hls_u32 &n)
{
#pragma HLS INLINE off
    pb_pool_pkt rq={};rq.worker=worker;rq.op=PB_POOL_STAGE_REQ;rq.matrix=matrix;req.write(rq);
    pb_pool_pkt h=rsp.read();
    if(h.status!=PB_HLS_OK||h.op!=PB_POOL_STAGE_HDR||h.ptr_len>PB_STAGED_PTR_CAP||
       h.pack_len>PB_STAGED_PTR_CAP||h.lane_len>PB_ROLL_WORKER_STAGE_CAP)return PB_HLS_BAD_SIZE;
    n=h.lane_len;
    for(pb_hls_u32 i=0U;i<h.ptr_len;++i){pb_pool_pkt z=rsp.read();if(z.op!=PB_POOL_STAGE_PTR||z.index!=i)return PB_HLS_BAD_PATTERN;pp[i]=z.value_u32;}
    for(pb_hls_u32 i=0U;i<h.pack_len;++i){pb_pool_pkt z=rsp.read();if(z.op!=PB_POOL_STAGE_PACK||z.index!=i)return PB_HLS_BAD_PATTERN;kp[i]=z.value_u32;}
    for(pb_hls_u32 i=0U;i<h.lane_len;++i){
#pragma HLS PIPELINE II=1
        const pb_pool_pkt z=rsp.read();
        if(z.op!=PB_POOL_STAGE_VEC||z.index!=i)return PB_HLS_BAD_PATTERN;
        v0[i]=z.value_lane;v1[i]=z.value_lane1;v2[i]=z.value_lane2;v3[i]=z.value_lane3;
    }
    return PB_HLS_OK;
}

/* Keep the request write and the response read in separate HLS call
 * boundaries.  If they are placed in one helper, Vitis HLS 2022.2 can use
 * the not-yet-valid response header as a guard for the request write.  The
 * resulting RTL waits for a response before it has emitted the request. */
static void pb_pool_worker_stage_send(
    pb_hls_u32 worker,pb_hls_u32 matrix,hls::stream<pb_pool_pkt> &req)
{
#pragma HLS INLINE off
    pb_pool_pkt rq={};rq.worker=worker;rq.op=PB_POOL_STAGE_REQ;rq.matrix=matrix;
    req.write(rq);
}

static pb_hls_u32 pb_pool_worker_stage_recv(
    hls::stream<pb_pool_pkt> &rsp,
    pb_hls_u32 *pp,pb_hls_u32 *kp,pb_hls_lword *v0,pb_hls_lword *v1,
    pb_hls_lword *v2,pb_hls_lword *v3,pb_hls_u32 &n)
{
#pragma HLS INLINE off
    pb_pool_pkt h=rsp.read();
    if(h.status!=PB_HLS_OK||h.op!=PB_POOL_STAGE_HDR||h.ptr_len>PB_STAGED_PTR_CAP||
       h.pack_len>PB_STAGED_PTR_CAP||h.lane_len>PB_ROLL_WORKER_STAGE_CAP)return PB_HLS_BAD_SIZE;
    n=h.lane_len;
    for(pb_hls_u32 i=0U;i<h.ptr_len;++i){pb_pool_pkt z=rsp.read();
        if(z.op!=PB_POOL_STAGE_PTR||z.index!=i)return PB_HLS_BAD_PATTERN;pp[i]=z.value_u32;}
    for(pb_hls_u32 i=0U;i<h.pack_len;++i){pb_pool_pkt z=rsp.read();
        if(z.op!=PB_POOL_STAGE_PACK||z.index!=i)return PB_HLS_BAD_PATTERN;kp[i]=z.value_u32;}
    for(pb_hls_u32 i=0U;i<h.lane_len;++i){
#pragma HLS PIPELINE II=1
        const pb_pool_pkt z=rsp.read();
        if(z.op!=PB_POOL_STAGE_VEC||z.index!=i)return PB_HLS_BAD_PATTERN;
        v0[i]=z.value_lane;v1[i]=z.value_lane1;v2[i]=z.value_lane2;v3[i]=z.value_lane3;
    }
    return PB_HLS_OK;
}

static pb_hls_u32 pb_pool_worker_commit(
    pb_hls_u32 worker,pb_hls_u32 matrix,pb_hls_u32 n,
    hls::stream<pb_pool_pkt> &req,hls::stream<pb_pool_pkt> &rsp,
    const pb_hls_lword *v0,const pb_hls_lword *v1,const pb_hls_lword *v2,const pb_hls_lword *v3)
{
#pragma HLS INLINE off
    pb_pool_pkt h={};h.worker=worker;h.op=PB_POOL_COMMIT_HDR;h.matrix=matrix;h.lane_len=n;req.write(h);
    for(pb_hls_u32 lane=0U;lane<4U;++lane)for(pb_hls_u32 i=0U;i<n;++i){pb_pool_pkt z={};z.worker=worker;z.op=PB_POOL_COMMIT_L0+lane;z.matrix=matrix;z.index=i;z.value_lane=lane==0U?v0[i]:(lane==1U?v1[i]:(lane==2U?v2[i]:v3[i]));req.write(z);}
    pb_pool_pkt a=rsp.read();return a.op==PB_POOL_COMMIT_ACK?a.status:PB_HLS_BAD_PATTERN;
}

static void pb_pool_worker_commit_send(
    pb_hls_u32 worker,pb_hls_u32 matrix,pb_hls_u32 n,
    hls::stream<pb_pool_pkt> &req,
    const pb_hls_lword *v0,const pb_hls_lword *v1,const pb_hls_lword *v2,const pb_hls_lword *v3)
{
#pragma HLS INLINE off
    pb_pool_pkt h={};h.worker=worker;h.op=PB_POOL_COMMIT_HDR;h.matrix=matrix;h.lane_len=n;req.write(h);
    for(pb_hls_u32 i=0U;i<n;++i){pb_pool_pkt z={};z.worker=worker;z.op=PB_POOL_COMMIT_VEC;z.matrix=matrix;z.index=i;
        z.value_lane=v0[i];z.value_lane1=v1[i];z.value_lane2=v2[i];z.value_lane3=v3[i];req.write(z);}
}

static pb_hls_u32 pb_pool_worker_commit_recv(hls::stream<pb_pool_pkt> &rsp)
{
#pragma HLS INLINE off
    pb_pool_pkt a=rsp.read();return a.op==PB_POOL_COMMIT_ACK?a.status:PB_HLS_BAD_PATTERN;
}

#if defined(PB_ROLL_REAL_TILE_ADAPTER)
static void pb_pool_worker_meta_send(
    pb_hls_u32 worker,pb_hls_u32 matrix,hls::stream<pb_pool_pkt> &req)
{
#pragma HLS INLINE off
    pb_pool_pkt q={};q.worker=worker;q.op=PB_POOL_META_REQ;q.matrix=matrix;req.write(q);
}

static pb_hls_u32 pb_pool_worker_meta_recv(
    hls::stream<pb_pool_pkt> &rsp,pb_hls_u32 *ptr,pb_hls_u32 *pack,
    pb_hls_u32 &lane_len)
{
#pragma HLS INLINE off
    const pb_pool_pkt h=rsp.read();
    if(h.status!=PB_HLS_OK||h.op!=PB_POOL_META_HDR||
       h.ptr_len>PB_STAGED_PTR_CAP||h.pack_len>PB_STAGED_PTR_CAP)
        return PB_HLS_BAD_SIZE;
    lane_len=h.lane_len;
    for(pb_hls_u32 i=0U;i<h.ptr_len;++i){
#pragma HLS PIPELINE II=1
        const pb_pool_pkt z=rsp.read();
        if(z.op!=PB_POOL_META_PTR||z.index!=i)return PB_HLS_BAD_PATTERN;
        ptr[i]=z.value_u32;
    }
    for(pb_hls_u32 i=0U;i<h.pack_len;++i){
#pragma HLS PIPELINE II=1
        const pb_pool_pkt z=rsp.read();
        if(z.op!=PB_POOL_META_PACK||z.index!=i)return PB_HLS_BAD_PATTERN;
        pack[i]=z.value_u32;
    }
    return PB_HLS_OK;
}

static pb_hls_u32 pb_pool_worker_meta_recv_ex(
    hls::stream<pb_pool_pkt> &rsp,pb_hls_u32 *ptr,pb_hls_u32 *pack,
    pb_hls_u32 &ptr_len,pb_hls_u32 &pack_len,pb_hls_u32 &lane_len)
{
#pragma HLS INLINE off
    const pb_pool_pkt h=rsp.read();
    if(h.status!=PB_HLS_OK||h.op!=PB_POOL_META_HDR||
       h.ptr_len>PB_STAGED_PTR_CAP||h.pack_len>PB_STAGED_PTR_CAP)
        return PB_HLS_BAD_SIZE;
    ptr_len=h.ptr_len;pack_len=h.pack_len;lane_len=h.lane_len;
    for(pb_hls_u32 i=0U;i<ptr_len;++i){
#pragma HLS PIPELINE II=1
        const pb_pool_pkt z=rsp.read();
        if(z.op!=PB_POOL_META_PTR||z.index!=i)return PB_HLS_BAD_PATTERN;
        ptr[i]=z.value_u32;
    }
    for(pb_hls_u32 i=0U;i<pack_len;++i){
#pragma HLS PIPELINE II=1
        const pb_pool_pkt z=rsp.read();
        if(z.op!=PB_POOL_META_PACK||z.index!=i)return PB_HLS_BAD_PATTERN;
        pack[i]=z.value_u32;
    }
    return PB_HLS_OK;
}

static void pb_pool_worker_tile_send(
    pb_hls_u32 worker,pb_hls_u32 matrix,pb_hls_u32 word_begin,
    pb_hls_u32 words,hls::stream<pb_pool_pkt> &req)
{
#pragma HLS INLINE off
    pb_pool_pkt q={};q.worker=worker;q.op=PB_POOL_TILE_REQ;q.matrix=matrix;
    q.index=word_begin;q.lane_len=words;req.write(q);
}

static pb_hls_u32 pb_pool_worker_tile_recv(
    hls::stream<pb_pool_pkt> &rsp,pb_hls_u32 expected_begin,
    pb_hls_u32 expected_words,pb_hls_lword *v0,pb_hls_lword *v1,
    pb_hls_lword *v2,pb_hls_lword *v3)
{
#pragma HLS INLINE off
    const pb_pool_pkt h=rsp.read();
    if(h.status!=PB_HLS_OK||h.op!=PB_POOL_TILE_HDR||h.index!=expected_begin||
       h.lane_len!=expected_words||expected_words>PB_ROLL_TILE_LANE_CAP)
        return PB_HLS_BAD_SIZE;
    for(pb_hls_u32 i=0U;i<expected_words;++i){
#pragma HLS PIPELINE II=1
        const pb_pool_pkt z=rsp.read();
        if(z.op!=PB_POOL_TILE_VEC||z.index!=i)return PB_HLS_BAD_PATTERN;
        v0[i]=z.value_lane;v1[i]=z.value_lane1;v2[i]=z.value_lane2;v3[i]=z.value_lane3;
    }
    return PB_HLS_OK;
}

static pb_hls_u32 pb_pool_worker_tile_commit(
    pb_hls_u32 worker,pb_hls_u32 matrix,pb_hls_u32 word_begin,
    pb_hls_u32 words,hls::stream<pb_pool_pkt> &req,hls::stream<pb_pool_pkt> &rsp,
    const pb_hls_lword *v0,const pb_hls_lword *v1,
    const pb_hls_lword *v2,const pb_hls_lword *v3)
{
#pragma HLS INLINE off
    pb_pool_pkt h={};h.worker=worker;h.op=PB_POOL_TILE_COMMIT_HDR;h.matrix=matrix;
    h.index=word_begin;h.lane_len=words;req.write(h);
    for(pb_hls_u32 i=0U;i<words;++i){
#pragma HLS PIPELINE II=1
        pb_pool_pkt z={};z.worker=worker;z.op=PB_POOL_TILE_COMMIT_VEC;z.matrix=matrix;z.index=i;
        z.value_lane=v0[i];z.value_lane1=v1[i];z.value_lane2=v2[i];z.value_lane3=v3[i];req.write(z);
    }
    const pb_pool_pkt a=rsp.read();
    return a.op==PB_POOL_TILE_COMMIT_ACK?a.status:PB_HLS_BAD_PATTERN;
}

static pb_hls_u32 pb_roll_tile_meta(
    const pb_hls_u32 *ptr,const pb_hls_u32 *pack,pb_hls_u32 col_begin,
    pb_hls_u32 col_end,pb_hls_u32 *tile_ptr,pb_hls_u32 *tile_pack,
    pb_hls_u32 &word_begin,pb_hls_u32 &words)
{
#pragma HLS INLINE off
    if(col_end<=col_begin||col_end-col_begin>PB_ROLL_TILE_COLS)return PB_HLS_BAD_SIZE;
    const pb_hls_u32 p0=ptr[col_begin],w0=pack[col_begin];
    word_begin=w0;words=pack[col_end]-w0;
    if(words>PB_ROLL_TILE_LANE_CAP)return PB_HLS_BAD_SIZE;
    for(pb_hls_u32 i=0U;i<=col_end-col_begin;++i){
#pragma HLS PIPELINE II=1
        tile_ptr[i]=ptr[col_begin+i]-p0;tile_pack[i]=pack[col_begin+i]-w0;
    }
    return PB_HLS_OK;
}

#if defined(PB_ROLL_STREAMED_LU_TILES)
/* GETRF and TSTRF are not column-independent: a later column consumes state
 * produced by earlier columns.  The old rolling worker therefore staged the
 * complete A/L/U operands and instantiated the original full-block kernel in
 * addition to the tiled GESSM datapath.  The helpers below keep only one CSC4
 * column in a worker buffer.  Cross-column state is the row accumulator (and
 * the TSTRF active-row tag); canonical matrix storage remains in pool_server.
 */
static pb_hls_u32 pb_roll_lword_row(pb_hls_lword x)
{
#pragma HLS INLINE
    return (pb_hls_u32)(x&0xffffffffULL);
}

static pb_hls_f32 pb_roll_lword_value(pb_hls_lword x)
{
#pragma HLS INLINE
    union { pb_hls_u32 u; pb_hls_f32 f; } b;
    b.u=(pb_hls_u32)(x>>32);return b.f;
}

static pb_hls_lword pb_roll_lword_with_value(pb_hls_lword x,pb_hls_f32 v)
{
#pragma HLS INLINE
    union { pb_hls_u32 u; pb_hls_f32 f; } b;
    b.f=v;return ((pb_hls_lword)b.u<<32)|(x&0xffffffffULL);
}

static pb_hls_lword pb_roll_column_get(
    const pb_hls_lword *v0,const pb_hls_lword *v1,
    const pb_hls_lword *v2,const pb_hls_lword *v3,pb_hls_u32 local)
{
#pragma HLS INLINE
    const pb_hls_u32 w=local>>2U;
    switch(local&3U){case 0U:return v0[w];case 1U:return v1[w];
    case 2U:return v2[w];default:return v3[w];}
}

static void pb_roll_column_put(
    pb_hls_lword *v0,pb_hls_lword *v1,pb_hls_lword *v2,pb_hls_lword *v3,
    pb_hls_u32 local,pb_hls_f32 value)
{
#pragma HLS INLINE
    const pb_hls_u32 w=local>>2U;
    switch(local&3U){case 0U:v0[w]=pb_roll_lword_with_value(v0[w],value);break;
    case 1U:v1[w]=pb_roll_lword_with_value(v1[w],value);break;
    case 2U:v2[w]=pb_roll_lword_with_value(v2[w],value);break;
    default:v3[w]=pb_roll_lword_with_value(v3[w],value);break;}
}

#if (defined(PB_GETRF_PAIR_PROBE) || defined(PB_M9_HOST_TRANSPORT)) && !defined(__SYNTHESIS__)
// Sequential CSim only. RTL uses the real pool, including commit/ACK.
static void pb_probe_host_read(unsigned,unsigned,unsigned,pb_hls_lword*,pb_hls_lword*,pb_hls_lword*,pb_hls_lword*);
static void pb_probe_host_write(unsigned,unsigned,unsigned,const pb_hls_lword*,const pb_hls_lword*,const pb_hls_lword*,const pb_hls_lword*);
#endif
static pb_hls_u32 pb_roll_fetch_column(
    pb_hls_u32 worker,pb_hls_u32 matrix,const pb_hls_u32 *ptr,
    const pb_hls_u32 *pack,pb_hls_u32 col,
    pb_hls_lword *v0,pb_hls_lword *v1,pb_hls_lword *v2,pb_hls_lword *v3,
    hls::stream<pb_pool_pkt> &req,hls::stream<pb_pool_pkt> &rsp,
    pb_hls_u64 &read_bytes,pb_hls_u32 &nnz,pb_hls_u32 &words)
{
#pragma HLS INLINE off
    nnz=ptr[col+1U]-ptr[col];words=pack[col+1U]-pack[col];
    if(words>PB_ROLL_TILE_LANE_CAP||nnz>words*4U)return PB_HLS_BAD_SIZE;
#if (defined(PB_GETRF_PAIR_PROBE) || defined(PB_M9_HOST_TRANSPORT)) && !defined(__SYNTHESIS__)
    pb_probe_host_read(matrix,pack[col],words,v0,v1,v2,v3);
    read_bytes+=(pb_hls_u64)words*32;return PB_HLS_OK;
#endif
    pb_pool_worker_tile_send(worker,matrix,pack[col],words,req);
#ifdef __SYNTHESIS__
    /* Separate a blocking request from its causally dependent response.
     * HLS 2022.2 otherwise schedules the combinational send enable under
     * recv.ap_done. The server cannot produce that response before send. */
    ap_wait();
#endif
    const pb_hls_u32 st=pb_pool_worker_tile_recv(rsp,pack[col],words,v0,v1,v2,v3);
    if(st==PB_HLS_OK)read_bytes+=(pb_hls_u64)words*4U*sizeof(pb_hls_lword);
    return st;
}

static pb_hls_u32 pb_roll_commit_column(
    pb_hls_u32 worker,pb_hls_u32 matrix,const pb_hls_u32 *pack,
    pb_hls_u32 col,pb_hls_u32 words,
    const pb_hls_lword *v0,const pb_hls_lword *v1,
    const pb_hls_lword *v2,const pb_hls_lword *v3,
    hls::stream<pb_pool_pkt> &req,hls::stream<pb_pool_pkt> &rsp,
    pb_hls_u64 &write_bytes)
{
#pragma HLS INLINE off
#if (defined(PB_GETRF_PAIR_PROBE) || defined(PB_M9_HOST_TRANSPORT)) && !defined(__SYNTHESIS__)
    pb_probe_host_write(matrix,pack[col],words,v0,v1,v2,v3);
    write_bytes+=(pb_hls_u64)words*32;return PB_HLS_OK;
#endif
    const pb_hls_u32 st=pb_pool_worker_tile_commit(worker,matrix,pack[col],words,
        req,rsp,v0,v1,v2,v3);
    if(st==PB_HLS_OK)write_bytes+=(pb_hls_u64)words*4U*sizeof(pb_hls_lword);
    return st;
}

static pb_hls_f32 pb_roll_acc_get(
    const pb_hls_f32 *base,const pb_hls_f32 *d0,const pb_hls_f32 *d1,
    const pb_hls_f32 *d2,const pb_hls_f32 *d3,pb_hls_u32 row)
{
#pragma HLS INLINE
    /* Parentheses intentionally match pb_private_get4 exactly. */
    return base[row]+(d0[row]+d1[row])+(d2[row]+d3[row]);
}

template<int PE>
static pb_hls_u32 pb_roll_streamed_getrf_tstrf(
    const pb_global_worker_cmd &c,
    const pb_hls_u32 *ap,const pb_hls_u32 *app,
    const pb_hls_u32 *lp,const pb_hls_u32 *lpp,
    const pb_hls_u32 *up,const pb_hls_u32 *upp,
    pb_hls_lword *a0,pb_hls_lword *a1,pb_hls_lword *a2,pb_hls_lword *a3,
    pb_hls_lword *src0,pb_hls_lword *src1,pb_hls_lword *src2,pb_hls_lword *src3,
    pb_hls_lword *u0,pb_hls_lword *u1,pb_hls_lword *u2,pb_hls_lword *u3,
    hls::stream<pb_pool_pkt> &req,hls::stream<pb_pool_pkt> &rsp,
    pb_hls_u64 &read_bytes,pb_hls_u64 &write_bytes PB_ROLL_BUSY_PARAM)
{
#pragma HLS INLINE off
    if((c.kind!=PB_LU_SHARED_GETRF&&c.kind!=PB_LU_SHARED_TSTRF)||
       c.a_rows==0U||c.a_cols==0U||c.a_rows>PB_HLS_MAX_N||c.a_cols>PB_HLS_MAX_N)
        return PB_HLS_BAD_SIZE;
    if(c.kind==PB_LU_SHARED_GETRF&&
       (c.a_rows!=c.a_cols||c.shared_dim!=c.a_rows))return PB_HLS_BAD_SIZE;

    PB_ROLL_BUSY_MARK(PB_ROLL_BUSY_COMPUTE);
    pb_hls_f32 base[PB_HLS_MAX_N],d0[PB_HLS_MAX_N],d1[PB_HLS_MAX_N];
    pb_hls_f32 d2[PB_HLS_MAX_N],d3[PB_HLS_MAX_N];
    pb_hls_u32 mark[PB_HLS_MAX_N];
#pragma HLS BIND_STORAGE variable=base type=ram_2p impl=bram
#pragma HLS BIND_STORAGE variable=d0 type=ram_2p impl=bram
#pragma HLS BIND_STORAGE variable=d1 type=ram_2p impl=bram
#pragma HLS BIND_STORAGE variable=d2 type=ram_2p impl=bram
#pragma HLS BIND_STORAGE variable=d3 type=ram_2p impl=bram
#pragma HLS BIND_STORAGE variable=mark type=ram_2p impl=bram

    for(pb_hls_u32 r=0U;r<c.a_rows;++r){
#pragma HLS PIPELINE II=1
        mark[r]=0U;
    }
#if defined(PB_GETRF_CERTIFIED_U_ORDER) && defined(PB_GETRF_PAIR_PROBE)
#error "The production U predecessor traversal is not the single-column probe"
#endif
#if defined(PB_GETRF_PAIR_PROBE)
    const bool sparse=(c.task_id>>31)!=0U;
    const unsigned first=c.task_id&0x7fffffffU;
    for(pb_hls_u32 col=first;col==first && col<c.a_cols;++col){
#elif defined(PB_ISOLATED_TSTRF_COLUMN_TEST)
    // Isolated task benchmark only: task_id carries one certified column.
    for(pb_hls_u32 col=c.task_id;col==c.task_id && col<c.a_cols;++col){
#else
    for(pb_hls_u32 col=0U;col<c.a_cols;++col){
#endif
#ifdef PB_TSTRF_EMPTY_COL
        if(c.kind==PB_LU_SHARED_TSTRF && ap[col]==ap[col+1] && app[col]==app[col+1]){
            // No target words, no scatter or writeback. Keep the baseline
            // U pattern checks; ptr/pack and row bounds passed PS preflight.
            pb_hls_u32 nn=0,words=0;
            const pb_hls_u32 s=pb_roll_fetch_column(PE,c.u_matrix,up,upp,col,
                u0,u1,u2,u3,req,rsp,read_bytes,nn,words);
            if(s!=PB_HLS_OK)return s;
            if(!nn)return PB_HLS_BAD_PATTERN;
            for(pb_hls_u32 q=0;q+1<nn;++q)
                if(pb_roll_lword_row(pb_roll_column_get(u0,u1,u2,u3,q))>=c.a_cols)
                    return PB_HLS_BAD_PATTERN;
            continue;
        }
#endif
        for(pb_hls_u32 r=0U;r<c.a_rows;++r){
#pragma HLS PIPELINE II=1
            base[r]=0.0f;d0[r]=0.0f;d1[r]=0.0f;d2[r]=0.0f;d3[r]=0.0f;
        }
        pb_hls_u32 annz=0U,awords=0U;
        PB_ROLL_BUSY_MARK(PB_ROLL_BUSY_POOL);
        pb_hls_u32 st=pb_roll_fetch_column(PE,c.a_matrix,ap,app,col,
            a0,a1,a2,a3,req,rsp,read_bytes,annz,awords);
        if(st!=PB_HLS_OK)return st;
        PB_ROLL_BUSY_MARK(PB_ROLL_BUSY_COMPUTE);
        for(pb_hls_u32 q=0U;q<annz;++q){
#pragma HLS PIPELINE II=1
            const pb_hls_lword z=pb_roll_column_get(a0,a1,a2,a3,q);
            const pb_hls_u32 row=pb_roll_lword_row(z);
            if(row>=c.a_rows)return PB_HLS_BAD_PATTERN;
            base[row]=pb_roll_lword_value(z);
            if(c.kind==PB_LU_SHARED_TSTRF)mark[row]=col+1U;
        }

        if(c.kind==PB_LU_SHARED_GETRF){
#if defined(PB_GETRF_PAIR_PROBE) || defined(PB_GETRF_CERTIFIED_U_ORDER)
#ifdef PB_GETRF_CERTIFIED_U_ORDER
            // Only for inputs certified for strict ordering and symbolic closure.
            const bool sparse=true;
#endif
            pb_hls_u32 unnz=0U,uwords=0U;
            if(sparse){
                st=pb_roll_fetch_column(PE,c.u_matrix,up,upp,col,u0,u1,u2,u3,
                    req,rsp,read_bytes,unnz,uwords);
                if(st!=PB_HLS_OK)return st;
                if(!unnz || pb_roll_lword_row(pb_roll_column_get(u0,u1,u2,u3,unnz-1))!=col)
                    return PB_HLS_BAD_PATTERN;
            }
            for(pb_hls_u32 entry=0;entry<(sparse?unnz-1:col);++entry){
                const unsigned k=sparse?pb_roll_lword_row(pb_roll_column_get(u0,u1,u2,u3,entry)):entry;
                if(k>=col)return PB_HLS_BAD_PATTERN;
#else
            for(pb_hls_u32 k=0U;k<col;++k){
#endif
                const pb_hls_f32 ukj=pb_roll_acc_get(base,d0,d1,d2,d3,k);
                if(ukj<1.0e-30f&&ukj>-1.0e-30f)continue;
                pb_hls_u32 lnnz=0U,lwords=0U;
                PB_ROLL_BUSY_MARK(PB_ROLL_BUSY_POOL);
                st=pb_roll_fetch_column(PE,c.l_matrix,lp,lpp,k,
                    src0,src1,src2,src3,req,rsp,read_bytes,lnnz,lwords);
                if(st!=PB_HLS_OK)return st;
                PB_ROLL_BUSY_MARK(PB_ROLL_BUSY_COMPUTE);
                for(pb_hls_u32 q=0U;q<lnnz;q+=4U){
#pragma HLS PIPELINE II=1
                    const pb_hls_u32 active=lnnz-q<4U?lnnz-q:4U;
                    if(active>0U){const pb_hls_lword z=src0[q>>2U];const pb_hls_u32 r=pb_roll_lword_row(z);if(r>=c.a_rows)return PB_HLS_BAD_PATTERN;if(r>k)d0[r]-=pb_roll_lword_value(z)*ukj;}
                    if(active>1U){const pb_hls_lword z=src1[q>>2U];const pb_hls_u32 r=pb_roll_lword_row(z);if(r>=c.a_rows)return PB_HLS_BAD_PATTERN;if(r>k)d1[r]-=pb_roll_lword_value(z)*ukj;}
                    if(active>2U){const pb_hls_lword z=src2[q>>2U];const pb_hls_u32 r=pb_roll_lword_row(z);if(r>=c.a_rows)return PB_HLS_BAD_PATTERN;if(r>k)d2[r]-=pb_roll_lword_value(z)*ukj;}
                    if(active>3U){const pb_hls_lword z=src3[q>>2U];const pb_hls_u32 r=pb_roll_lword_row(z);if(r>=c.a_rows)return PB_HLS_BAD_PATTERN;if(r>k)d3[r]-=pb_roll_lword_value(z)*ukj;}
                }
            }
            /* Close the cross-tile accumulator before output formatting.
             * This is an architectural register boundary between the four
             * add tree and the reciprocal/multiply writeback.  Reusing base
             * avoids a second result array and removes the fadd->fmul path
             * that dominated the first streamed implementation. */
            // Offline-certified: row tags in A(:,col) equal the union of
            // the L and U output row tags, without duplicates. Keep the
            // register boundary before pivot inversion and value formatting.
            for(pb_hls_u32 q=0U;q<annz;++q){
#pragma HLS PIPELINE II=1
                const unsigned r=pb_roll_lword_row(pb_roll_column_get(a0,a1,a2,a3,q));
                base[r]=pb_roll_acc_get(base,d0,d1,d2,d3,r);
            }
            pb_hls_f32 pivot=base[col];
            if(pivot<=c.pivot_eps&&pivot>=-c.pivot_eps)pivot=c.pivot_eps;
            const pb_hls_f32 inv=1.0f/pivot;
#if defined(PB_GETRF_PAIR_PROBE) || defined(PB_GETRF_CERTIFIED_U_ORDER)
            if(!sparse){
#else
            pb_hls_u32 unnz=0U,uwords=0U;
#endif
            PB_ROLL_BUSY_MARK(PB_ROLL_BUSY_POOL);
            st=pb_roll_fetch_column(PE,c.u_matrix,up,upp,col,u0,u1,u2,u3,
                req,rsp,read_bytes,unnz,uwords);if(st!=PB_HLS_OK)return st;
#if defined(PB_GETRF_PAIR_PROBE) || defined(PB_GETRF_CERTIFIED_U_ORDER)
            }
#endif
            PB_ROLL_BUSY_MARK(PB_ROLL_BUSY_COMPUTE);
            if(unnz==0U)return PB_HLS_BAD_PATTERN;
            for(pb_hls_u32 q=0U;q<unnz;++q){
#pragma HLS PIPELINE II=1
                const pb_hls_u32 r=pb_roll_lword_row(pb_roll_column_get(u0,u1,u2,u3,q));
                if(r>col)return PB_HLS_BAD_PATTERN;
                pb_roll_column_put(u0,u1,u2,u3,q,base[r]);
            }
            PB_ROLL_BUSY_MARK(PB_ROLL_BUSY_COMMIT);
            st=pb_roll_commit_column(PE,c.u_matrix,upp,col,uwords,u0,u1,u2,u3,
                req,rsp,write_bytes);if(st!=PB_HLS_OK)return st;
            PB_ROLL_BUSY_MARK(PB_ROLL_BUSY_POOL);
            pb_hls_u32 lnnz=0U,lwords=0U;
            st=pb_roll_fetch_column(PE,c.l_matrix,lp,lpp,col,src0,src1,src2,src3,
                req,rsp,read_bytes,lnnz,lwords);if(st!=PB_HLS_OK)return st;
            PB_ROLL_BUSY_MARK(PB_ROLL_BUSY_COMPUTE);
            if(lnnz==0U)return PB_HLS_BAD_PATTERN;
            for(pb_hls_u32 q=0U;q<lnnz;++q){
#pragma HLS PIPELINE II=1
                const pb_hls_u32 r=pb_roll_lword_row(pb_roll_column_get(src0,src1,src2,src3,q));
                if(r<col)return PB_HLS_BAD_PATTERN;
                const pb_hls_f32 v=r==col?1.0f:base[r]*inv;
                pb_roll_column_put(src0,src1,src2,src3,q,v);
            }
            PB_ROLL_BUSY_MARK(PB_ROLL_BUSY_COMMIT);
            st=pb_roll_commit_column(PE,c.l_matrix,lpp,col,lwords,src0,src1,src2,src3,
                req,rsp,write_bytes);if(st!=PB_HLS_OK)return st;
            PB_ROLL_BUSY_MARK(PB_ROLL_BUSY_COMPUTE);
        }else{
            pb_hls_u32 unnz=0U,uwords=0U;
            PB_ROLL_BUSY_MARK(PB_ROLL_BUSY_POOL);
            st=pb_roll_fetch_column(PE,c.u_matrix,up,upp,col,u0,u1,u2,u3,
                req,rsp,read_bytes,unnz,uwords);if(st!=PB_HLS_OK)return st;
            PB_ROLL_BUSY_MARK(PB_ROLL_BUSY_COMPUTE);
            if(unnz==0U)return PB_HLS_BAD_PATTERN;
            for(pb_hls_u32 uq=0U;uq+1U<unnz;++uq){
                const pb_hls_lword uz=pb_roll_column_get(u0,u1,u2,u3,uq);
                const pb_hls_u32 prev=pb_roll_lword_row(uz);
                if(prev>=c.a_cols)return PB_HLS_BAD_PATTERN;
#ifdef PB_TSTRF_EMPTY_COL
                if(ap[prev]==ap[prev+1] && app[prev]==app[prev+1])continue;
#endif
                const pb_hls_f32 factor=pb_roll_lword_value(uz);
                pb_hls_u32 pnnz=0U,pwords=0U;
                PB_ROLL_BUSY_MARK(PB_ROLL_BUSY_POOL);
                st=pb_roll_fetch_column(PE,c.a_matrix,ap,app,prev,
                    src0,src1,src2,src3,req,rsp,read_bytes,pnnz,pwords);
                if(st!=PB_HLS_OK)return st;
                PB_ROLL_BUSY_MARK(PB_ROLL_BUSY_COMPUTE);
                for(pb_hls_u32 q=0U;q<pnnz;q+=4U){
#pragma HLS PIPELINE II=1
                    const pb_hls_u32 active=pnnz-q<4U?pnnz-q:4U;
                    if(active>0U){const pb_hls_lword z=src0[q>>2U];const pb_hls_u32 r=pb_roll_lword_row(z);if(r>=c.a_rows)return PB_HLS_BAD_PATTERN;if(mark[r]==col+1U)d0[r]-=pb_roll_lword_value(z)*factor;}
                    if(active>1U){const pb_hls_lword z=src1[q>>2U];const pb_hls_u32 r=pb_roll_lword_row(z);if(r>=c.a_rows)return PB_HLS_BAD_PATTERN;if(mark[r]==col+1U)d1[r]-=pb_roll_lword_value(z)*factor;}
                    if(active>2U){const pb_hls_lword z=src2[q>>2U];const pb_hls_u32 r=pb_roll_lword_row(z);if(r>=c.a_rows)return PB_HLS_BAD_PATTERN;if(mark[r]==col+1U)d2[r]-=pb_roll_lword_value(z)*factor;}
                    if(active>3U){const pb_hls_lword z=src3[q>>2U];const pb_hls_u32 r=pb_roll_lword_row(z);if(r>=c.a_rows)return PB_HLS_BAD_PATTERN;if(mark[r]==col+1U)d3[r]-=pb_roll_lword_value(z)*factor;}
                }
            }
            for(pb_hls_u32 r=0U;r<c.a_rows;++r){
#pragma HLS PIPELINE II=1
                base[r]=pb_roll_acc_get(base,d0,d1,d2,d3,r);
            }
            pb_hls_f32 diag=pb_roll_lword_value(pb_roll_column_get(u0,u1,u2,u3,unnz-1U));
            if(diag<=c.pivot_eps&&diag>=-c.pivot_eps)diag=c.pivot_eps;
            const pb_hls_f32 inv=1.0f/diag;
            for(pb_hls_u32 q=0U;q<annz;++q){
#pragma HLS PIPELINE II=1
                const pb_hls_u32 r=pb_roll_lword_row(pb_roll_column_get(a0,a1,a2,a3,q));
                pb_roll_column_put(a0,a1,a2,a3,q,base[r]*inv);
            }
            PB_ROLL_BUSY_MARK(PB_ROLL_BUSY_COMMIT);
            st=pb_roll_commit_column(PE,c.a_matrix,app,col,awords,a0,a1,a2,a3,
                req,rsp,write_bytes);if(st!=PB_HLS_OK)return st;
            PB_ROLL_BUSY_MARK(PB_ROLL_BUSY_COMPUTE);
        }
    }
    return PB_HLS_OK;
}

/* pb_roll_worker<> is instantiated eight times.  Its runtime kind check is
 * not strong enough for Vitis HLS to prove that PE4..PE7 can never receive a
 * LU command, so without explicit specializations HLS also materializes four
 * unreachable copies of the accumulator datapath in the SSSSM workers. */
#define PB_ROLL_STREAMED_LU_DISABLED(PEID)                                      \
template<> pb_hls_u32 pb_roll_streamed_getrf_tstrf<PEID>(                       \
    const pb_global_worker_cmd &,                                                \
    const pb_hls_u32 *,const pb_hls_u32 *,const pb_hls_u32 *,const pb_hls_u32 *, \
    const pb_hls_u32 *,const pb_hls_u32 *,                                       \
    pb_hls_lword *,pb_hls_lword *,pb_hls_lword *,pb_hls_lword *,                \
    pb_hls_lword *,pb_hls_lword *,pb_hls_lword *,pb_hls_lword *,                \
    pb_hls_lword *,pb_hls_lword *,pb_hls_lword *,pb_hls_lword *,                \
    hls::stream<pb_pool_pkt> &,hls::stream<pb_pool_pkt> &,                       \
    pb_hls_u64 &,pb_hls_u64 & PB_ROLL_BUSY_PARAM)                                \
{ return PB_HLS_BAD_SIZE; }
PB_ROLL_STREAMED_LU_DISABLED(4)
PB_ROLL_STREAMED_LU_DISABLED(5)
PB_ROLL_STREAMED_LU_DISABLED(6)
PB_ROLL_STREAMED_LU_DISABLED(7)
#undef PB_ROLL_STREAMED_LU_DISABLED
#ifdef PB_ROLL_PAGED_PANELS
#include "pb_roll_paged_panels.inc"
static_assert(PB_ROLL_TILE_LANE_CAP<=PB_ROLL_WORKER_STAGE_CAP,"tile exceeds worker buffer");
#endif
#endif

/* Fast-protocol pool validation still has to exercise the real pool-server
 * stage/commit/ack path, but a full STAGE_REQ response can contain hundreds
 * of packets and makes the shared response FIFO the critical dependency.  In
 * this mode metadata is fetched once and the lane payload is transferred as
 * bounded column tiles (at most PB_ROLL_TILE_COLS columns).  The arithmetic
 * worker remains the latency stub; only the transport is real. */
#if defined(PB_ROLL_REAL_TILE_ADAPTER) && defined(PB_FAST_RTL_POOL_TILES)
/* Read one operand using its actual pointer-vector length.  Keeping this
 * helper separate from the worker FSM avoids a runtime-selected stream mux in
 * the DATAFLOW process. */
static pb_hls_u32 pb_fast_pool_tile_read_operand_n(
    pb_hls_u32 worker,pb_hls_u32 matrix,const pb_hls_u32 *ptr,
    const pb_hls_u32 *pack,pb_hls_u32 ptr_len,pb_hls_u32 lane_len,
    pb_hls_lword *v0,pb_hls_lword *v1,pb_hls_lword *v2,pb_hls_lword *v3,
    hls::stream<pb_pool_pkt> &req,hls::stream<pb_pool_pkt> &rsp,
    pb_hls_u64 &read_bytes)
{
#pragma HLS INLINE off
    if(ptr_len==0U||ptr_len>PB_STAGED_PTR_CAP||lane_len>PB_ROLL_WORKER_STAGE_CAP)
        return PB_HLS_BAD_SIZE;
    const pb_hls_u32 cols=ptr_len-1U;
    for(pb_hls_u32 cb=0U;cb<cols;cb+=PB_ROLL_TILE_COLS){
        const pb_hls_u32 ce=(cb+PB_ROLL_TILE_COLS<cols)?cb+PB_ROLL_TILE_COLS:cols;
        pb_hls_u32 wb=0U,words=0U;
        pb_hls_u32 tp[PB_ROLL_TILE_COLS+1U],tk[PB_ROLL_TILE_COLS+1U];
        const pb_hls_u32 st=pb_roll_tile_meta(ptr,pack,cb,ce,tp,tk,wb,words);
        if(st!=PB_HLS_OK||wb+words>lane_len||words>PB_ROLL_TILE_LANE_CAP)
            return PB_HLS_BAD_SIZE;
        pb_pool_worker_tile_send(worker,matrix,wb,words,req);
        const pb_hls_u32 rs=pb_pool_worker_tile_recv(rsp,wb,words,
            &v0[wb],&v1[wb],&v2[wb],&v3[wb]);
        if(rs!=PB_HLS_OK)return rs;
        read_bytes+=(pb_hls_u64)words*4U*sizeof(pb_hls_lword);
    }
    return PB_HLS_OK;
}

static pb_hls_u32 pb_fast_pool_tile_commit_operand(
    pb_hls_u32 worker,pb_hls_u32 matrix,const pb_hls_u32 *ptr,
    const pb_hls_u32 *pack,pb_hls_u32 ptr_len,pb_hls_u32 lane_len,
    const pb_hls_lword *v0,const pb_hls_lword *v1,
    const pb_hls_lword *v2,const pb_hls_lword *v3,
    hls::stream<pb_pool_pkt> &req,hls::stream<pb_pool_pkt> &rsp,
    pb_hls_u64 &write_bytes)
{
#pragma HLS INLINE off
    if(ptr_len==0U||ptr_len>PB_STAGED_PTR_CAP||lane_len>PB_ROLL_WORKER_STAGE_CAP)
        return PB_HLS_BAD_SIZE;
    const pb_hls_u32 cols=ptr_len-1U;
    for(pb_hls_u32 cb=0U;cb<cols;cb+=PB_ROLL_TILE_COLS){
        const pb_hls_u32 ce=(cb+PB_ROLL_TILE_COLS<cols)?cb+PB_ROLL_TILE_COLS:cols;
        pb_hls_u32 wb=0U,words=0U;
        pb_hls_u32 tp[PB_ROLL_TILE_COLS+1U],tk[PB_ROLL_TILE_COLS+1U];
        const pb_hls_u32 st=pb_roll_tile_meta(ptr,pack,cb,ce,tp,tk,wb,words);
        if(st!=PB_HLS_OK||wb+words>lane_len||words>PB_ROLL_TILE_LANE_CAP)
            return PB_HLS_BAD_SIZE;
        const pb_hls_u32 rs=pb_pool_worker_tile_commit(worker,matrix,wb,words,
            req,rsp,&v0[wb],&v1[wb],&v2[wb],&v3[wb]);
        if(rs!=PB_HLS_OK)return rs;
        write_bytes+=(pb_hls_u64)words*4U*sizeof(pb_hls_lword);
    }
    return PB_HLS_OK;
}

static pb_hls_u32 pb_fast_pool_tile_transport(
    const pb_global_worker_cmd &c,pb_hls_u32 worker,
    const pb_hls_u32 *ap,const pb_hls_u32 *app,pb_hls_u32 ap_len,pb_hls_u32 al,
    const pb_hls_u32 *lp,const pb_hls_u32 *lpp,pb_hls_u32 lp_len,pb_hls_u32 ll,
    const pb_hls_u32 *up,const pb_hls_u32 *upp,pb_hls_u32 up_len,pb_hls_u32 ul,
    pb_hls_lword *a0,pb_hls_lword *a1,pb_hls_lword *a2,pb_hls_lword *a3,
    pb_hls_lword *l0,pb_hls_lword *l1,pb_hls_lword *l2,pb_hls_lword *l3,
    pb_hls_lword *u0,pb_hls_lword *u1,pb_hls_lword *u2,pb_hls_lword *u3,
    hls::stream<pb_pool_pkt> &req,hls::stream<pb_pool_pkt> &rsp,
    pb_hls_u64 &read_bytes,pb_hls_u64 &write_bytes)
{
#pragma HLS INLINE off
    pb_hls_u32 st=pb_fast_pool_tile_read_operand_n(worker,c.a_matrix,ap,app,ap_len,al,
        a0,a1,a2,a3,req,rsp,read_bytes);
    if(st!=PB_HLS_OK)return st;
    st=pb_fast_pool_tile_read_operand_n(worker,c.l_matrix,lp,lpp,lp_len,ll,
        l0,l1,l2,l3,req,rsp,read_bytes);
    if(st!=PB_HLS_OK)return st;
    if(c.kind!=PB_LU_SHARED_GESSM){
        st=pb_fast_pool_tile_read_operand_n(worker,c.u_matrix,up,upp,up_len,ul,
            u0,u1,u2,u3,req,rsp,read_bytes);
        if(st!=PB_HLS_OK)return st;
    }
    if(c.kind==PB_LU_SHARED_GETRF){
        st=pb_fast_pool_tile_commit_operand(worker,c.l_matrix,lp,lpp,lp_len,ll,l0,l1,l2,l3,req,rsp,write_bytes);
        if(st!=PB_HLS_OK)return st;
        st=pb_fast_pool_tile_commit_operand(worker,c.u_matrix,up,upp,up_len,ul,u0,u1,u2,u3,req,rsp,write_bytes);
    }else{
        st=pb_fast_pool_tile_commit_operand(worker,c.a_matrix,ap,app,ap_len,al,a0,a1,a2,a3,req,rsp,write_bytes);
    }
    return st;
}
#endif

/* Exact column-tile adapter.  GESSM and SSSSM have independent target
 * columns, so translating a column range to a zero-based local CSC4 view
 * preserves both operation order and bit-level results.  The next A (and U
 * for SSSM) tile request is issued before arithmetic on the current tile;
 * pool_server fills the worker response FIFO during that arithmetic.  The
 * prefetched response is consumed before current writeback, avoiding an ACK
 * ordering hazard on the shared response channel. */
template<int PE>
static pb_hls_u32 pb_roll_exact_column_tiles(
    const pb_global_worker_cmd &c,
    const pb_hls_u32 *ap,const pb_hls_u32 *app,
    const pb_hls_u32 *lp,const pb_hls_u32 *lpp,
    pb_hls_lword *l0,pb_hls_lword *l1,pb_hls_lword *l2,pb_hls_lword *l3,
    const pb_hls_u32 *up,const pb_hls_u32 *upp,
    pb_hls_lword *a0_ping,pb_hls_lword *a1_ping,pb_hls_lword *a2_ping,pb_hls_lword *a3_ping,
    pb_hls_lword *a0_pong,pb_hls_lword *a1_pong,pb_hls_lword *a2_pong,pb_hls_lword *a3_pong,
    pb_hls_lword *u0_ping,pb_hls_lword *u1_ping,pb_hls_lword *u2_ping,pb_hls_lword *u3_ping,
    pb_hls_lword *u0_pong,pb_hls_lword *u1_pong,pb_hls_lword *u2_pong,pb_hls_lword *u3_pong,
    hls::stream<pb_pool_pkt> &req,hls::stream<pb_pool_pkt> &rsp,
    pb_hls_u64 &read_bytes,pb_hls_u64 &write_bytes PB_ROLL_BUSY_PARAM)
{
#pragma HLS INLINE off
    PB_ROLL_BUSY_MARK(PB_ROLL_BUSY_POOL);
    pb_hls_u32 atp[2][PB_ROLL_TILE_COLS+1U],atpack[2][PB_ROLL_TILE_COLS+1U];
    pb_hls_u32 utp[2][PB_ROLL_TILE_COLS+1U],utpack[2][PB_ROLL_TILE_COLS+1U];
#pragma HLS ARRAY_PARTITION variable=atp complete dim=1
#pragma HLS ARRAY_PARTITION variable=atpack complete dim=1
#pragma HLS ARRAY_PARTITION variable=utp complete dim=1
#pragma HLS ARRAY_PARTITION variable=utpack complete dim=1
    pb_hls_u32 awb[2]={0U,0U},awc[2]={0U,0U},uwb[2]={0U,0U},uwc[2]={0U,0U};
    const pb_hls_u32 tiles=(c.a_cols+PB_ROLL_TILE_COLS-1U)/PB_ROLL_TILE_COLS;
    if(tiles==0U)return PB_HLS_BAD_SIZE;
    pb_hls_u32 cb=0U,ce=c.a_cols<PB_ROLL_TILE_COLS?c.a_cols:PB_ROLL_TILE_COLS;
    pb_hls_u32 st=pb_roll_tile_meta(ap,app,cb,ce,atp[0],atpack[0],awb[0],awc[0]);
    if(st!=PB_HLS_OK)return st;
    /* PE is a compile-time constant: PE0..3 are LU/GESSM workers and
     * PE4..7 are SSSSM workers.  Use it instead of the runtime kind here so
     * HLS can remove the opposite arithmetic core and its private memories
     * from every exact-tile adapter instance. */
    if(PE>=4){st=pb_roll_tile_meta(up,upp,cb,ce,utp[0],utpack[0],uwb[0],uwc[0]);if(st!=PB_HLS_OK)return st;}
    pb_pool_worker_tile_send(PE,c.a_matrix,awb[0],awc[0],req);
    if(PE>=4)pb_pool_worker_tile_send(PE,c.u_matrix,uwb[0],uwc[0],req);
    st=pb_pool_worker_tile_recv(rsp,awb[0],awc[0],a0_ping,a1_ping,a2_ping,a3_ping);
    if(st!=PB_HLS_OK)return st;read_bytes+=(pb_hls_u64)awc[0]*4U*sizeof(pb_hls_lword);
    if(PE>=4){st=pb_pool_worker_tile_recv(rsp,uwb[0],uwc[0],u0_ping,u1_ping,u2_ping,u3_ping);if(st!=PB_HLS_OK)return st;read_bytes+=(pb_hls_u64)uwc[0]*4U*sizeof(pb_hls_lword);}
    for(pb_hls_u32 t=0U;t<tiles;++t){
        const pb_hls_u32 cur=t&1U,next=cur^1U;
        const pb_hls_u32 col0=t*PB_ROLL_TILE_COLS;
        const pb_hls_u32 col1=(col0+PB_ROLL_TILE_COLS<c.a_cols)?col0+PB_ROLL_TILE_COLS:c.a_cols;
        const pb_hls_u32 tile_cols=col1-col0;
        if(t+1U<tiles){
            const pb_hls_u32 nb=(t+1U)*PB_ROLL_TILE_COLS;
            const pb_hls_u32 ne=(nb+PB_ROLL_TILE_COLS<c.a_cols)?nb+PB_ROLL_TILE_COLS:c.a_cols;
            if(next==0U)st=pb_roll_tile_meta(ap,app,nb,ne,atp[0],atpack[0],awb[0],awc[0]);
            else st=pb_roll_tile_meta(ap,app,nb,ne,atp[1],atpack[1],awb[1],awc[1]);
            if(st!=PB_HLS_OK)return st;
            if(PE>=4){
                if(next==0U)st=pb_roll_tile_meta(up,upp,nb,ne,utp[0],utpack[0],uwb[0],uwc[0]);
                else st=pb_roll_tile_meta(up,upp,nb,ne,utp[1],utpack[1],uwb[1],uwc[1]);
                if(st!=PB_HLS_OK)return st;
            }
            pb_pool_worker_tile_send(PE,c.a_matrix,awb[next],awc[next],req);
            if(PE>=4)pb_pool_worker_tile_send(PE,c.u_matrix,uwb[next],uwc[next],req);
        }
        /* Keep ping and pong as statically resolved memories.  Assigning a
         * runtime-selected array to a pointer makes Vitis HLS infer an
         * unknown-size memory and is not synthesizable. */
        PB_ROLL_BUSY_MARK(PB_ROLL_BUSY_COMPUTE);
        if(cur==0U){
#if defined(PB_ROLL_DIAG_POOL_PROTOCOL) && defined(__SYNTHESIS__)
            /* Protocol-only RTL diagnostic: retain the exact META/TILE
             * request, prefetch, response and COMMIT/ACK sequence while
             * removing floating-point simulation cost.  Production builds
             * never define this macro. */
            st=PB_HLS_OK;
#else
            if(PE<4)
                pb_hybrid_gessm_dispatch(atp[0],atpack[0],a0_ping,a1_ping,a2_ping,a3_ping,
                    lp,lpp,l0,l1,l2,l3,c.a_rows,tile_cols,st);
            else
                pb_hybrid_ssssm_dispatch(atp[0],atpack[0],a0_ping,a1_ping,a2_ping,a3_ping,
                    lp,lpp,l0,l1,l2,l3,utp[0],utpack[0],u0_ping,u1_ping,u2_ping,u3_ping,
                    c.a_rows,tile_cols,c.shared_dim,st);
#endif
        }else{
#if defined(PB_ROLL_DIAG_POOL_PROTOCOL) && defined(__SYNTHESIS__)
            st=PB_HLS_OK;
#else
            if(PE<4)
                pb_hybrid_gessm_dispatch(atp[1],atpack[1],a0_pong,a1_pong,a2_pong,a3_pong,
                    lp,lpp,l0,l1,l2,l3,c.a_rows,tile_cols,st);
            else
                pb_hybrid_ssssm_dispatch(atp[1],atpack[1],a0_pong,a1_pong,a2_pong,a3_pong,
                    lp,lpp,l0,l1,l2,l3,utp[1],utpack[1],u0_pong,u1_pong,u2_pong,u3_pong,
                    c.a_rows,tile_cols,c.shared_dim,st);
#endif
        }
        if(st!=PB_HLS_OK)return st;
        if(t+1U<tiles){
            PB_ROLL_BUSY_MARK(PB_ROLL_BUSY_POOL);
            if(next==0U)st=pb_pool_worker_tile_recv(rsp,awb[0],awc[0],a0_ping,a1_ping,a2_ping,a3_ping);
            else st=pb_pool_worker_tile_recv(rsp,awb[1],awc[1],a0_pong,a1_pong,a2_pong,a3_pong);
            if(st!=PB_HLS_OK)return st;read_bytes+=(pb_hls_u64)awc[next]*4U*sizeof(pb_hls_lword);
            if(PE>=4){
                if(next==0U)st=pb_pool_worker_tile_recv(rsp,uwb[0],uwc[0],u0_ping,u1_ping,u2_ping,u3_ping);
                else st=pb_pool_worker_tile_recv(rsp,uwb[1],uwc[1],u0_pong,u1_pong,u2_pong,u3_pong);
                if(st!=PB_HLS_OK)return st;read_bytes+=(pb_hls_u64)uwc[next]*4U*sizeof(pb_hls_lword);
            }
        }
        PB_ROLL_BUSY_MARK(PB_ROLL_BUSY_COMMIT);
        if(cur==0U)st=pb_pool_worker_tile_commit(PE,c.a_matrix,awb[0],awc[0],req,rsp,a0_ping,a1_ping,a2_ping,a3_ping);
        else st=pb_pool_worker_tile_commit(PE,c.a_matrix,awb[1],awc[1],req,rsp,a0_pong,a1_pong,a2_pong,a3_pong);
        if(st!=PB_HLS_OK)return st;write_bytes+=(pb_hls_u64)awc[cur]*4U*sizeof(pb_hls_lword);
    }
    return PB_HLS_OK;
}
#endif

static void pb_roll_scheduler(
    const pb_hls_u32 kind[PB_ROLL_MAX_TASKS],
    const pb_hls_u32 aid[PB_ROLL_MAX_TASKS],
    const pb_hls_u32 lid[PB_ROLL_MAX_TASKS],
    const pb_hls_u32 uid[PB_ROLL_MAX_TASKS],
    const pb_hls_u32 rows[PB_ROLL_MAX_TASKS],
    const pb_hls_u32 cols[PB_ROLL_MAX_TASKS],
    const pb_hls_u32 shared[PB_ROLL_MAX_TASKS],
    const pb_hls_f32 eps[PB_ROLL_MAX_TASKS],
    const pb_hls_u32 dep[PB_ROLL_MAX_TASKS],
    const pb_hls_u32 succ_ptr[PB_ROLL_MAX_TASKS+1U],
    const pb_hls_u32 succ_idx[PB_ROLL_MAX_EDGES],
    pb_hls_u32 tasks,pb_hls_u32 edges,
    const pb_global_matrix_desc desc[PB_ROLL_MAX_MATRICES],pb_hls_u32 matrices,
    hls::stream<pb_global_worker_cmd> &q0,
    hls::stream<pb_global_worker_cmd> &q1,
    hls::stream<pb_global_worker_cmd> &q2,
    hls::stream<pb_global_worker_cmd> &q3,
    hls::stream<pb_global_worker_cmd> &q4,
    hls::stream<pb_global_worker_cmd> &q5,
    hls::stream<pb_global_worker_cmd> &q6,
    hls::stream<pb_global_worker_cmd> &q7,
#if defined(PB_ROLL_DONE_ARBITER)
    hls::stream<pb_roll_done> &e0,hls::stream<pb_roll_done> &e1,
    hls::stream<pb_roll_done> &e2,hls::stream<pb_roll_done> &e3,
    hls::stream<pb_roll_done> &e4,hls::stream<pb_roll_done> &e5,
    hls::stream<pb_roll_done> &e6,hls::stream<pb_roll_done> &e7,
    hls::stream<bool> &a0,hls::stream<bool> &a1,
    hls::stream<bool> &a2,hls::stream<bool> &a3,
    hls::stream<bool> &a4,hls::stream<bool> &a5,
    hls::stream<bool> &a6,hls::stream<bool> &a7,
#else
    hls::stream<pb_roll_done> &d0,hls::stream<pb_roll_done> &d1,
    hls::stream<pb_roll_done> &d2,hls::stream<pb_roll_done> &d3,
    hls::stream<pb_roll_done> &d4,hls::stream<pb_roll_done> &d5,
    hls::stream<pb_roll_done> &d6,hls::stream<pb_roll_done> &d7,
#endif
    hls::stream<pb_roll_summary> &summary_out,
    hls::stream<pb_roll_makespan_control> &makespan_control,
    pb_hls_u64 &scheduler_cycles)
{
#pragma HLS INLINE off
    pb_hls_u32 state[PB_ROLL_MAX_TASKS],remaining[PB_ROLL_MAX_TASKS];
    pb_hls_u32 ready_lu[PB_ROLL_READY_CAP],ready_ss[PB_ROLL_READY_CAP];
    pb_hls_u32 pe_task[PB_ROLL_PES];
    pb_global_worker_cmd pe_cmd[PB_ROLL_PES];
#if defined(PB_ROLL_PRIORITY_CRITICAL) || defined(PB_ROLL_PRIORITY_GUARDED_LOCALITY)
    pb_hls_u64 priority[PB_ROLL_MAX_TASKS];
    pb_hls_u32 ready_order[PB_ROLL_MAX_TASKS];
#pragma HLS BIND_STORAGE variable=priority type=ram_2p impl=bram
#pragma HLS BIND_STORAGE variable=ready_order type=ram_2p impl=lutram
#endif
#if defined(PB_ROLL_PRIORITY_GUARDED_LOCALITY)
    pb_hls_u32 cache_tag[PB_ROLL_SCHED_CACHE_LINES];
    pb_hls_u32 cache_words[PB_ROLL_SCHED_CACHE_LINES];
    pb_hls_u32 cache_age[PB_ROLL_SCHED_CACHE_LINES];
    bool cache_valid[PB_ROLL_SCHED_CACHE_LINES];
#pragma HLS ARRAY_PARTITION variable=cache_tag complete
#pragma HLS ARRAY_PARTITION variable=cache_words complete
#pragma HLS ARRAY_PARTITION variable=cache_age complete
#pragma HLS ARRAY_PARTITION variable=cache_valid complete
    pb_hls_u32 cache_used=0U,cache_tick=0U;
#endif
#if defined(PB_ROLL_COST_BALANCE)
    pb_hls_u64 predicted_load[PB_ROLL_PES],inflight_cost[PB_ROLL_PES];
#endif
    /* Keep accounting state private to the scheduler process.  Passing this
     * array as a second dataflow output creates an HLS channel with no
     * consumer, which can deadlock RTL at transaction 0.  The consumed
     * summary FIFO below is the sole inter-process path for the counters. */
    pb_roll_worker_stats worker_stats[PB_ROLL_PES];
#if defined(PB_ROLL_PARTITION_SCHED_STATE)
#pragma HLS ARRAY_PARTITION variable=state complete
#pragma HLS ARRAY_PARTITION variable=remaining complete
#else
#pragma HLS BIND_STORAGE variable=state type=ram_2p impl=lutram
#pragma HLS BIND_STORAGE variable=remaining type=ram_2p impl=lutram
#endif
#pragma HLS BIND_STORAGE variable=ready_lu type=ram_2p impl=lutram
#pragma HLS BIND_STORAGE variable=ready_ss type=ram_2p impl=lutram
#pragma HLS ARRAY_PARTITION variable=pe_task complete
#pragma HLS ARRAY_PARTITION variable=pe_cmd complete
    pb_hls_u32 issued=0U,completed=0U,max_inflight=0U,max_lu=0U;
    pb_hls_u32 max_ss=0U,reissued=0U,errors=0U,status=PB_HLS_OK;
    pb_hls_u64 read_bytes=0U,write_bytes=0U;
    scheduler_cycles=0U;
    pb_roll_makespan_mark(makespan_control,false);
    for(pb_hls_u32 pe=0U;pe<PB_ROLL_PES;++pe){
#pragma HLS UNROLL
        worker_stats[pe]={};
#if defined(PB_ROLL_COST_BALANCE)
        predicted_load[pe]=0U;inflight_cost[pe]=0U;
#endif
    }
    if(tasks==0U||tasks>PB_ROLL_MAX_TASKS||edges>PB_ROLL_MAX_EDGES||
       succ_ptr[tasks]!=edges){status=PB_HLS_BAD_SIZE;++errors;
       pb_roll_stops(q0,q1,q2,q3,q4,q5,q6,q7);
       pb_roll_makespan_mark(makespan_control,true);
       pb_roll_emit_summary(summary_out,issued,completed,max_inflight,max_lu,max_ss,
           reissued,read_bytes,write_bytes,scheduler_cycles,errors,status,worker_stats);return;}
#if defined(PB_ROLL_PRIORITY_CRITICAL) || defined(PB_ROLL_PRIORITY_GUARDED_LOCALITY)
    /* Flat task IDs are topological by construction.  Validate that contract
     * while computing the weighted bottom level in reverse task order. */
    for(pb_hls_u32 reverse=tasks;reverse>0U;--reverse){
        const pb_hls_u32 t=reverse-1U;
        pb_hls_u64 tail=0U;
        const pb_hls_u32 begin=succ_ptr[t],end=succ_ptr[t+1U];
        if(end<begin||end>edges){status=PB_HLS_BAD_PATTERN;++errors;break;}
        for(pb_hls_u32 e=begin;e<end;++e){
            const pb_hls_u32 s=succ_idx[e];
            if(s<=t||s>=tasks){status=PB_HLS_BAD_PATTERN;++errors;}
            else if(priority[s]>tail)tail=priority[s];
        }
        priority[t]=pb_roll_priority_weight(kind[t],rows[t],cols[t],shared[t],
            aid[t],lid[t],uid[t],desc,matrices)+tail;
    }
#endif
#if defined(PB_ROLL_PRIORITY_GUARDED_LOCALITY)
    for(pb_hls_u32 line=0U;line<PB_ROLL_SCHED_CACHE_LINES;++line){
#pragma HLS UNROLL
        cache_tag[line]=PB_ROLL_NO_TASK;cache_words[line]=0U;
        cache_age[line]=0U;cache_valid[line]=false;
    }
#endif
    pb_hls_u32 lu_head=0U,lu_tail=0U,lu_ready=0U;
    pb_hls_u32 ss_head=0U,ss_tail=0U,ss_ready=0U;
#if defined(PB_ROLL_PRIORITY_CRITICAL) || defined(PB_ROLL_PRIORITY_GUARDED_LOCALITY)
    pb_hls_u32 ready_order_tick=0U;
#endif
    for(pb_hls_u32 t=0U;t<tasks;++t){
        remaining[t]=dep[t];state[t]=dep[t]?PB_ROLL_BLOCKED:PB_ROLL_READY;
        if(!pb_roll_kind_ok(kind[t])){status=PB_HLS_BAD_SIZE;++errors;}
        else if(dep[t]==0U){
#if defined(PB_ROLL_PRIORITY_CRITICAL) || defined(PB_ROLL_PRIORITY_GUARDED_LOCALITY)
            ready_order[t]=ready_order_tick++;
            if(pb_roll_is_ssssm(kind[t])){
                if(ss_ready>=PB_ROLL_READY_CAP){status=PB_HLS_BAD_SIZE;++errors;}
                else ready_ss[ss_ready++]=t;
            }else{
                if(lu_ready>=PB_ROLL_READY_CAP){status=PB_HLS_BAD_SIZE;++errors;}
                else ready_lu[lu_ready++]=t;
            }
#else
            if(pb_roll_is_ssssm(kind[t])){
                if(ss_ready>=PB_ROLL_READY_CAP){status=PB_HLS_BAD_SIZE;++errors;}
                else {ready_ss[ss_tail]=t;ss_tail=ss_tail+1U==PB_ROLL_READY_CAP?0U:ss_tail+1U;++ss_ready;}
            }else{
                if(lu_ready>=PB_ROLL_READY_CAP){status=PB_HLS_BAD_SIZE;++errors;}
                else {ready_lu[lu_tail]=t;lu_tail=lu_tail+1U==PB_ROLL_READY_CAP?0U:lu_tail+1U;++lu_ready;}
            }
#endif
        }
    }
    for(pb_hls_u32 pe=0U;pe<PB_ROLL_PES;++pe){
#pragma HLS UNROLL
        pe_task[pe]=PB_ROLL_NO_TASK;pe_cmd[pe]={};
    }
    if(status!=PB_HLS_OK){pb_roll_stops(q0,q1,q2,q3,q4,q5,q6,q7);
        pb_roll_makespan_mark(makespan_control,true);
        pb_roll_emit_summary(summary_out,issued,completed,max_inflight,max_lu,max_ss,
            reissued,read_bytes,write_bytes,scheduler_cycles,errors,status,worker_stats);return;}
    bool stop_sent=false,makespan_stopped=false;
    bool stop_seen[PB_ROLL_PES]={false,false,false,false,false,false,false,false};
#if defined(PB_ROLL_COST_BALANCE)
    pb_hls_u32 dispatch_rr=0U;
#endif
    pb_hls_u32 stop_count=0U;
#if defined(PB_ROLL_DONE_ARBITER)
    pb_hls_u32 completion_rr=0U;
#endif
    for(pb_hls_u64 guard=0U;guard<PB_ROLL_MAX_POLLS;++guard){
        ++scheduler_cycles;
        /* At most one command is in flight per PE.  Select an occupied PE
         * and block on that worker's done FIFO.  All other workers continue
         * executing while this event is consumed; no internal non-blocking
         * FIFO merge is required. */
        pb_hls_u32 wait_pe=PB_ROLL_NO_TASK;
        for(pb_hls_u32 pe=0U;pe<PB_ROLL_PES;++pe){
#pragma HLS UNROLL
            if(wait_pe==PB_ROLL_NO_TASK&&
               ((stop_sent&&!stop_seen[pe])||(!stop_sent&&pe_task[pe]!=PB_ROLL_NO_TASK)))
                wait_pe=pe;
        }
        pb_roll_done d={};
        bool have_done=false;
#if defined(PB_ROLL_DONE_ARBITER)
        /* Registered round-robin completion arbiter.  The worker owns a
         * stable done_payload until this process returns its matching ack;
         * keeping the read/ack in one scheduler process avoids a DATAFLOW
         * cycle while preserving explicit done_valid/done_ack semantics. */
        if(wait_pe!=PB_ROLL_NO_TASK){
            pb_hls_u32 selected=PB_ROLL_NO_TASK;
            for(pb_hls_u32 off=0U;off<PB_ROLL_PES;++off){
#pragma HLS UNROLL
                const pb_hls_u32 cand=(completion_rr+off)&(PB_ROLL_PES-1U);
                const bool occupied=stop_sent?!stop_seen[cand]:(pe_task[cand]!=PB_ROLL_NO_TASK);
                if(selected==PB_ROLL_NO_TASK&&occupied)selected=cand;
            }
            if(selected==0U)e0.read(d);else if(selected==1U)e1.read(d);
            else if(selected==2U)e2.read(d);else if(selected==3U)e3.read(d);
            else if(selected==4U)e4.read(d);else if(selected==5U)e5.read(d);
            else if(selected==6U)e6.read(d);else e7.read(d);
#if !defined(PB_ROLL_DONE_NO_ACK)
            if(selected==0U)a0.write(true);else if(selected==1U)a1.write(true);
            else if(selected==2U)a2.write(true);else if(selected==3U)a3.write(true);
            else if(selected==4U)a4.write(true);else if(selected==5U)a5.write(true);
            else if(selected==6U)a6.write(true);else a7.write(true);
#endif
            completion_rr=(selected+1U)&(PB_ROLL_PES-1U);
            have_done=true;
        }
#else
        if(wait_pe!=PB_ROLL_NO_TASK){
            if(wait_pe==0U)d0.read(d);else if(wait_pe==1U)d1.read(d);
            else if(wait_pe==2U)d2.read(d);else if(wait_pe==3U)d3.read(d);
            else if(wait_pe==4U)d4.read(d);else if(wait_pe==5U)d5.read(d);
            else if(wait_pe==6U)d6.read(d);else d7.read(d);
            have_done=true;
        }
#endif
        if(have_done){
            if(d.task_id==PB_ROLL_NO_TASK){
                if(d.pe_id<PB_ROLL_PES){
                    worker_stats[d.pe_id].task_count=d.task_count;
                    worker_stats[d.pe_id].active_cycles=d.active_cycles;
                    worker_stats[d.pe_id].compute_cycles=d.compute_cycles;
                    worker_stats[d.pe_id].pool_wait_cycles=d.pool_wait_cycles;
                    worker_stats[d.pe_id].commit_wait_cycles=d.commit_wait_cycles;
                    worker_stats[d.pe_id].backpressure_cycles=d.backpressure_cycles;
                }
                if(!stop_seen[d.pe_id]){stop_seen[d.pe_id]=true;++stop_count;}
                continue;
            }
            if(d.task_id>=tasks||d.pe_id>=PB_ROLL_PES||
               pe_task[d.pe_id]!=d.task_id||state[d.task_id]!=PB_ROLL_INFLIGHT||
               kind[d.task_id]!=d.kind||d.status!=PB_HLS_OK){
                status=d.status==PB_HLS_OK?PB_HLS_BAD_PATTERN:d.status;
                ++errors;continue;
            }
            const pb_hls_u32 t=d.task_id;
            state[t]=PB_ROLL_COMPLETE;pe_task[d.pe_id]=PB_ROLL_NO_TASK;
#if defined(PB_ROLL_COST_BALANCE)
            if(predicted_load[d.pe_id]>=inflight_cost[d.pe_id])
                predicted_load[d.pe_id]-=inflight_cost[d.pe_id];
            else predicted_load[d.pe_id]=0U;
            inflight_cost[d.pe_id]=0U;
#endif
            read_bytes+=d.read_bytes;write_bytes+=d.write_bytes;++completed;
            const pb_hls_u32 begin=succ_ptr[t],end=succ_ptr[t+1U];
            if(end<begin||end>edges){status=PB_HLS_BAD_PATTERN;++errors;continue;}
            for(pb_hls_u32 e=begin;e<end;++e){
#if !defined(PB_ROLL_PRIORITY_CRITICAL) && !defined(PB_ROLL_PRIORITY_GUARDED_LOCALITY)
#pragma HLS PIPELINE II=1
#endif
                const pb_hls_u32 s=succ_idx[e];
                if(s>=tasks||remaining[s]==0U){status=PB_HLS_BAD_PATTERN;++errors;continue;}
                const pb_hls_u32 next=remaining[s]-1U;remaining[s]=next;
                if(next==0U){
                    state[s]=PB_ROLL_READY;
#if defined(PB_ROLL_PRIORITY_CRITICAL) || defined(PB_ROLL_PRIORITY_GUARDED_LOCALITY)
                    ready_order[s]=ready_order_tick++;
                    if(pb_roll_is_ssssm(kind[s])){
                        if(ss_ready>=PB_ROLL_READY_CAP){status=PB_HLS_BAD_SIZE;++errors;}
                        else ready_ss[ss_ready++]=s;
                    }else{
                        if(lu_ready>=PB_ROLL_READY_CAP){status=PB_HLS_BAD_SIZE;++errors;}
                        else ready_lu[lu_ready++]=s;
                    }
#else
                    if(pb_roll_is_ssssm(kind[s])){
                        if(ss_ready>=PB_ROLL_MAX_TASKS){status=PB_HLS_BAD_PATTERN;++errors;}
                        else if(ss_ready<PB_ROLL_READY_CAP){ready_ss[ss_tail]=s;ss_tail=ss_tail+1U==PB_ROLL_READY_CAP?0U:ss_tail+1U;++ss_ready;}
                        else {status=PB_HLS_BAD_SIZE;++errors;}
                    }else{
                        if(lu_ready>=PB_ROLL_MAX_TASKS){status=PB_HLS_BAD_PATTERN;++errors;}
                        else if(lu_ready<PB_ROLL_READY_CAP){ready_lu[lu_tail]=s;lu_tail=lu_tail+1U==PB_ROLL_READY_CAP?0U:lu_tail+1U;++lu_ready;}
                        else {status=PB_HLS_BAD_SIZE;++errors;}
                    }
#endif
                }
            }
        }
        if(status!=PB_HLS_OK&&!stop_sent){pb_roll_stops(q0,q1,q2,q3,q4,q5,q6,q7);stop_sent=true;}
        if(status==PB_HLS_OK){
#if defined(PB_ROLL_COST_BALANCE)
            pb_hls_u32 first_pe=PB_ROLL_NO_TASK;pb_hls_u64 first_load=0U;
            for(pb_hls_u32 probe=0U;probe<PB_ROLL_PES;++probe){
#pragma HLS UNROLL
                const pb_hls_u32 cand=(dispatch_rr+probe)&(PB_ROLL_PES-1U);
                const bool eligible=pe_task[cand]==PB_ROLL_NO_TASK&&
                    ((cand<PB_ROLL_LU_PES&&lu_ready!=0U)||(cand>=PB_ROLL_SS_BASE&&ss_ready!=0U));
                if(eligible&&(first_pe==PB_ROLL_NO_TASK||predicted_load[cand]<first_load)){
                    first_pe=cand;first_load=predicted_load[cand];
                }
            }
            if(first_pe!=PB_ROLL_NO_TASK)dispatch_rr=(first_pe+1U)&(PB_ROLL_PES-1U);
            for(pb_hls_u32 off=0U;off<PB_ROLL_PES;++off){
#else
            for(pb_hls_u32 off=0U;off<PB_ROLL_PES;++off){
#endif
#if defined(PB_ROLL_SERIAL_DEBUG)
                if(issued!=completed && off>0U) break;
#endif
                const pb_hls_u32 pe=
#if defined(PB_ROLL_COST_BALANCE)
                    (first_pe==PB_ROLL_NO_TASK?off:(first_pe+off)&(PB_ROLL_PES-1U));
#else
                    off;
#endif
                if(pe_task[pe]!=PB_ROLL_NO_TASK)continue;
                pb_hls_u32 chosen=PB_ROLL_NO_TASK;
                const bool ss_pe=pe>=PB_ROLL_SS_BASE;
                const pb_hls_u32 attempts=ss_pe?ss_ready:lu_ready;
#if defined(PB_ROLL_PRIORITY_CRITICAL) || defined(PB_ROLL_PRIORITY_GUARDED_LOCALITY)
                pb_hls_u64 max_priority=0U,best_score=0U;
                pb_hls_u32 chosen_pos=PB_ROLL_NO_TASK;
#if defined(PB_ROLL_PRIORITY_GUARDED_LOCALITY)
                /* Pass one finds the largest criticality among legal ready
                 * tasks.  The ready array is a compact unordered set; task
                 * arrival order is tracked separately for exact tie breaks. */
                for(pb_hls_u32 a=0U;a<attempts;++a){
                    const pb_hls_u32 t=ss_pe?ready_ss[a]:ready_lu[a];
                    if(t>=tasks||state[t]!=PB_ROLL_READY)continue;
                    const pb_global_worker_cmd candidate=pb_roll_cmd(t,pe,kind,aid,lid,uid,rows,cols,shared,eps);
                    bool hazard=false;
                    for(pb_hls_u32 other=0U;other<PB_ROLL_PES;++other){
#pragma HLS UNROLL
                        if(pe_task[other]!=PB_ROLL_NO_TASK&&pb_roll_conflict(candidate,pe_cmd[other]))hazard=true;
                    }
                    if(!hazard&&priority[t]>max_priority)max_priority=priority[t];
                }
#endif
                /* Critical-first selects maximum bottom level.  Guarded
                 * locality selects maximum cache reuse among legal tasks
                 * within 5% of the maximum bottom level. */
                for(pb_hls_u32 a=0U;a<attempts;++a){
                    const pb_hls_u32 t=ss_pe?ready_ss[a]:ready_lu[a];
                    if(t>=tasks||state[t]!=PB_ROLL_READY)continue;
#if defined(PB_ROLL_PRIORITY_GUARDED_LOCALITY)
                    if(max_priority!=0U&&priority[t]*100U<max_priority*95U)continue;
#endif
                    const pb_global_worker_cmd candidate=pb_roll_cmd(t,pe,kind,aid,lid,uid,rows,cols,shared,eps);
                    bool hazard=false;
                    for(pb_hls_u32 other=0U;other<PB_ROLL_PES;++other){
#pragma HLS UNROLL
                        if(pe_task[other]!=PB_ROLL_NO_TASK&&pb_roll_conflict(candidate,pe_cmd[other]))hazard=true;
                    }
                    if(hazard)continue;
#if defined(PB_ROLL_PRIORITY_GUARDED_LOCALITY)
                    const pb_hls_u64 score=pb_roll_locality_score(kind[t],aid[t],lid[t],uid[t],
                        desc,matrices,cache_tag,cache_valid);
#else
                    const pb_hls_u64 score=priority[t];
#endif
                    if(chosen==PB_ROLL_NO_TASK||score>best_score||
                       (score==best_score&&ready_order[t]<ready_order[chosen])){
                        chosen=t;chosen_pos=a;best_score=score;
                    }
                }
                if(chosen!=PB_ROLL_NO_TASK){
                    if(ss_pe){ready_ss[chosen_pos]=ready_ss[ss_ready-1U];--ss_ready;}
                    else {ready_lu[chosen_pos]=ready_lu[lu_ready-1U];--lu_ready;}
                }
#else
                /* The old loop was statically bounded by the full 512-task
                 * capacity for every PE, even when only a few ready entries
                 * existed.  Keep the same FIFO order and conflict policy,
                 * but bound the scan by the current ready count.  This cuts
                 * the wide ready-queue mux/comparator cone without changing
                 * the event protocol or the selected task sequence. */
                for(pb_hls_u32 a=0U;a<attempts;++a){
                    if(chosen!=PB_ROLL_NO_TASK)break;
                    pb_hls_u32 t=PB_ROLL_NO_TASK;
                    if(ss_pe){
                        t=ready_ss[ss_head];ss_head=ss_head+1U==PB_ROLL_READY_CAP?0U:ss_head+1U;--ss_ready;
                    }else{
                        t=ready_lu[lu_head];lu_head=lu_head+1U==PB_ROLL_READY_CAP?0U:lu_head+1U;--lu_ready;
                    }
                    if(t>=tasks||state[t]!=PB_ROLL_READY){status=PB_HLS_BAD_PATTERN;++errors;continue;}
                    const pb_global_worker_cmd candidate=pb_roll_cmd(t,pe,kind,aid,lid,uid,rows,cols,shared,eps);
                    bool conflict=false;
                    for(pb_hls_u32 other=0U;other<PB_ROLL_PES;++other){
#pragma HLS UNROLL
                        if(pe_task[other]!=PB_ROLL_NO_TASK&&pb_roll_conflict(candidate,pe_cmd[other]))
                            conflict=true;
                    }
                    if(!conflict)chosen=t;
                    else if(ss_pe){
                        if(ss_ready<PB_ROLL_READY_CAP){ready_ss[ss_tail]=t;ss_tail=ss_tail+1U==PB_ROLL_READY_CAP?0U:ss_tail+1U;++ss_ready;} else {status=PB_HLS_BAD_SIZE;++errors;}
                    }else{
                        if(lu_ready<PB_ROLL_READY_CAP){ready_lu[lu_tail]=t;lu_tail=lu_tail+1U==PB_ROLL_READY_CAP?0U:lu_tail+1U;++lu_ready;} else {status=PB_HLS_BAD_SIZE;++errors;}
                    }
                }
#endif
                if(chosen!=PB_ROLL_NO_TASK){
                    const pb_global_worker_cmd c=pb_roll_cmd(chosen,pe,kind,aid,lid,uid,rows,cols,shared,eps);
                    state[chosen]=PB_ROLL_INFLIGHT;pe_task[pe]=chosen;pe_cmd[pe]=c;
#if defined(PB_ROLL_COST_BALANCE)
                    inflight_cost[pe]=pb_roll_predicted_cost(c.kind,c.a_rows,c.a_cols,c.shared_dim);
                    predicted_load[pe]+=inflight_cost[pe];
#endif
#if defined(PB_ROLL_PRIORITY_GUARDED_LOCALITY)
                    pb_roll_locality_touch_task(c.kind,c.a_matrix,c.l_matrix,c.u_matrix,
                        desc,matrices,cache_tag,cache_words,cache_age,cache_valid,cache_used,cache_tick);
#endif
                    pb_roll_send(pe,c,q0,q1,q2,q3,q4,q5,q6,q7);++issued;
                    if(issued>PB_ROLL_PES&&completed<issued)++reissued;
#if defined(PB_ROLL_SERIAL_DEBUG)
                    break;
#endif
                }
            }
        }
        pb_hls_u32 lu=0U,ss=0U;
        for(pb_hls_u32 pe=0U;pe<PB_ROLL_PES;++pe){
#pragma HLS UNROLL
            if(pe_task[pe]!=PB_ROLL_NO_TASK){if(pe<PB_ROLL_LU_PES)++lu;else ++ss;}
        }
        if(lu>max_lu)max_lu=lu;if(ss>max_ss)max_ss=ss;
        if(lu+ss>max_inflight)max_inflight=lu+ss;
        if(completed==tasks&&!stop_sent){
            /* Every task has reached its commit ACK and its completion has
             * been accepted.  Stop the numerical makespan here, before the
             * sentinel/statistics drain, so worker shutdown bookkeeping does
             * not dilute the utilization denominator. */
            pb_roll_makespan_mark(makespan_control,true);
            makespan_stopped=true;
            pb_roll_stops(q0,q1,q2,q3,q4,q5,q6,q7);stop_sent=true;
        }
        if(stop_sent&&stop_count==PB_ROLL_PES)break;
        if(!stop_sent&&issued==completed&&completed<tasks){
            if(lu_ready==0U&&ss_ready==0U){status=PB_HLS_BAD_PATTERN;++errors;pb_roll_stops(q0,q1,q2,q3,q4,q5,q6,q7);stop_sent=true;}
        }
    }
    if(!stop_sent)pb_roll_stops(q0,q1,q2,q3,q4,q5,q6,q7);
    if((completed!=tasks||stop_count!=PB_ROLL_PES)&&status==PB_HLS_OK){status=PB_HLS_TIMEOUT;++errors;}
    if(!makespan_stopped)pb_roll_makespan_mark(makespan_control,true);
    pb_roll_emit_summary(summary_out,issued,completed,max_inflight,max_lu,max_ss,
        reissued,read_bytes,write_bytes,scheduler_cycles,errors,status,worker_stats);
}

template<int PE>
static void pb_roll_worker(
    hls::stream<pb_global_worker_cmd> &in,
#if defined(PB_ROLL_DONE_ARBITER)
    hls::stream<pb_roll_done> &done_event,
#if !defined(PB_ROLL_DONE_NO_ACK)
    hls::stream<bool> &done_ack,
#endif
#else
    hls::stream<pb_roll_done> &out,
#endif
#if defined(PB_ROLL_BUSY_TIMER) && defined(PB_ROLL_DONE_ARBITER) && !defined(PB_ROLL_DONE_NO_ACK)
    hls::stream<pb_roll_busy_control> &busy_control,
    hls::stream<pb_roll_busy_reply> &busy_reply,
#endif
    hls::stream<pb_pool_pkt> &req,hls::stream<pb_pool_pkt> &rsp)
{
#pragma HLS INLINE off
    pb_hls_u32 ap[PB_STAGED_PTR_CAP],app[PB_STAGED_PTR_CAP];
    pb_hls_u32 lp[PB_STAGED_PTR_CAP],lpp[PB_STAGED_PTR_CAP];
    pb_hls_u32 up[PB_STAGED_PTR_CAP],upp[PB_STAGED_PTR_CAP];
    pb_hls_lword a0[PB_ROLL_WORKER_STAGE_CAP],a1[PB_ROLL_WORKER_STAGE_CAP],a2[PB_ROLL_WORKER_STAGE_CAP],a3[PB_ROLL_WORKER_STAGE_CAP];
    pb_hls_lword l0[PB_ROLL_WORKER_STAGE_CAP],l1[PB_ROLL_WORKER_STAGE_CAP],l2[PB_ROLL_WORKER_STAGE_CAP],l3[PB_ROLL_WORKER_STAGE_CAP];
    pb_hls_lword u0[PB_ROLL_WORKER_STAGE_CAP],u1[PB_ROLL_WORKER_STAGE_CAP],u2[PB_ROLL_WORKER_STAGE_CAP],u3[PB_ROLL_WORKER_STAGE_CAP];
#if defined(PB_ROLL_REAL_TILE_ADAPTER)
    pb_hls_lword a0_pong[PB_ROLL_TILE_LANE_CAP],a1_pong[PB_ROLL_TILE_LANE_CAP];
    pb_hls_lword a2_pong[PB_ROLL_TILE_LANE_CAP],a3_pong[PB_ROLL_TILE_LANE_CAP];
    pb_hls_lword u0_pong[PB_ROLL_TILE_LANE_CAP],u1_pong[PB_ROLL_TILE_LANE_CAP];
    pb_hls_lword u2_pong[PB_ROLL_TILE_LANE_CAP],u3_pong[PB_ROLL_TILE_LANE_CAP];
#pragma HLS BIND_STORAGE variable=a0_pong type=ram_2p impl=bram
#pragma HLS BIND_STORAGE variable=a1_pong type=ram_2p impl=bram
#pragma HLS BIND_STORAGE variable=a2_pong type=ram_2p impl=bram
#pragma HLS BIND_STORAGE variable=a3_pong type=ram_2p impl=bram
#pragma HLS BIND_STORAGE variable=u0_pong type=ram_2p impl=bram
#pragma HLS BIND_STORAGE variable=u1_pong type=ram_2p impl=bram
#pragma HLS BIND_STORAGE variable=u2_pong type=ram_2p impl=bram
#pragma HLS BIND_STORAGE variable=u3_pong type=ram_2p impl=bram
#endif
    /* Explicit protocol FSM.  Keeping request emission and response
     * consumption in different loop states is important for Vitis HLS
     * 2022.2: if both calls are in one helper, the response-dependent
     * predicate can be scheduled before the request write and the RTL
     * request is silently suppressed. */
    pb_global_worker_cmd c={};
    pb_hls_u32 phase=0U; /* 0 command, 1/3/5 req, 2/4/6 rsp, 7 kernel,
                          * 8/10 commit-send, 9/11 pool ack, 12 done,
                          * 13 fast-worker latency, 14 busy-reply,
                          * 15 busy-timer termination reply */
    pb_hls_u32 al=0U,ll=0U,ul=0U;
    pb_hls_u32 ap_len=0U,lp_len=0U,up_len=0U;
    pb_hls_u32 ap_pack_len=0U,lp_pack_len=0U,up_pack_len=0U;
    pb_hls_u64 rb=0U,wb=0U; pb_hls_u32 ks=PB_HLS_OK;
    pb_roll_worker_stats worker_stats={};
    bool done_valid=false,done_sent=false,stop_pending=false;
    bool fast_pool_done=false;
    pb_roll_done done_payload={};
#if defined(PB_FAST_RTL_WORKER) && defined(__SYNTHESIS__)
    pb_hls_u32 fast_wait=0U,fast_backpressure=0U;
#endif
    for(pb_hls_u64 guard=0U;guard<PB_ROLL_MAX_POLLS;++guard){
#if defined(PB_ROLL_DONE_ARBITER)
#if defined(PB_ROLL_DONE_NO_ACK)
        if(done_valid){
            done_event.write(done_payload);done_valid=false;done_sent=false;
            if(stop_pending)return;
            phase=0U;continue;
        }
#else
        /* The completion acknowledgement is deliberately drained
         * non-blockingly.  Waiting on the reverse FIFO in the same DATAFLOW
         * process creates a scheduler<->worker cycle in Vitis HLS 2022.2;
         * the pool COMMIT_ACK (phase 9/11) is still blocking and is the
         * architectural dependency-release point.  done_ack remains an
         * explicit handshake and is consumed before a stop is retired. */
        if(done_sent){
            bool ack_seen=false;
            if(done_ack.read_nb(ack_seen)){
                done_sent=false;
                if(stop_pending)return;
#if defined(PB_ROLL_BUSY_TIMER)
                /* A task keeps its PE occupied until the scheduler has
                 * accepted its completion.  End the independent timer here,
                 * after the pool COMMIT_ACK and after done_ack. */
                pb_roll_busy_control b={};b.op=PB_ROLL_BUSY_STOP;
                busy_control.write(b);phase=14U;continue;
#endif
            }
            if(stop_pending)continue;
        }
        if(done_valid){
            /* Sparse valid/payload channel: no heartbeat is emitted while
             * the worker is idle or inside a kernel.  The absence of an event
             * is done_valid=0; this lets the arbiter poll without requiring
             * every worker to make progress in lockstep. */
            if(!done_sent){
#if defined(PB_ROLL_BUSY_TIMER)
                PB_ROLL_BUSY_MARK(PB_ROLL_BUSY_BACKPRESSURE);
#endif
                done_event.write(done_payload);done_sent=true;done_valid=false;phase=0U;continue;
            }
            continue;
        }
#endif
#endif
        if(phase!=0U){
#if !defined(PB_ROLL_BUSY_TIMER)
            ++worker_stats.active_cycles;
#endif
#if defined(PB_FAST_RTL_WORKER) && defined(__SYNTHESIS__)
            if(fast_backpressure!=0U)++worker_stats.backpressure_cycles;
            else if(phase==13U)++worker_stats.compute_cycles;
            else if(phase>=1U&&phase<=6U)++worker_stats.pool_wait_cycles;
            else if(phase>=8U&&phase<=11U)++worker_stats.commit_wait_cycles;
#endif
        }
        if(phase==0U){
            if(in.empty())continue;
            in.read(c);
            if(c.task_id==PB_ROLL_NO_TASK){
#if defined(PB_ROLL_BUSY_TIMER) && defined(PB_ROLL_DONE_ARBITER) && !defined(PB_ROLL_DONE_NO_ACK)
                /* Wait for the timer's final reply before forwarding the
                 * worker sentinel, so the scheduler receives all eight
                 * complete occupancy totals in its existing stats packet. */
                pb_roll_busy_control b={};b.op=PB_ROLL_BUSY_TERMINATE;
                busy_control.write(b);phase=15U;continue;
#else
                pb_pool_pkt ps={};ps.worker=PE;ps.op=PB_POOL_STOP;req.write(ps);
                pb_roll_done stop={};stop.task_id=PB_ROLL_NO_TASK;stop.pe_id=PE;
                stop.task_count=worker_stats.task_count;
                stop.active_cycles=worker_stats.active_cycles;
                stop.compute_cycles=worker_stats.compute_cycles;
                stop.pool_wait_cycles=worker_stats.pool_wait_cycles;
                stop.commit_wait_cycles=worker_stats.commit_wait_cycles;
                stop.backpressure_cycles=worker_stats.backpressure_cycles;
#if defined(PB_ROLL_DONE_ARBITER)
                done_payload=stop;done_valid=true;done_sent=false;stop_pending=true;
#else
                out.write(stop);return;
#endif
#endif
            }
            ++worker_stats.task_count;
            rb=0U;wb=0U;ks=PB_HLS_OK;al=0U;ll=0U;ul=0U;
            ap_len=0U;lp_len=0U;up_len=0U;
            ap_pack_len=0U;lp_pack_len=0U;up_pack_len=0U;fast_pool_done=false;
            const bool kind_ok=PE<4?(c.kind<=PB_LU_SHARED_TSTRF):(c.kind==PB_LU_SHARED_SSSSM);
            if(c.pe_id!=(pb_hls_u32)PE||!kind_ok)ks=PB_HLS_BAD_SIZE;
            if(ks==PB_HLS_OK){
#if defined(PB_ROLL_BUSY_TIMER) && defined(PB_ROLL_DONE_ARBITER) && !defined(PB_ROLL_DONE_NO_ACK)
                pb_roll_busy_control b={};b.op=PB_ROLL_BUSY_START;busy_control.write(b);
#endif
#if defined(PB_FAST_RTL_WORKER) && defined(__SYNTHESIS__)
                fast_backpressure=pb_fast_backpressure_cycles(c.task_id,PE,1U);
#endif
                phase=1U;
            }else phase=12U;
        } else if(phase==14U){
#if defined(PB_ROLL_BUSY_TIMER) && defined(PB_ROLL_DONE_ARBITER) && !defined(PB_ROLL_DONE_NO_ACK)
            pb_roll_busy_reply r={};
            if(busy_reply.read_nb(r)){
                worker_stats.active_cycles+=r.active_cycles;
                worker_stats.compute_cycles+=r.compute_cycles;
                worker_stats.pool_wait_cycles+=r.pool_wait_cycles;
                worker_stats.commit_wait_cycles+=r.commit_wait_cycles;
                worker_stats.backpressure_cycles+=r.backpressure_cycles;
                phase=0U;
            }
#else
            phase=0U;
#endif
        } else if(phase==15U){
#if defined(PB_ROLL_BUSY_TIMER) && defined(PB_ROLL_DONE_ARBITER) && !defined(PB_ROLL_DONE_NO_ACK)
            pb_roll_busy_reply r={};
            if(!busy_reply.read_nb(r))continue;
            /* r.cycles must be zero: termination is sent only after the
             * prior task's STOP reply has been consumed.  Retain it to make
             * a future protocol violation visible in the aggregate. */
            worker_stats.active_cycles+=r.active_cycles;
            worker_stats.compute_cycles+=r.compute_cycles;
            worker_stats.pool_wait_cycles+=r.pool_wait_cycles;
            worker_stats.commit_wait_cycles+=r.commit_wait_cycles;
            worker_stats.backpressure_cycles+=r.backpressure_cycles;
            pb_pool_pkt ps={};ps.worker=PE;ps.op=PB_POOL_STOP;req.write(ps);
            pb_roll_done stop={};stop.task_id=PB_ROLL_NO_TASK;stop.pe_id=PE;
            stop.task_count=worker_stats.task_count;
            stop.active_cycles=worker_stats.active_cycles;
            stop.compute_cycles=worker_stats.compute_cycles;
            stop.pool_wait_cycles=worker_stats.pool_wait_cycles;
            stop.commit_wait_cycles=worker_stats.commit_wait_cycles;
            stop.backpressure_cycles=worker_stats.backpressure_cycles;
            done_payload=stop;done_valid=true;done_sent=false;stop_pending=true;
            continue;
#else
            phase=0U;
#endif
        } else if(phase==1U){
#if defined(PB_FAST_RTL_WORKER) && defined(__SYNTHESIS__)
            if(fast_backpressure!=0U){--fast_backpressure;continue;}
#endif
            pb_pool_pkt rq={};rq.worker=PE;rq.matrix=c.a_matrix;
#if defined(PB_ROLL_REAL_TILE_ADAPTER) && (!defined(PB_FAST_RTL_WORKER) || defined(PB_FAST_RTL_POOL_TILES))
#if defined(PB_FAST_RTL_POOL_TILES)
            rq.op=PB_POOL_META_REQ;
#else
#if defined(PB_ROLL_STREAMED_LU_TILES)
            rq.op=PB_POOL_META_REQ;
#else
            rq.op=(c.kind==PB_LU_SHARED_GESSM||c.kind==PB_LU_SHARED_SSSSM)?PB_POOL_META_REQ:PB_POOL_STAGE_REQ;
#endif
#endif
#else
            rq.op=PB_POOL_STAGE_REQ;
#endif
            req.write(rq);
#if defined(PB_FAST_RTL_WORKER) && defined(__SYNTHESIS__)
            fast_backpressure=pb_fast_backpressure_cycles(c.task_id,PE,2U);
#endif
            phase=2U;
        } else if(phase==2U){
#if defined(PB_FAST_RTL_WORKER) && defined(__SYNTHESIS__)
            if(fast_backpressure!=0U){--fast_backpressure;continue;}
#endif
#if defined(PB_ROLL_REAL_TILE_ADAPTER) && (!defined(PB_FAST_RTL_WORKER) || defined(PB_FAST_RTL_POOL_TILES))
#if defined(PB_FAST_RTL_POOL_TILES)
            ks=pb_pool_worker_meta_recv_ex(rsp,ap,app,ap_len,ap_pack_len,al);
#else
            if(c.kind==PB_LU_SHARED_GESSM||c.kind==PB_LU_SHARED_SSSSM
#if defined(PB_ROLL_STREAMED_LU_TILES)
               ||c.kind==PB_LU_SHARED_GETRF||c.kind==PB_LU_SHARED_TSTRF
#endif
              )
                ks=pb_pool_worker_meta_recv(rsp,ap,app,al);
            else {
                ks=pb_pool_worker_stage_recv(rsp,ap,app,a0,a1,a2,a3,al);
                rb+=(pb_hls_u64)al*4U*sizeof(pb_hls_lword);
            }
#endif
#else
            ks=pb_pool_worker_stage_recv(rsp,ap,app,a0,a1,a2,a3,al);
            rb+=(pb_hls_u64)al*4U*sizeof(pb_hls_lword);
#endif
            if(ks==PB_HLS_OK){
#if defined(PB_FAST_RTL_WORKER) && defined(__SYNTHESIS__)
                fast_backpressure=pb_fast_backpressure_cycles(c.task_id,PE,3U);
#endif
                phase=3U;
            }else phase=12U;
        } else if(phase==3U){
#if defined(PB_FAST_RTL_WORKER) && defined(__SYNTHESIS__)
            if(fast_backpressure!=0U){--fast_backpressure;continue;}
#endif
            pb_pool_pkt rq={};rq.worker=PE;rq.matrix=c.l_matrix;
#if defined(PB_ROLL_REAL_TILE_ADAPTER) && defined(PB_FAST_RTL_POOL_TILES)
            rq.op=PB_POOL_META_REQ;
#elif defined(PB_ROLL_REAL_TILE_ADAPTER) && defined(PB_ROLL_STREAMED_LU_TILES)
#ifdef PB_ROLL_PAGED_PANELS
            rq.op=PB_POOL_META_REQ;
#else
            rq.op=(c.kind==PB_LU_SHARED_GETRF||c.kind==PB_LU_SHARED_TSTRF)?
                PB_POOL_META_REQ:PB_POOL_STAGE_REQ;
#endif
#else
            rq.op=PB_POOL_STAGE_REQ;
#endif
            req.write(rq);phase=4U;
#if defined(PB_FAST_RTL_WORKER) && defined(__SYNTHESIS__)
            fast_backpressure=pb_fast_backpressure_cycles(c.task_id,PE,4U);
#endif
        } else if(phase==4U){
#if defined(PB_FAST_RTL_WORKER) && defined(__SYNTHESIS__)
            if(fast_backpressure!=0U){--fast_backpressure;continue;}
#endif
#if defined(PB_ROLL_REAL_TILE_ADAPTER) && defined(PB_FAST_RTL_POOL_TILES)
            ks=pb_pool_worker_meta_recv_ex(rsp,lp,lpp,lp_len,lp_pack_len,ll);
#elif defined(PB_ROLL_REAL_TILE_ADAPTER) && defined(PB_ROLL_STREAMED_LU_TILES)
#ifdef PB_ROLL_PAGED_PANELS
            ks=pb_pool_worker_meta_recv(rsp,lp,lpp,ll);
#else
            if(c.kind==PB_LU_SHARED_GETRF||c.kind==PB_LU_SHARED_TSTRF)
                ks=pb_pool_worker_meta_recv(rsp,lp,lpp,ll);
            else {
                ks=pb_pool_worker_stage_recv(rsp,lp,lpp,l0,l1,l2,l3,ll);
                rb+=(pb_hls_u64)ll*4U*sizeof(pb_hls_lword);
            }
#endif
#else
            ks=pb_pool_worker_stage_recv(rsp,lp,lpp,l0,l1,l2,l3,ll);
            rb+=(pb_hls_u64)ll*4U*sizeof(pb_hls_lword);
#endif
            if(ks==PB_HLS_OK){
#if defined(PB_FAST_RTL_WORKER) && defined(__SYNTHESIS__)
                fast_backpressure=pb_fast_backpressure_cycles(c.task_id,PE,5U);
#endif
                phase=5U;
            }else phase=12U;
        } else if(phase==5U){
#if defined(PB_FAST_RTL_WORKER) && defined(__SYNTHESIS__)
            if(fast_backpressure!=0U){--fast_backpressure;continue;}
#endif
            pb_pool_pkt rq={};rq.worker=PE;rq.matrix=c.u_matrix;
#if defined(PB_ROLL_REAL_TILE_ADAPTER) && (!defined(PB_FAST_RTL_WORKER) || defined(PB_FAST_RTL_POOL_TILES))
#if defined(PB_FAST_RTL_POOL_TILES)
            if(c.kind==PB_LU_SHARED_GESSM){phase=7U;continue;}
            rq.op=PB_POOL_META_REQ;
#else
            if(c.kind==PB_LU_SHARED_GESSM){phase=7U;continue;}
#if defined(PB_ROLL_STREAMED_LU_TILES)
            rq.op=PB_POOL_META_REQ;
#else
            rq.op=c.kind==PB_LU_SHARED_SSSSM?PB_POOL_META_REQ:PB_POOL_STAGE_REQ;
#endif
#endif
#else
            rq.op=PB_POOL_STAGE_REQ;
#endif
            req.write(rq);
#if defined(PB_FAST_RTL_WORKER) && defined(__SYNTHESIS__)
            fast_backpressure=pb_fast_backpressure_cycles(c.task_id,PE,6U);
#endif
            phase=6U;
        } else if(phase==6U){
#if defined(PB_FAST_RTL_WORKER) && defined(__SYNTHESIS__)
            if(fast_backpressure!=0U){--fast_backpressure;continue;}
#endif
#if defined(PB_ROLL_REAL_TILE_ADAPTER) && (!defined(PB_FAST_RTL_WORKER) || defined(PB_FAST_RTL_POOL_TILES))
#if defined(PB_FAST_RTL_POOL_TILES)
            ks=pb_pool_worker_meta_recv_ex(rsp,up,upp,up_len,up_pack_len,ul);
#else
            if(c.kind==PB_LU_SHARED_SSSSM
#if defined(PB_ROLL_STREAMED_LU_TILES)
               ||c.kind==PB_LU_SHARED_GETRF||c.kind==PB_LU_SHARED_TSTRF
#endif
              )ks=pb_pool_worker_meta_recv(rsp,up,upp,ul);
            else {ks=pb_pool_worker_stage_recv(rsp,up,upp,u0,u1,u2,u3,ul);rb+=(pb_hls_u64)ul*4U*sizeof(pb_hls_lword);}
#endif
#else
            ks=pb_pool_worker_stage_recv(rsp,up,upp,u0,u1,u2,u3,ul);
            rb+=(pb_hls_u64)ul*4U*sizeof(pb_hls_lword);
#endif
            if(ks==PB_HLS_OK)phase=7U;else phase=12U;
        } else if(phase==7U){
#if defined(PB_ROLL_BUSY_TIMER) && defined(PB_ROLL_DONE_ARBITER) && !defined(PB_ROLL_DONE_NO_ACK)
            PB_ROLL_BUSY_MARK(PB_ROLL_BUSY_COMPUTE);
#endif
#if defined(PB_FAST_RTL_WORKER) && defined(__SYNTHESIS__)
            /* Preserve real staging and commit traffic, but replace the
             * arithmetic datapath by a task-specific latency counter. */
#if defined(PB_FAST_RTL_POOL_TILES)
            ks=pb_fast_pool_tile_transport(c,PE,ap,app,ap_len,al,lp,lpp,lp_len,ll,
                up,upp,up_len,ul,a0,a1,a2,a3,l0,l1,l2,l3,u0,u1,u2,u3,req,rsp,rb,wb);
            if(ks==PB_HLS_OK){
                fast_pool_done=true;
                fast_wait=pb_fast_task_wait_cycles(c.kind,c.a_rows,c.a_cols,c.shared_dim,al,ll,ul);
                phase=13U;
            }else phase=12U;
#else
            fast_wait=pb_fast_task_wait_cycles(c.kind,c.a_rows,c.a_cols,c.shared_dim,al,ll,ul);
            phase=13U;continue;
#endif
#elif defined(PB_ROLL_DIAG_STUB_KERNEL) && defined(__SYNTHESIS__)
            rb=sizeof(pb_global_worker_cmd);wb=sizeof(pb_roll_done);ks=PB_HLS_OK;
#else
#if defined(PB_ROLL_STREAMED_LU_TILES)
            if(c.kind==PB_LU_SHARED_GETRF||c.kind==PB_LU_SHARED_TSTRF){
                ks=pb_roll_streamed_getrf_tstrf<PE>(c,ap,app,lp,lpp,up,upp,
                    a0,a1,a2,a3,l0,l1,l2,l3,u0,u1,u2,u3,req,rsp,rb,wb PB_ROLL_BUSY_ARG);
                phase=12U;continue;
            }
#endif
#if defined(PB_ROLL_REAL_TILE_ADAPTER)
            if(c.kind==PB_LU_SHARED_GESSM||c.kind==PB_LU_SHARED_SSSSM){
#ifdef PB_ROLL_PAGED_PANELS
                pb_panel_fifo pool={PE,req,rsp PB_ROLL_BUSY_ARG};
                ks=pb_roll_paged_panel_task<(PE>=4)>(c,pool,ap,app,lp,lpp,up,upp,rb,wb);
#else
                ks=pb_roll_exact_column_tiles<PE>(c,ap,app,lp,lpp,l0,l1,l2,l3,up,upp,
                    a0,a1,a2,a3,a0_pong,a1_pong,a2_pong,a3_pong,
                    u0,u1,u2,u3,u0_pong,u1_pong,u2_pong,u3_pong,req,rsp,rb,wb PB_ROLL_BUSY_ARG);
#endif
                phase=12U;continue;
            }
#endif
#if defined(PB_ROLL_DIAG_POOL_PROTOCOL) && defined(__SYNTHESIS__)
            ks=PB_HLS_OK;
#else
            if(PE<4){
#if !defined(PB_ROLL_STREAMED_LU_TILES)
#if defined(PB_ROLL_SPECIALIZED_TILED_LU)
                pb_hybrid_getrf_tstrf_dispatch(c.kind,ap,app,a0,a1,a2,a3,lp,lpp,l0,l1,l2,l3,up,upp,u0,u1,u2,u3,
                    c.a_rows,c.a_cols,c.shared_dim,c.pivot_eps,ks);
#else
                pb_hybrid_lu_dispatch(c.kind,ap,app,a0,a1,a2,a3,lp,lpp,l0,l1,l2,l3,up,upp,u0,u1,u2,u3,
                    c.a_rows,c.a_cols,c.shared_dim,c.pivot_eps,ks);
#endif
#else
                /* GESSM has already returned through the exact column-tile
                 * adapter above.  GETRF/TSTRF have already returned through
                 * pb_roll_streamed_getrf_tstrf(), so no full-stage arithmetic
                 * core is instantiated in this hierarchy. */
                ks=PB_HLS_BAD_SIZE;
#endif
            }
#if !defined(PB_ROLL_REAL_TILE_ADAPTER)
            else pb_hybrid_ssssm_dispatch(ap,app,a0,a1,a2,a3,lp,lpp,l0,l1,l2,l3,up,upp,u0,u1,u2,u3,
                c.a_rows,c.a_cols,c.shared_dim,ks);
#else
            /* In real-tile builds PE4..PE7 always returned through
             * pb_roll_exact_column_tiles() above.  Compile the legacy
             * full-stage SSSSM datapath out instead of relying on HLS to
             * prove the runtime kind branch unreachable. */
            else ks=PB_HLS_BAD_SIZE;
#endif
#endif
#endif
            if(ks==PB_HLS_OK)phase=8U;else phase=12U;
        } else if(phase==13U){
#if defined(PB_FAST_RTL_WORKER) && defined(__SYNTHESIS__)
            if(fast_wait>1U){--fast_wait;continue;}
            fast_wait=0U;ks=PB_HLS_OK;
            fast_backpressure=pb_fast_backpressure_cycles(c.task_id,PE,8U);
            phase=fast_pool_done?12U:8U;
#else
            ks=PB_HLS_BAD_PATTERN;phase=12U;
#endif
        } else if(phase==8U){
#if defined(PB_ROLL_BUSY_TIMER) && defined(PB_ROLL_DONE_ARBITER) && !defined(PB_ROLL_DONE_NO_ACK)
            PB_ROLL_BUSY_MARK(PB_ROLL_BUSY_COMMIT);
#endif
#if defined(PB_FAST_RTL_WORKER) && defined(__SYNTHESIS__)
            if(fast_backpressure!=0U){--fast_backpressure;continue;}
#endif
            if(c.kind==PB_LU_SHARED_GETRF)pb_pool_worker_commit_send(PE,c.l_matrix,ll,req,l0,l1,l2,l3);
            else pb_pool_worker_commit_send(PE,c.a_matrix,al,req,a0,a1,a2,a3);
#if defined(PB_FAST_RTL_WORKER) && defined(__SYNTHESIS__)
            fast_backpressure=pb_fast_backpressure_cycles(c.task_id,PE,9U);
#endif
            phase=9U;
        } else if(phase==9U){
#if defined(PB_FAST_RTL_WORKER) && defined(__SYNTHESIS__)
            if(fast_backpressure!=0U){--fast_backpressure;continue;}
#endif
            ks=pb_pool_worker_commit_recv(rsp);
            if(ks!=PB_HLS_OK)phase=12U;
            else if(c.kind==PB_LU_SHARED_GETRF){
#if defined(PB_FAST_RTL_WORKER) && defined(__SYNTHESIS__)
                fast_backpressure=pb_fast_backpressure_cycles(c.task_id,PE,10U);
#endif
                phase=10U;
            }
            else {wb+=(pb_hls_u64)al*4U*sizeof(pb_hls_lword);phase=12U;}
        } else if(phase==10U){
#if defined(PB_FAST_RTL_WORKER) && defined(__SYNTHESIS__)
            if(fast_backpressure!=0U){--fast_backpressure;continue;}
#endif
            pb_pool_worker_commit_send(PE,c.u_matrix,ul,req,u0,u1,u2,u3);phase=11U;
#if defined(PB_FAST_RTL_WORKER) && defined(__SYNTHESIS__)
            fast_backpressure=pb_fast_backpressure_cycles(c.task_id,PE,11U);
#endif
        } else if(phase==11U){
#if defined(PB_FAST_RTL_WORKER) && defined(__SYNTHESIS__)
            if(fast_backpressure!=0U){--fast_backpressure;continue;}
#endif
            ks=pb_pool_worker_commit_recv(rsp);if(ks==PB_HLS_OK)wb+=(pb_hls_u64)(ll+ul)*4U*sizeof(pb_hls_lword);phase=12U;
        } else if(phase==12U) { /* emit completion and wait for explicit ack */
#if defined(PB_ROLL_BUSY_TIMER) && defined(PB_ROLL_DONE_ARBITER) && !defined(PB_ROLL_DONE_NO_ACK)
            PB_ROLL_BUSY_MARK(PB_ROLL_BUSY_BACKPRESSURE);
#endif
            pb_roll_done d={};d.task_id=c.task_id;d.pe_id=PE;d.kind=c.kind;d.status=ks;d.read_bytes=rb;d.write_bytes=wb;
#if defined(PB_ROLL_DONE_ARBITER)
            done_payload=d;done_valid=true;done_sent=false;
#else
            out.write(d);phase=0U;
#endif
        }
    }
    pb_roll_done d={};d.task_id=PB_ROLL_NO_TASK-1U;d.pe_id=PE;d.status=PB_HLS_TIMEOUT;
    d.task_count=worker_stats.task_count;
    d.active_cycles=worker_stats.active_cycles;
    d.compute_cycles=worker_stats.compute_cycles;
    d.pool_wait_cycles=worker_stats.pool_wait_cycles;
    d.commit_wait_cycles=worker_stats.commit_wait_cycles;
    d.backpressure_cycles=worker_stats.backpressure_cycles;
#if defined(PB_ROLL_DONE_ARBITER)
    done_payload=d;done_valid=true;done_sent=false;stop_pending=true;
#if defined(PB_ROLL_DONE_NO_ACK)
    done_event.write(done_payload);
    return;
#else
    for(pb_hls_u32 k=0U;k<PB_ROLL_MAX_POLLS;++k){
        if(!done_sent){done_event.write(done_payload);done_sent=true;done_valid=false;continue;}
        bool ack_seen=false;
        if(done_ack.read_nb(ack_seen)){done_sent=false;return;}
    }
#endif
#else
    out.write(d);
#endif
}

/* Sequential C model.  It preserves the same dependency-release point and
 * canonical pool semantics.  The synthesized branch below is the physical
 * rolling DATAFLOW implementation. */
#if defined(PB_ROLL_REAL_TILE_ADAPTER)
/* Host shadow for the streamed GETRF/TSTRF state machine.  It intentionally
 * reads and writes the canonical global CSC4 pool one column at a time.  The
 * only payload-sized state is the four-lane row accumulator; no full A/L/U
 * block is copied into a worker slot.  Keeping this as a CSim shadow first
 * lets the existing whole-DAG word comparison validate the arithmetic order
 * before the same state machine is connected to pool TILE_REQ/COMMIT in RTL. */
#if defined(PB_ROLL_STREAMED_LU_TILES) && !defined(__SYNTHESIS__)
static pb_hls_u32 pb_roll_shadow_row(pb_hls_lword x){return (pb_hls_u32)(x&0xffffffffULL);}
static pb_hls_f32 pb_roll_shadow_value(pb_hls_lword x){union{pb_hls_u32 u;pb_hls_f32 f;}b;b.u=(pb_hls_u32)(x>>32);return b.f;}
static pb_hls_lword pb_roll_shadow_with_value(pb_hls_lword x,pb_hls_f32 v){union{pb_hls_u32 u;pb_hls_f32 f;}b;b.f=v;return ((pb_hls_lword)b.u<<32)|(x&0xffffffffULL);}
static pb_hls_lword pb_roll_shadow_get(const pb_global_matrix_desc &d,const pb_hls_u32 *ptr,
    const pb_hls_u32 *pack,const pb_hls_lword *x0,const pb_hls_lword *x1,
    const pb_hls_lword *x2,const pb_hls_lword *x3,pb_hls_u32 col,pb_hls_u32 local)
{
    const pb_hls_u32 w=d.lane_offset+pack[d.pack_ptr_offset+col]+(local>>2U);
    switch(local&3U){case 0U:return x0[w];case 1U:return x1[w];case 2U:return x2[w];default:return x3[w];}
}
static void pb_roll_shadow_put(const pb_global_matrix_desc &d,const pb_hls_u32 *pack,
    pb_hls_lword *x0,pb_hls_lword *x1,pb_hls_lword *x2,pb_hls_lword *x3,
    pb_hls_u32 col,pb_hls_u32 local,pb_hls_f32 value)
{
    const pb_hls_u32 w=d.lane_offset+pack[d.pack_ptr_offset+col]+(local>>2U);
    switch(local&3U){case 0U:x0[w]=pb_roll_shadow_with_value(x0[w],value);break;
    case 1U:x1[w]=pb_roll_shadow_with_value(x1[w],value);break;
    case 2U:x2[w]=pb_roll_shadow_with_value(x2[w],value);break;
    default:x3[w]=pb_roll_shadow_with_value(x3[w],value);break;}
}
static pb_hls_f32 pb_roll_shadow_acc(const pb_hls_f32 *base,const pb_hls_f32 *d0,
    const pb_hls_f32 *d1,const pb_hls_f32 *d2,const pb_hls_f32 *d3,pb_hls_u32 row)
{return base[row]+(d0[row]+d1[row])+(d2[row]+d3[row]);}

static void pb_roll_csim_streamed_getrf_tstrf(
    const pb_global_worker_cmd &c,const pb_global_matrix_desc *desc,pb_hls_u32 matrices,
    const pb_hls_u32 *ptr,pb_hls_u32 ptr_count,const pb_hls_u32 *pack,pb_hls_u32 pack_count,
    pb_hls_lword *x0,pb_hls_lword *x1,pb_hls_lword *x2,pb_hls_lword *x3,pb_hls_u32 lane_count,
    pb_hls_u64 &rb,pb_hls_u64 &wb,pb_hls_u32 &status)
{
    status=PB_HLS_OK;rb=wb=0U;
    if(c.kind!=PB_LU_SHARED_GETRF&&c.kind!=PB_LU_SHARED_TSTRF){status=PB_HLS_BAD_SIZE;return;}
    if(c.a_matrix>=matrices||c.l_matrix>=matrices||c.u_matrix>=matrices||
       c.a_rows>PB_HLS_MAX_N||c.a_cols>PB_HLS_MAX_N){status=PB_HLS_BAD_SIZE;return;}
    const pb_global_matrix_desc &ad=desc[c.a_matrix],&ld=desc[c.l_matrix],&ud=desc[c.u_matrix];
    if(ad.ptr_offset+ad.ptr_length>ptr_count||ad.pack_ptr_offset+ad.pack_ptr_length>pack_count||
       ad.lane_offset+ad.lane_length>lane_count||ld.ptr_offset+ld.ptr_length>ptr_count||
       ld.pack_ptr_offset+ld.pack_ptr_length>pack_count||ld.lane_offset+ld.lane_length>lane_count||
       ud.ptr_offset+ud.ptr_length>ptr_count||ud.pack_ptr_offset+ud.pack_ptr_length>pack_count||
       ud.lane_offset+ud.lane_length>lane_count){status=PB_HLS_BAD_SIZE;return;}
    pb_hls_f32 base[PB_HLS_MAX_N],d0[PB_HLS_MAX_N],d1[PB_HLS_MAX_N],d2[PB_HLS_MAX_N],d3[PB_HLS_MAX_N];
    pb_hls_u32 mark[PB_HLS_MAX_N];
    const pb_hls_u32 *ap=ptr+ad.ptr_offset,*lp=ptr+ld.ptr_offset,*up=ptr+ud.ptr_offset;
    const pb_hls_u32 *app=pack+ad.pack_ptr_offset,*lpp=pack+ld.pack_ptr_offset,*upp=pack+ud.pack_ptr_offset;
    for(pb_hls_u32 r=0U;r<c.a_rows;++r)mark[r]=0U;
    // Host-only experiment: deterministic level_ptr / col_ids computed from
    // immutable U indices. No change to the deployed matrix/command ABI.
#ifdef PB_TSTRF_LEVEL_SHADOW
    pb_hls_u32 level[PB_HLS_MAX_N]={}, cursor[PB_HLS_MAX_N+1]={}, ids[PB_HLS_MAX_N];
    if(c.kind==PB_LU_SHARED_TSTRF){
        for(pb_hls_u32 j=0;j<c.a_cols;++j){
            const unsigned len=up[j+1]-up[j];
            if(!len){status=PB_HLS_BAD_PATTERN;return;}
            for(unsigned q=0;q<len;++q){
                const unsigned k=pb_roll_shadow_row(pb_roll_shadow_get(ud,ptr,pack,x0,x1,x2,x3,j,q));
                if(q+1==len){if(k!=j){status=PB_HLS_BAD_PATTERN;return;}}
                else if(k>=j){status=PB_HLS_BAD_PATTERN;return;}
                else if(level[j]<=level[k])level[j]=level[k]+1;
            }
            ++cursor[level[j]+1];
        }
        for(unsigned j=1;j<=c.a_cols;++j)cursor[j]+=cursor[j-1];
        for(unsigned j=0;j<c.a_cols;++j)ids[cursor[level[j]]++]=j;
    }
#endif
    for(pb_hls_u32 ordinal=0U;ordinal<c.a_cols;++ordinal){
        pb_hls_u32 col=ordinal;
#ifdef PB_TSTRF_LEVEL_SHADOW
        if(c.kind==PB_LU_SHARED_TSTRF)col=ids[ordinal];
#endif
        for(pb_hls_u32 r=0U;r<c.a_rows;++r)base[r]=d0[r]=d1[r]=d2[r]=d3[r]=0.0f;
        const pb_hls_u32 annz=ap[col+1U]-ap[col];
        for(pb_hls_u32 q=0U;q<annz;++q){
            const pb_hls_lword z=pb_roll_shadow_get(ad,ptr,pack,x0,x1,x2,x3,col,q);
            const pb_hls_u32 r=pb_roll_shadow_row(z);if(r>=c.a_rows){status=PB_HLS_BAD_PATTERN;return;}
            const pb_hls_f32 v=pb_roll_shadow_value(z);base[r]=v;
            if(c.kind==PB_LU_SHARED_TSTRF)mark[r]=col+1U;
        }
        rb+=(pb_hls_u64)(app[col+1U]-app[col])*4U*sizeof(pb_hls_lword);
        if(c.kind==PB_LU_SHARED_GETRF){
            for(pb_hls_u32 k=0U;k<col;++k){
                const pb_hls_f32 ukj=pb_roll_shadow_acc(base,d0,d1,d2,d3,k);
                if(ukj<1.0e-30f&&ukj>-1.0e-30f)continue;
                const pb_hls_u32 lnnz=lp[k+1U]-lp[k];
                for(pb_hls_u32 q=0U;q<lnnz;++q){
                    const pb_hls_lword z=pb_roll_shadow_get(ld,ptr,pack,x0,x1,x2,x3,k,q);
                    const pb_hls_u32 r=pb_roll_shadow_row(z);if(r>=c.a_rows){status=PB_HLS_BAD_PATTERN;return;}
                    if(r<=k)continue;const pb_hls_f32 p=pb_roll_shadow_value(z)*ukj;
                    switch(q&3U){case 0U:d0[r]-=p;break;case 1U:d1[r]-=p;break;case 2U:d2[r]-=p;break;default:d3[r]-=p;break;}
                }
                rb+=(pb_hls_u64)(lpp[k+1U]-lpp[k])*4U*sizeof(pb_hls_lword);
            }
            /* Match the hardware phase boundary: collapse the partial
             * accumulators into the existing base RAM before solve and
             * writeback.  This preserves fp32 values while breaking the
             * combinational reduction-to-multiply path. */
            for(pb_hls_u32 r=0U;r<c.a_rows;++r)
                base[r]=pb_roll_shadow_acc(base,d0,d1,d2,d3,r);
            pb_hls_f32 pivot=base[col];
            if(pivot<=c.pivot_eps&&pivot>=-c.pivot_eps)pivot=c.pivot_eps;
            const pb_hls_f32 inv=1.0f/pivot;
            const pb_hls_u32 unnz=up[col+1U]-up[col],lnnz=lp[col+1U]-lp[col];
            for(pb_hls_u32 q=0U;q<unnz;++q){const pb_hls_u32 r=pb_roll_shadow_row(pb_roll_shadow_get(ud,ptr,pack,x0,x1,x2,x3,col,q));
                if(r>col){status=PB_HLS_BAD_PATTERN;return;}pb_roll_shadow_put(ud,pack,x0,x1,x2,x3,col,q,base[r]);}
            for(pb_hls_u32 q=0U;q<lnnz;++q){const pb_hls_u32 r=pb_roll_shadow_row(pb_roll_shadow_get(ld,ptr,pack,x0,x1,x2,x3,col,q));
                if(r<col){status=PB_HLS_BAD_PATTERN;return;}pb_roll_shadow_put(ld,pack,x0,x1,x2,x3,col,q,r==col?1.0f:base[r]*inv);}
            const pb_hls_u64 uw=(pb_hls_u64)(upp[col+1U]-upp[col])*4U*sizeof(pb_hls_lword);
            const pb_hls_u64 lw=(pb_hls_u64)(lpp[col+1U]-lpp[col])*4U*sizeof(pb_hls_lword);
            rb+=uw+lw;wb+=uw+lw;
        }else{
            const pb_hls_u32 unnz=up[col+1U]-up[col];if(unnz==0U){status=PB_HLS_BAD_PATTERN;return;}
            for(pb_hls_u32 uq=0U;uq+1U<unnz;++uq){
                const pb_hls_lword uz=pb_roll_shadow_get(ud,ptr,pack,x0,x1,x2,x3,col,uq);
                const pb_hls_u32 prev=pb_roll_shadow_row(uz);if(prev>=c.a_cols){status=PB_HLS_BAD_PATTERN;return;}
                const pb_hls_f32 factor=pb_roll_shadow_value(uz);const pb_hls_u32 pnnz=ap[prev+1U]-ap[prev];
                for(pb_hls_u32 q=0U;q<pnnz;++q){const pb_hls_lword z=pb_roll_shadow_get(ad,ptr,pack,x0,x1,x2,x3,prev,q);
                    const pb_hls_u32 r=pb_roll_shadow_row(z);if(r>=c.a_rows){status=PB_HLS_BAD_PATTERN;return;}if(mark[r]!=col+1U)continue;
                    const pb_hls_f32 p=pb_roll_shadow_value(z)*factor;
                    switch(q&3U){case 0U:d0[r]-=p;break;case 1U:d1[r]-=p;break;case 2U:d2[r]-=p;break;default:d3[r]-=p;break;}}
                rb+=(pb_hls_u64)(app[prev+1U]-app[prev])*4U*sizeof(pb_hls_lword);
            }
            for(pb_hls_u32 r=0U;r<c.a_rows;++r)
                base[r]=pb_roll_shadow_acc(base,d0,d1,d2,d3,r);
            const pb_hls_f32 diag0=pb_roll_shadow_value(pb_roll_shadow_get(ud,ptr,pack,x0,x1,x2,x3,col,unnz-1U));
            const pb_hls_f32 diag=(diag0<=c.pivot_eps&&diag0>=-c.pivot_eps)?c.pivot_eps:diag0;
            const pb_hls_f32 inv=1.0f/diag;
            for(pb_hls_u32 q=0U;q<annz;++q){const pb_hls_u32 r=pb_roll_shadow_row(pb_roll_shadow_get(ad,ptr,pack,x0,x1,x2,x3,col,q));
                pb_roll_shadow_put(ad,pack,x0,x1,x2,x3,col,q,base[r]*inv);}
            rb+=(pb_hls_u64)(upp[col+1U]-upp[col])*4U*sizeof(pb_hls_lword);
            wb+=(pb_hls_u64)(app[col+1U]-app[col])*4U*sizeof(pb_hls_lword);
        }
    }
}
#endif

static void pb_roll_csim_exact_tiles(
    const pb_global_worker_cmd &c,const pb_global_matrix_desc *desc,pb_hls_u32 matrices,
    const pb_hls_u32 *ptr,pb_hls_u32 ptr_count,const pb_hls_u32 *pack,pb_hls_u32 pack_count,
    pb_hls_lword *x0,pb_hls_lword *x1,pb_hls_lword *x2,pb_hls_lword *x3,pb_hls_u32 lane_count,
    pb_staged_slot &slot,pb_hls_u64 &rb,pb_hls_u64 &wb,pb_hls_u32 &status)
{
    status=PB_HLS_OK;rb=wb=0U;
    if(c.a_matrix>=matrices||c.l_matrix>=matrices||c.u_matrix>=matrices){status=PB_HLS_BAD_SIZE;return;}
    const pb_global_matrix_desc &ad=desc[c.a_matrix],&ld=desc[c.l_matrix],&ud=desc[c.u_matrix];
    if(ad.ptr_offset+ad.ptr_length>ptr_count||ad.pack_ptr_offset+ad.pack_ptr_length>pack_count||
       ad.lane_offset+ad.lane_length>lane_count||ld.ptr_offset+ld.ptr_length>ptr_count||
       ld.pack_ptr_offset+ld.pack_ptr_length>pack_count||ld.lane_offset+ld.lane_length>lane_count||
       ud.ptr_offset+ud.ptr_length>ptr_count||ud.pack_ptr_offset+ud.pack_ptr_length>pack_count||
       ud.lane_offset+ud.lane_length>lane_count||ad.ptr_length>PB_STAGED_PTR_CAP||
       ld.ptr_length>PB_STAGED_PTR_CAP||ld.lane_length>PB_STAGED_LANE_CAP||ud.ptr_length>PB_STAGED_PTR_CAP){status=PB_HLS_BAD_SIZE;return;}
    pb_hls_u32 full_ap[PB_STAGED_PTR_CAP],full_app[PB_STAGED_PTR_CAP];
    pb_hls_u32 full_up[PB_STAGED_PTR_CAP],full_upp[PB_STAGED_PTR_CAP];
    for(pb_hls_u32 i=0U;i<ad.ptr_length;++i)full_ap[i]=ptr[ad.ptr_offset+i];
    for(pb_hls_u32 i=0U;i<ad.pack_ptr_length;++i)full_app[i]=pack[ad.pack_ptr_offset+i];
    for(pb_hls_u32 i=0U;i<ud.ptr_length;++i)full_up[i]=ptr[ud.ptr_offset+i];
    for(pb_hls_u32 i=0U;i<ud.pack_ptr_length;++i)full_upp[i]=pack[ud.pack_ptr_offset+i];
    for(pb_hls_u32 i=0U;i<ld.ptr_length;++i)slot.l.ptr[i]=ptr[ld.ptr_offset+i];
    for(pb_hls_u32 i=0U;i<ld.pack_ptr_length;++i)slot.l.pack_ptr[i]=pack[ld.pack_ptr_offset+i];
    for(pb_hls_u32 i=0U;i<ld.lane_length;++i){const pb_hls_u32 q=ld.lane_offset+i;
        slot.l.lane0[i]=x0[q];slot.l.lane1[i]=x1[q];slot.l.lane2[i]=x2[q];slot.l.lane3[i]=x3[q];}
    rb+=(pb_hls_u64)ld.lane_length*4U*sizeof(pb_hls_lword);
    for(pb_hls_u32 cb=0U;cb<c.a_cols;cb+=PB_ROLL_TILE_COLS){
        const pb_hls_u32 ce=cb+PB_ROLL_TILE_COLS<c.a_cols?cb+PB_ROLL_TILE_COLS:c.a_cols;
        pb_hls_u32 awb=0U,awc=0U,uwb=0U,uwc=0U;
        status=pb_roll_tile_meta(full_ap,full_app,cb,ce,slot.a.ptr,slot.a.pack_ptr,awb,awc);
        if(status!=PB_HLS_OK)return;
        for(pb_hls_u32 i=0U;i<awc;++i){const pb_hls_u32 q=ad.lane_offset+awb+i;
            slot.a.lane0[i]=x0[q];slot.a.lane1[i]=x1[q];slot.a.lane2[i]=x2[q];slot.a.lane3[i]=x3[q];}
        rb+=(pb_hls_u64)awc*4U*sizeof(pb_hls_lword);
        const pb_hls_u32 tile_cols=ce-cb;
        if(c.kind==PB_LU_SHARED_SSSSM){
            status=pb_roll_tile_meta(full_up,full_upp,cb,ce,slot.u.ptr,slot.u.pack_ptr,uwb,uwc);
            if(status!=PB_HLS_OK)return;
            for(pb_hls_u32 i=0U;i<uwc;++i){const pb_hls_u32 q=ud.lane_offset+uwb+i;
                slot.u.lane0[i]=x0[q];slot.u.lane1[i]=x1[q];slot.u.lane2[i]=x2[q];slot.u.lane3[i]=x3[q];}
            rb+=(pb_hls_u64)uwc*4U*sizeof(pb_hls_lword);
            pb_hybrid_ssssm_dispatch(slot.a.ptr,slot.a.pack_ptr,slot.a.lane0,slot.a.lane1,slot.a.lane2,slot.a.lane3,
                slot.l.ptr,slot.l.pack_ptr,slot.l.lane0,slot.l.lane1,slot.l.lane2,slot.l.lane3,
                slot.u.ptr,slot.u.pack_ptr,slot.u.lane0,slot.u.lane1,slot.u.lane2,slot.u.lane3,
                c.a_rows,tile_cols,c.shared_dim,status);
        }else{
            pb_hybrid_lu_dispatch(c.kind,slot.a.ptr,slot.a.pack_ptr,slot.a.lane0,slot.a.lane1,slot.a.lane2,slot.a.lane3,
                slot.l.ptr,slot.l.pack_ptr,slot.l.lane0,slot.l.lane1,slot.l.lane2,slot.l.lane3,
                slot.u.ptr,slot.u.pack_ptr,slot.u.lane0,slot.u.lane1,slot.u.lane2,slot.u.lane3,
                c.a_rows,tile_cols,c.shared_dim,c.pivot_eps,status);
        }
        if(status!=PB_HLS_OK){
#ifndef __SYNTHESIS__
            std::printf("PB_ROLL_TILE_CSIM_KERNEL_FAIL task=%u kind=%u cols=%u:%u aw=%u uw=%u status=%u\n",
                c.task_id,c.kind,cb,ce,awc,uwc,status);
#endif
            return;
        }
        for(pb_hls_u32 i=0U;i<awc;++i){const pb_hls_u32 q=ad.lane_offset+awb+i;
            x0[q]=slot.a.lane0[i];x1[q]=slot.a.lane1[i];x2[q]=slot.a.lane2[i];x3[q]=slot.a.lane3[i];}
        wb+=(pb_hls_u64)awc*4U*sizeof(pb_hls_lword);
    }
}
#endif

static void pb_roll_csim(
    const pb_hls_u32 kind[PB_ROLL_MAX_TASKS],const pb_hls_u32 aid[PB_ROLL_MAX_TASKS],
    const pb_hls_u32 lid[PB_ROLL_MAX_TASKS],const pb_hls_u32 uid[PB_ROLL_MAX_TASKS],
    const pb_hls_u32 rows[PB_ROLL_MAX_TASKS],const pb_hls_u32 cols[PB_ROLL_MAX_TASKS],
    const pb_hls_u32 shared[PB_ROLL_MAX_TASKS],const pb_hls_f32 eps[PB_ROLL_MAX_TASKS],
    const pb_hls_u32 dep[PB_ROLL_MAX_TASKS],const pb_hls_u32 sp[PB_ROLL_MAX_TASKS+1U],
    const pb_hls_u32 si[PB_ROLL_MAX_EDGES],pb_hls_u32 tasks,pb_hls_u32 edges,
    const pb_global_matrix_desc desc[PB_ROLL_MAX_MATRICES],pb_hls_u32 matrices,
    const pb_hls_u32 *ptr,pb_hls_u32 ptr_count,const pb_hls_u32 *pack,pb_hls_u32 pack_count,
    pb_hls_lword *x0,pb_hls_lword *x1,pb_hls_lword *x2,pb_hls_lword *x3,pb_hls_u32 lane_count,
    pb_hls_u32 &issued,pb_hls_u32 &completed,pb_hls_u32 &max_inflight,
    pb_hls_u32 &max_lu,pb_hls_u32 &max_ss,pb_hls_u32 &reissued,
    pb_hls_u64 &read_bytes,pb_hls_u64 &write_bytes,pb_hls_u32 &errors,pb_hls_u32 &status)
{
    pb_hls_u32 rem[PB_ROLL_MAX_TASKS],state[PB_ROLL_MAX_TASKS];
    issued=completed=max_inflight=max_lu=max_ss=reissued=errors=0U;
    read_bytes=write_bytes=0U;status=PB_HLS_OK;
    if(!tasks||tasks>PB_ROLL_MAX_TASKS||edges>PB_ROLL_MAX_EDGES||sp[tasks]!=edges){status=PB_HLS_BAD_SIZE;++errors;return;}
    for(pb_hls_u32 t=0U;t<tasks;++t){rem[t]=dep[t];state[t]=dep[t]?PB_ROLL_BLOCKED:PB_ROLL_READY;}
    pb_staged_slot slot;
    while(completed<tasks){
        pb_hls_u32 chosen=PB_ROLL_NO_TASK;
        for(pb_hls_u32 t=0U;t<tasks;++t)if(chosen==PB_ROLL_NO_TASK&&state[t]==PB_ROLL_READY)chosen=t;
        if(chosen==PB_ROLL_NO_TASK){status=PB_HLS_BAD_PATTERN;++errors;return;}
        const pb_hls_u32 pe=pb_roll_is_ssssm(kind[chosen])?4U:0U;
        pb_global_worker_cmd c=pb_roll_cmd(chosen,pe,kind,aid,lid,uid,rows,cols,shared,eps);
        state[chosen]=PB_ROLL_INFLIGHT;++issued;
        pb_hls_u64 rb=0U,wb=0U;pb_hls_u32 ks=PB_HLS_OK;
#if defined(PB_ROLL_REAL_TILE_ADAPTER) && !defined(PB_FAST_RTL_POOL_TILES)
#if defined(PB_ROLL_STREAMED_LU_TILES) && !defined(__SYNTHESIS__)
        if(c.kind==PB_LU_SHARED_GETRF||c.kind==PB_LU_SHARED_TSTRF)
            pb_roll_csim_streamed_getrf_tstrf(c,desc,matrices,ptr,ptr_count,pack,pack_count,
                x0,x1,x2,x3,lane_count,rb,wb,ks);
        else if(c.kind==PB_LU_SHARED_GESSM||c.kind==PB_LU_SHARED_SSSSM)
#else
        if(c.kind==PB_LU_SHARED_GESSM||c.kind==PB_LU_SHARED_SSSSM)
#endif
#if defined(PB_ROLL_PAGED_PANELS) && !defined(__SYNTHESIS__)
        {
            pb_panel_host pool={desc,{x0,x1,x2,x3}};
            const auto &a=desc[c.a_matrix], &l=desc[c.l_matrix], &u=desc[c.u_matrix];
#define PB_PANEL_ARGS c,pool,ptr+a.ptr_offset,pack+a.pack_ptr_offset,ptr+l.ptr_offset,pack+l.pack_ptr_offset,ptr+u.ptr_offset,pack+u.pack_ptr_offset,rb,wb
            ks=c.kind==PB_LU_SHARED_SSSSM?pb_roll_paged_panel_task<true>(PB_PANEL_ARGS):
                                          pb_roll_paged_panel_task<false>(PB_PANEL_ARGS);
#undef PB_PANEL_ARGS
        }
#else
            pb_roll_csim_exact_tiles(c,desc,matrices,ptr,ptr_count,pack,pack_count,
                x0,x1,x2,x3,lane_count,slot,rb,wb,ks);
#endif
        else
#endif
            pb_coherent_staged_dispatch_runtime(c,desc,matrices,PB_ROLL_MAX_MATRICES,
                ptr,ptr_count,pack,pack_count,x0,x1,x2,x3,lane_count,slot,rb,wb,ks);
        if(ks!=PB_HLS_OK){
#ifndef __SYNTHESIS__
            std::printf("PB_ROLL_TILE_CSIM_TASK_FAIL task=%u kind=%u a=%u l=%u u=%u status=%u\n",
                chosen,c.kind,c.a_matrix,c.l_matrix,c.u_matrix,ks);
#endif
            status=ks;++errors;return;
        }
        read_bytes+=rb;write_bytes+=wb;state[chosen]=PB_ROLL_COMPLETE;++completed;
        for(pb_hls_u32 e=sp[chosen];e<sp[chosen+1U];++e){const pb_hls_u32 s=si[e];
            if(s>=tasks||rem[s]==0U){status=PB_HLS_BAD_PATTERN;++errors;return;}
            if(--rem[s]==0U)state[s]=PB_ROLL_READY;}
    }
    /* Functional CSim is sequential; report the architectural worker bound,
     * while RTL latency is taken from the co-simulation report. */
    max_inflight=max_lu=1U;max_ss=0U;reissued=0U;
}

/* Keep the DATAFLOW region in a dedicated function.  In Vitis HLS 2022.2 a
 * DATAFLOW pragma placed in the top function can be folded into the top
 * control FSM when the top also contains descriptor loading and scalar output
 * ports.  That causes the scheduler to be started and awaited before the
 * workers.  This wrapper contains only the stream declarations and process
 * calls, so the scheduler/worker start protocol is generated from the FIFO
 * graph rather than from the top-level scalar ports. */
static void pb_roll_dataflow_core(
    const pb_hls_u32 task_kind[PB_ROLL_MAX_TASKS],const pb_hls_u32 task_a_matrix[PB_ROLL_MAX_TASKS],
    const pb_hls_u32 task_l_matrix[PB_ROLL_MAX_TASKS],const pb_hls_u32 task_u_matrix[PB_ROLL_MAX_TASKS],
    const pb_hls_u32 task_a_rows[PB_ROLL_MAX_TASKS],const pb_hls_u32 task_a_cols[PB_ROLL_MAX_TASKS],
    const pb_hls_u32 task_shared_dim[PB_ROLL_MAX_TASKS],const pb_hls_f32 task_pivot_eps[PB_ROLL_MAX_TASKS],
    const pb_hls_u32 dependency_count[PB_ROLL_MAX_TASKS],const pb_hls_u32 successor_ptr[PB_ROLL_MAX_TASKS+1U],
    const pb_hls_u32 successor_idx[PB_ROLL_MAX_EDGES],pb_hls_u32 task_count,pb_hls_u32 edge_count,
    const pb_global_matrix_desc desc[PB_ROLL_MAX_MATRICES],pb_hls_u32 matrix_count,
    const pb_hls_u32 *ptr_pool,pb_hls_u32 ptr_pool_count,
    const pb_hls_u32 *pack_ptr_pool,pb_hls_u32 pack_pool_count,
    pb_hls_lword *lane0_pool,pb_hls_lword *lane1_pool,pb_hls_lword *lane2_pool,
    pb_hls_lword *lane3_pool,pb_hls_u32 lane_pool_count,
    pb_hls_u32 &issued_count,pb_hls_u32 &completed_count,pb_hls_u32 &max_inflight,
    pb_hls_u32 &max_lu_inflight,pb_hls_u32 &max_ssssm_inflight,pb_hls_u32 &reissued_while_active,
    pb_hls_u64 &total_read_bytes,pb_hls_u64 &total_write_bytes,
    pb_hls_u64 &ddr_read_bytes,pb_hls_u64 &ddr_write_bytes,
    pb_hls_u64 &pool_bank_conflict_cycles,pb_hls_u32 &panel_cache_hits,
    pb_hls_u32 &panel_cache_misses,pb_hls_u32 &protocol_errors,pb_hls_u32 &status,
    pb_roll_stats_bus_t &worker_task_count,
    pb_roll_stats_bus_t &worker_active_cycles,
    pb_roll_stats_bus_t &worker_compute_cycles,
    pb_roll_stats_bus_t &worker_pool_wait_cycles,
    pb_roll_stats_bus_t &worker_commit_wait_cycles,
    pb_roll_stats_bus_t &worker_backpressure_cycles,
    pb_hls_u64 &scheduler_cycles,pb_hls_u64 &makespan_cycles)
{
    hls::stream<pb_global_worker_cmd> q0("roll_q0"),q1("roll_q1"),q2("roll_q2"),q3("roll_q3");
    hls::stream<pb_global_worker_cmd> q4("roll_q4"),q5("roll_q5"),q6("roll_q6"),q7("roll_q7");
#if defined(PB_ROLL_DONE_ARBITER)
    hls::stream<pb_roll_done> e0("roll_done_event0"),e1("roll_done_event1");
    hls::stream<pb_roll_done> e2("roll_done_event2"),e3("roll_done_event3");
    hls::stream<pb_roll_done> e4("roll_done_event4"),e5("roll_done_event5");
    hls::stream<pb_roll_done> e6("roll_done_event6"),e7("roll_done_event7");
    hls::stream<bool> a0("roll_done_ack0"),a1("roll_done_ack1");
    hls::stream<bool> a2("roll_done_ack2"),a3("roll_done_ack3");
    hls::stream<bool> a4("roll_done_ack4"),a5("roll_done_ack5");
    hls::stream<bool> a6("roll_done_ack6"),a7("roll_done_ack7");
#else
    hls::stream<pb_roll_done> d0("roll_d0"),d1("roll_d1"),d2("roll_d2"),d3("roll_d3");
    hls::stream<pb_roll_done> d4("roll_d4"),d5("roll_d5"),d6("roll_d6"),d7("roll_d7");
#endif
#if defined(PB_ROLL_BUSY_TIMER) && defined(PB_ROLL_DONE_ARBITER) && !defined(PB_ROLL_DONE_NO_ACK)
    hls::stream<pb_roll_busy_control> b0("roll_busy_control0"),b1("roll_busy_control1");
    hls::stream<pb_roll_busy_control> b2("roll_busy_control2"),b3("roll_busy_control3");
    hls::stream<pb_roll_busy_control> b4("roll_busy_control4"),b5("roll_busy_control5");
    hls::stream<pb_roll_busy_control> b6("roll_busy_control6"),b7("roll_busy_control7");
    hls::stream<pb_roll_busy_reply> z0("roll_busy_reply0"),z1("roll_busy_reply1");
    hls::stream<pb_roll_busy_reply> z2("roll_busy_reply2"),z3("roll_busy_reply3");
    hls::stream<pb_roll_busy_reply> z4("roll_busy_reply4"),z5("roll_busy_reply5");
    hls::stream<pb_roll_busy_reply> z6("roll_busy_reply6"),z7("roll_busy_reply7");
#endif
    hls::stream<pb_pool_pkt> r0("pool_req0"),r1("pool_req1"),r2("pool_req2"),r3("pool_req3");
    hls::stream<pb_pool_pkt> r4("pool_req4"),r5("pool_req5"),r6("pool_req6"),r7("pool_req7");
    hls::stream<pb_pool_pkt> s0("pool_rsp0"),s1("pool_rsp1"),s2("pool_rsp2"),s3("pool_rsp3");
    hls::stream<pb_pool_pkt> s4("pool_rsp4"),s5("pool_rsp5"),s6("pool_rsp6"),s7("pool_rsp7");
    hls::stream<pb_roll_summary> summary("roll_summary");
    hls::stream<pb_roll_pool_summary> pool_summary("roll_pool_summary");
    hls::stream<pb_roll_makespan_control> makespan_control("roll_makespan_control");
    hls::stream<pb_hls_u64> makespan_result("roll_makespan_result");
    scheduler_cycles=0U;
    makespan_cycles=0U;
#pragma HLS STREAM variable=q0 depth=PB_ROLL_FIFO_DEPTH
#pragma HLS STREAM variable=q1 depth=PB_ROLL_FIFO_DEPTH
#pragma HLS STREAM variable=q2 depth=PB_ROLL_FIFO_DEPTH
#pragma HLS STREAM variable=q3 depth=PB_ROLL_FIFO_DEPTH
#pragma HLS STREAM variable=q4 depth=PB_ROLL_FIFO_DEPTH
#pragma HLS STREAM variable=q5 depth=PB_ROLL_FIFO_DEPTH
#pragma HLS STREAM variable=q6 depth=PB_ROLL_FIFO_DEPTH
#pragma HLS STREAM variable=q7 depth=PB_ROLL_FIFO_DEPTH
#if !defined(PB_ROLL_DONE_ARBITER)
#pragma HLS STREAM variable=d0 depth=PB_ROLL_FIFO_DEPTH
#pragma HLS STREAM variable=d1 depth=PB_ROLL_FIFO_DEPTH
#pragma HLS STREAM variable=d2 depth=PB_ROLL_FIFO_DEPTH
#pragma HLS STREAM variable=d3 depth=PB_ROLL_FIFO_DEPTH
#pragma HLS STREAM variable=d4 depth=PB_ROLL_FIFO_DEPTH
#pragma HLS STREAM variable=d5 depth=PB_ROLL_FIFO_DEPTH
#pragma HLS STREAM variable=d6 depth=PB_ROLL_FIFO_DEPTH
#pragma HLS STREAM variable=d7 depth=PB_ROLL_FIFO_DEPTH
#endif
#if defined(PB_ROLL_DONE_ARBITER)
#pragma HLS STREAM variable=e0 depth=2
#pragma HLS STREAM variable=e1 depth=2
#pragma HLS STREAM variable=e2 depth=2
#pragma HLS STREAM variable=e3 depth=2
#pragma HLS STREAM variable=e4 depth=2
#pragma HLS STREAM variable=e5 depth=2
#pragma HLS STREAM variable=e6 depth=2
#pragma HLS STREAM variable=e7 depth=2
#pragma HLS STREAM variable=a0 depth=PB_ROLL_ACK_FIFO_DEPTH
#pragma HLS STREAM variable=a1 depth=PB_ROLL_ACK_FIFO_DEPTH
#pragma HLS STREAM variable=a2 depth=PB_ROLL_ACK_FIFO_DEPTH
#pragma HLS STREAM variable=a3 depth=PB_ROLL_ACK_FIFO_DEPTH
#pragma HLS STREAM variable=a4 depth=PB_ROLL_ACK_FIFO_DEPTH
#pragma HLS STREAM variable=a5 depth=PB_ROLL_ACK_FIFO_DEPTH
#pragma HLS STREAM variable=a6 depth=PB_ROLL_ACK_FIFO_DEPTH
#pragma HLS STREAM variable=a7 depth=PB_ROLL_ACK_FIFO_DEPTH
#endif
#if defined(PB_ROLL_BUSY_TIMER) && defined(PB_ROLL_DONE_ARBITER) && !defined(PB_ROLL_DONE_NO_ACK)
#pragma HLS STREAM variable=b0 depth=2
#pragma HLS STREAM variable=b1 depth=2
#pragma HLS STREAM variable=b2 depth=2
#pragma HLS STREAM variable=b3 depth=2
#pragma HLS STREAM variable=b4 depth=2
#pragma HLS STREAM variable=b5 depth=2
#pragma HLS STREAM variable=b6 depth=2
#pragma HLS STREAM variable=b7 depth=2
#pragma HLS STREAM variable=z0 depth=2
#pragma HLS STREAM variable=z1 depth=2
#pragma HLS STREAM variable=z2 depth=2
#pragma HLS STREAM variable=z3 depth=2
#pragma HLS STREAM variable=z4 depth=2
#pragma HLS STREAM variable=z5 depth=2
#pragma HLS STREAM variable=z6 depth=2
#pragma HLS STREAM variable=z7 depth=2
#endif
#if defined(PB_ROLL_CONTROL_FIFO_LUTRAM)
    /* q/d carry only a handful of commands/completions (depth 8).  The
     * default mapper consumed 280 BRAM18s for these sixteen shallow queues;
     * LUTRAM is both smaller and faster for this control traffic. */
#pragma HLS BIND_STORAGE variable=q0 type=fifo impl=lutram
#pragma HLS BIND_STORAGE variable=q1 type=fifo impl=lutram
#pragma HLS BIND_STORAGE variable=q2 type=fifo impl=lutram
#pragma HLS BIND_STORAGE variable=q3 type=fifo impl=lutram
#pragma HLS BIND_STORAGE variable=q4 type=fifo impl=lutram
#pragma HLS BIND_STORAGE variable=q5 type=fifo impl=lutram
#pragma HLS BIND_STORAGE variable=q6 type=fifo impl=lutram
#pragma HLS BIND_STORAGE variable=q7 type=fifo impl=lutram
#if !defined(PB_ROLL_DONE_ARBITER)
#pragma HLS BIND_STORAGE variable=d0 type=fifo impl=lutram
#pragma HLS BIND_STORAGE variable=d1 type=fifo impl=lutram
#pragma HLS BIND_STORAGE variable=d2 type=fifo impl=lutram
#pragma HLS BIND_STORAGE variable=d3 type=fifo impl=lutram
#pragma HLS BIND_STORAGE variable=d4 type=fifo impl=lutram
#pragma HLS BIND_STORAGE variable=d5 type=fifo impl=lutram
#pragma HLS BIND_STORAGE variable=d6 type=fifo impl=lutram
#pragma HLS BIND_STORAGE variable=d7 type=fifo impl=lutram
#endif
#endif
#pragma HLS STREAM variable=r0 depth=PB_ROLL_POOL_REQ_FIFO_DEPTH
#pragma HLS STREAM variable=r1 depth=PB_ROLL_POOL_REQ_FIFO_DEPTH
#pragma HLS STREAM variable=r2 depth=PB_ROLL_POOL_REQ_FIFO_DEPTH
#pragma HLS STREAM variable=r3 depth=PB_ROLL_POOL_REQ_FIFO_DEPTH
#pragma HLS STREAM variable=r4 depth=PB_ROLL_POOL_REQ_FIFO_DEPTH
#pragma HLS STREAM variable=r5 depth=PB_ROLL_POOL_REQ_FIFO_DEPTH
#pragma HLS STREAM variable=r6 depth=PB_ROLL_POOL_REQ_FIFO_DEPTH
#pragma HLS STREAM variable=r7 depth=PB_ROLL_POOL_REQ_FIFO_DEPTH
#pragma HLS STREAM variable=s0 depth=PB_ROLL_POOL_RSP_FIFO_DEPTH
#pragma HLS STREAM variable=s1 depth=PB_ROLL_POOL_RSP_FIFO_DEPTH
#pragma HLS STREAM variable=s2 depth=PB_ROLL_POOL_RSP_FIFO_DEPTH
#pragma HLS STREAM variable=s3 depth=PB_ROLL_POOL_RSP_FIFO_DEPTH
#pragma HLS STREAM variable=s4 depth=PB_ROLL_POOL_RSP_FIFO_DEPTH
#pragma HLS STREAM variable=s5 depth=PB_ROLL_POOL_RSP_FIFO_DEPTH
#pragma HLS STREAM variable=s6 depth=PB_ROLL_POOL_RSP_FIFO_DEPTH
#pragma HLS STREAM variable=s7 depth=PB_ROLL_POOL_RSP_FIFO_DEPTH
#if defined(PB_ROLL_POOL_REQ_FIFO_BRAM) || defined(PB_ROLL_POOL_FIFO_BRAM)
    /* pb_pool_pkt is wide (four packed lane words plus metadata).  Sixteen
     * depth-64 LUTRAM FIFOs consumed a disproportionate amount of LUT and
     * also lengthened the valid/ready path.  BRAM is the appropriate
     * implementation for these shallow-but-wide transport queues. */
#pragma HLS BIND_STORAGE variable=r0 type=fifo impl=bram
#pragma HLS BIND_STORAGE variable=r1 type=fifo impl=bram
#pragma HLS BIND_STORAGE variable=r2 type=fifo impl=bram
#pragma HLS BIND_STORAGE variable=r3 type=fifo impl=bram
#pragma HLS BIND_STORAGE variable=r4 type=fifo impl=bram
#pragma HLS BIND_STORAGE variable=r5 type=fifo impl=bram
#pragma HLS BIND_STORAGE variable=r6 type=fifo impl=bram
#pragma HLS BIND_STORAGE variable=r7 type=fifo impl=bram
#else
#pragma HLS BIND_STORAGE variable=r0 type=fifo impl=lutram
#pragma HLS BIND_STORAGE variable=r1 type=fifo impl=lutram
#pragma HLS BIND_STORAGE variable=r2 type=fifo impl=lutram
#pragma HLS BIND_STORAGE variable=r3 type=fifo impl=lutram
#pragma HLS BIND_STORAGE variable=r4 type=fifo impl=lutram
#pragma HLS BIND_STORAGE variable=r5 type=fifo impl=lutram
#pragma HLS BIND_STORAGE variable=r6 type=fifo impl=lutram
#pragma HLS BIND_STORAGE variable=r7 type=fifo impl=lutram
#endif
#if defined(PB_ROLL_POOL_RSP_FIFO_BRAM) || defined(PB_ROLL_POOL_FIFO_BRAM)
#pragma HLS BIND_STORAGE variable=s0 type=fifo impl=bram
#pragma HLS BIND_STORAGE variable=s1 type=fifo impl=bram
#pragma HLS BIND_STORAGE variable=s2 type=fifo impl=bram
#pragma HLS BIND_STORAGE variable=s3 type=fifo impl=bram
#pragma HLS BIND_STORAGE variable=s4 type=fifo impl=bram
#pragma HLS BIND_STORAGE variable=s5 type=fifo impl=bram
#pragma HLS BIND_STORAGE variable=s6 type=fifo impl=bram
#pragma HLS BIND_STORAGE variable=s7 type=fifo impl=bram
#else
#pragma HLS BIND_STORAGE variable=s0 type=fifo impl=lutram
#pragma HLS BIND_STORAGE variable=s1 type=fifo impl=lutram
#pragma HLS BIND_STORAGE variable=s2 type=fifo impl=lutram
#pragma HLS BIND_STORAGE variable=s3 type=fifo impl=lutram
#pragma HLS BIND_STORAGE variable=s4 type=fifo impl=lutram
#pragma HLS BIND_STORAGE variable=s5 type=fifo impl=lutram
#pragma HLS BIND_STORAGE variable=s6 type=fifo impl=lutram
#pragma HLS BIND_STORAGE variable=s7 type=fifo impl=lutram
#endif
#pragma HLS STREAM variable=summary depth=2
#pragma HLS STREAM variable=pool_summary depth=2
#pragma HLS STREAM variable=makespan_control depth=2
#pragma HLS STREAM variable=makespan_result depth=2
#pragma HLS DATAFLOW disable_start_propagation
    pb_roll_scheduler(task_kind,task_a_matrix,task_l_matrix,task_u_matrix,task_a_rows,task_a_cols,
        task_shared_dim,task_pivot_eps,dependency_count,successor_ptr,successor_idx,task_count,edge_count,
        desc,matrix_count,
#if defined(PB_ROLL_DONE_ARBITER)
        q0,q1,q2,q3,q4,q5,q6,q7,
        e0,e1,e2,e3,e4,e5,e6,e7,
        a0,a1,a2,a3,a4,a5,a6,a7,
#else
        q0,q1,q2,q3,q4,q5,q6,q7,d0,d1,d2,d3,d4,d5,d6,d7,
#endif
#if defined(PB_ROLL_DONE_ARBITER)
        summary,makespan_control,scheduler_cycles);
#else
        summary,makespan_control,scheduler_cycles);
#endif
    pb_roll_makespan_timer(makespan_control,makespan_result);
    pb_pool_server(desc,matrix_count,ptr_pool,ptr_pool_count,pack_ptr_pool,pack_pool_count,
        lane0_pool,lane1_pool,lane2_pool,lane3_pool,lane_pool_count,
        r0,r1,r2,r3,r4,r5,r6,r7,s0,s1,s2,s3,s4,s5,s6,s7,pool_summary);
#if defined(PB_ROLL_DONE_ARBITER)
#if defined(PB_ROLL_DONE_NO_ACK)
    pb_roll_worker<0>(q0,e0,r0,s0);
    pb_roll_worker<1>(q1,e1,r1,s1);
    pb_roll_worker<2>(q2,e2,r2,s2);
    pb_roll_worker<3>(q3,e3,r3,s3);
    pb_roll_worker<4>(q4,e4,r4,s4);
    pb_roll_worker<5>(q5,e5,r5,s5);
    pb_roll_worker<6>(q6,e6,r6,s6);
    pb_roll_worker<7>(q7,e7,r7,s7);
#else
#if defined(PB_ROLL_BUSY_TIMER)
    pb_roll_busy_timer<0>(b0,z0);
    pb_roll_busy_timer<1>(b1,z1);
    pb_roll_busy_timer<2>(b2,z2);
    pb_roll_busy_timer<3>(b3,z3);
    pb_roll_busy_timer<4>(b4,z4);
    pb_roll_busy_timer<5>(b5,z5);
    pb_roll_busy_timer<6>(b6,z6);
    pb_roll_busy_timer<7>(b7,z7);
    pb_roll_worker<0>(q0,e0,a0,b0,z0,r0,s0);
    pb_roll_worker<1>(q1,e1,a1,b1,z1,r1,s1);
    pb_roll_worker<2>(q2,e2,a2,b2,z2,r2,s2);
    pb_roll_worker<3>(q3,e3,a3,b3,z3,r3,s3);
    pb_roll_worker<4>(q4,e4,a4,b4,z4,r4,s4);
    pb_roll_worker<5>(q5,e5,a5,b5,z5,r5,s5);
    pb_roll_worker<6>(q6,e6,a6,b6,z6,r6,s6);
    pb_roll_worker<7>(q7,e7,a7,b7,z7,r7,s7);
#else
    pb_roll_worker<0>(q0,e0,a0,r0,s0);
    pb_roll_worker<1>(q1,e1,a1,r1,s1);
    pb_roll_worker<2>(q2,e2,a2,r2,s2);
    pb_roll_worker<3>(q3,e3,a3,r3,s3);
    pb_roll_worker<4>(q4,e4,a4,r4,s4);
    pb_roll_worker<5>(q5,e5,a5,r5,s5);
    pb_roll_worker<6>(q6,e6,a6,r6,s6);
    pb_roll_worker<7>(q7,e7,a7,r7,s7);
#endif
#endif
#else
    pb_roll_worker<0>(q0,d0,r0,s0);
    pb_roll_worker<1>(q1,d1,r1,s1);
    pb_roll_worker<2>(q2,d2,r2,s2);
    pb_roll_worker<3>(q3,d3,r3,s3);
    pb_roll_worker<4>(q4,d4,r4,s4);
    pb_roll_worker<5>(q5,d5,r5,s5);
    pb_roll_worker<6>(q6,d6,r6,s6);
    pb_roll_worker<7>(q7,d7,r7,s7);
#endif
    pb_roll_finish(summary,pool_summary,makespan_result,issued_count,completed_count,max_inflight,max_lu_inflight,
        max_ssssm_inflight,reissued_while_active,total_read_bytes,total_write_bytes,
        ddr_read_bytes,ddr_write_bytes,pool_bank_conflict_cycles,panel_cache_hits,panel_cache_misses,
        scheduler_cycles,makespan_cycles,
        protocol_errors,status,worker_task_count,worker_active_cycles,worker_compute_cycles,
        worker_pool_wait_cycles,worker_commit_wait_cycles,worker_backpressure_cycles);
}

/* AXI pool preload is deliberately outside the DATAFLOW region.  Keeping
 * m_axi reads in pb_pool_server made the 512-task scheduler sensitive to
 * start-propagation and AXI response back-pressure; the 64-task build hid
 * that race.  The server still owns the shared pool protocol, but consumes
 * this on-chip cached view, then the wrapper writes the committed lane pool
 * back to DDR after all workers have stopped. */
static void pb_roll_dataflow(
    const pb_hls_u32 task_kind[PB_ROLL_MAX_TASKS],const pb_hls_u32 task_a_matrix[PB_ROLL_MAX_TASKS],
    const pb_hls_u32 task_l_matrix[PB_ROLL_MAX_TASKS],const pb_hls_u32 task_u_matrix[PB_ROLL_MAX_TASKS],
    const pb_hls_u32 task_a_rows[PB_ROLL_MAX_TASKS],const pb_hls_u32 task_a_cols[PB_ROLL_MAX_TASKS],
    const pb_hls_u32 task_shared_dim[PB_ROLL_MAX_TASKS],const pb_hls_f32 task_pivot_eps[PB_ROLL_MAX_TASKS],
    const pb_hls_u32 dependency_count[PB_ROLL_MAX_TASKS],const pb_hls_u32 successor_ptr[PB_ROLL_MAX_TASKS+1U],
    const pb_hls_u32 successor_idx[PB_ROLL_MAX_EDGES],pb_hls_u32 task_count,pb_hls_u32 edge_count,
    const pb_global_matrix_desc desc[PB_ROLL_MAX_MATRICES],pb_hls_u32 matrix_count,
    const pb_hls_u32 *ptr_pool,pb_hls_u32 ptr_pool_count,
    const pb_hls_u32 *pack_ptr_pool,pb_hls_u32 pack_pool_count,
    pb_hls_lword *lane0_pool,pb_hls_lword *lane1_pool,pb_hls_lword *lane2_pool,
    pb_hls_lword *lane3_pool,pb_hls_u32 lane_pool_count,
    pb_hls_u32 &issued_count,pb_hls_u32 &completed_count,pb_hls_u32 &max_inflight,
    pb_hls_u32 &max_lu_inflight,pb_hls_u32 &max_ssssm_inflight,pb_hls_u32 &reissued_while_active,
    pb_hls_u64 &total_read_bytes,pb_hls_u64 &total_write_bytes,
    pb_hls_u64 &ddr_read_bytes,pb_hls_u64 &ddr_write_bytes,
    pb_hls_u64 &pool_bank_conflict_cycles,pb_hls_u32 &panel_cache_hits,
    pb_hls_u32 &panel_cache_misses,pb_hls_u32 &protocol_errors,pb_hls_u32 &status,
    pb_roll_stats_bus_t &worker_task_count,
    pb_roll_stats_bus_t &worker_active_cycles,
    pb_roll_stats_bus_t &worker_compute_cycles,
    pb_roll_stats_bus_t &worker_pool_wait_cycles,
    pb_roll_stats_bus_t &worker_commit_wait_cycles,
    pb_roll_stats_bus_t &worker_backpressure_cycles,
    pb_hls_u64 &scheduler_cycles,pb_hls_u64 &makespan_cycles)
{
#if defined(PB_ROLL_EXTERNAL_POOL_CACHE)
    pb_hls_u32 ptr_cache[PB_ROLL_PTR_POOL_CAP],pack_cache[PB_ROLL_PACK_POOL_CAP];
    pb_hls_lword lane0_cache[PB_ROLL_LANE_POOL_CAP],lane1_cache[PB_ROLL_LANE_POOL_CAP];
    pb_hls_lword lane2_cache[PB_ROLL_LANE_POOL_CAP],lane3_cache[PB_ROLL_LANE_POOL_CAP];
#pragma HLS BIND_STORAGE variable=ptr_cache type=ram_2p impl=bram
#pragma HLS BIND_STORAGE variable=pack_cache type=ram_2p impl=bram
#pragma HLS BIND_STORAGE variable=lane0_cache type=ram_2p impl=uram
#pragma HLS BIND_STORAGE variable=lane1_cache type=ram_2p impl=uram
#pragma HLS BIND_STORAGE variable=lane2_cache type=ram_2p impl=uram
#pragma HLS BIND_STORAGE variable=lane3_cache type=ram_2p impl=uram
    for(pb_hls_u32 i=0U;i<ptr_pool_count;++i){
#pragma HLS PIPELINE II=1
        ptr_cache[i]=ptr_pool[i];
    }
    for(pb_hls_u32 i=0U;i<pack_pool_count;++i){
#pragma HLS PIPELINE II=1
        pack_cache[i]=pack_ptr_pool[i];
    }
    for(pb_hls_u32 i=0U;i<lane_pool_count;++i){
#pragma HLS PIPELINE II=1
        lane0_cache[i]=lane0_pool[i];lane1_cache[i]=lane1_pool[i];
        lane2_cache[i]=lane2_pool[i];lane3_cache[i]=lane3_pool[i];
    }
    pb_roll_dataflow_core(task_kind,task_a_matrix,task_l_matrix,task_u_matrix,task_a_rows,task_a_cols,
        task_shared_dim,task_pivot_eps,dependency_count,successor_ptr,successor_idx,task_count,edge_count,
        desc,matrix_count,ptr_cache,ptr_pool_count,pack_cache,pack_pool_count,
        lane0_cache,lane1_cache,lane2_cache,lane3_cache,lane_pool_count,
        issued_count,completed_count,max_inflight,max_lu_inflight,max_ssssm_inflight,
        reissued_while_active,total_read_bytes,total_write_bytes,ddr_read_bytes,ddr_write_bytes,
        pool_bank_conflict_cycles,panel_cache_hits,panel_cache_misses,protocol_errors,status,
        worker_task_count,worker_active_cycles,worker_compute_cycles,worker_pool_wait_cycles,
        worker_commit_wait_cycles,worker_backpressure_cycles,scheduler_cycles,makespan_cycles);
    for(pb_hls_u32 i=0U;i<lane_pool_count;++i){
#pragma HLS PIPELINE II=1
        lane0_pool[i]=lane0_cache[i];lane1_pool[i]=lane1_cache[i];
        lane2_pool[i]=lane2_cache[i];lane3_pool[i]=lane3_cache[i];
    }
#else
    pb_roll_dataflow_core(task_kind,task_a_matrix,task_l_matrix,task_u_matrix,task_a_rows,task_a_cols,
        task_shared_dim,task_pivot_eps,dependency_count,successor_ptr,successor_idx,task_count,edge_count,
        desc,matrix_count,ptr_pool,ptr_pool_count,pack_ptr_pool,pack_pool_count,
        lane0_pool,lane1_pool,lane2_pool,lane3_pool,lane_pool_count,
        issued_count,completed_count,max_inflight,max_lu_inflight,max_ssssm_inflight,
        reissued_while_active,total_read_bytes,total_write_bytes,ddr_read_bytes,ddr_write_bytes,
        pool_bank_conflict_cycles,panel_cache_hits,panel_cache_misses,protocol_errors,status,
        worker_task_count,worker_active_cycles,worker_compute_cycles,worker_pool_wait_cycles,
        worker_commit_wait_cycles,worker_backpressure_cycles,scheduler_cycles,makespan_cycles);
#endif
}

extern "C" void pb_hybrid_parallel4x4_rolling(
    const pb_hls_u32 task_kind[PB_ROLL_MAX_TASKS],const pb_hls_u32 task_a_matrix[PB_ROLL_MAX_TASKS],
    const pb_hls_u32 task_l_matrix[PB_ROLL_MAX_TASKS],const pb_hls_u32 task_u_matrix[PB_ROLL_MAX_TASKS],
    const pb_hls_u32 task_a_rows[PB_ROLL_MAX_TASKS],const pb_hls_u32 task_a_cols[PB_ROLL_MAX_TASKS],
    const pb_hls_u32 task_shared_dim[PB_ROLL_MAX_TASKS],const pb_hls_f32 task_pivot_eps[PB_ROLL_MAX_TASKS],
    const pb_hls_u32 dependency_count[PB_ROLL_MAX_TASKS],const pb_hls_u32 successor_ptr[PB_ROLL_MAX_TASKS+1U],
    const pb_hls_u32 successor_idx[PB_ROLL_MAX_EDGES],pb_hls_u32 task_count,pb_hls_u32 edge_count,
    const pb_hls_u32 matrix_desc_words[PB_ROLL_MAX_MATRICES*PB_GLOBAL_DESC_WORDS],pb_hls_u32 matrix_count,
    const pb_hls_u32 ptr_pool[PB_ROLL_PTR_POOL_CAP],pb_hls_u32 ptr_pool_count,
    const pb_hls_u32 pack_ptr_pool[PB_ROLL_PACK_POOL_CAP],pb_hls_u32 pack_pool_count,
    pb_hls_lword lane0_pool[PB_ROLL_LANE_POOL_CAP],pb_hls_lword lane1_pool[PB_ROLL_LANE_POOL_CAP],
    pb_hls_lword lane2_pool[PB_ROLL_LANE_POOL_CAP],pb_hls_lword lane3_pool[PB_ROLL_LANE_POOL_CAP],pb_hls_u32 lane_pool_count,
    pb_hls_u32 &issued_count,pb_hls_u32 &completed_count,pb_hls_u32 &max_inflight,
    pb_hls_u32 &max_lu_inflight,pb_hls_u32 &max_ssssm_inflight,pb_hls_u32 &reissued_while_active,
    pb_hls_u64 &total_read_bytes,pb_hls_u64 &total_write_bytes,
    pb_hls_u64 &ddr_read_bytes,pb_hls_u64 &ddr_write_bytes,
    pb_hls_u64 &pool_bank_conflict_cycles,pb_hls_u32 &panel_cache_hits,
    pb_hls_u32 &panel_cache_misses,pb_hls_u32 &protocol_errors,pb_hls_u32 &status,
    pb_roll_stats_bus_t &worker_task_count,
    pb_roll_stats_bus_t &worker_active_cycles,
    pb_roll_stats_bus_t &worker_compute_cycles,
    pb_roll_stats_bus_t &worker_pool_wait_cycles,
    pb_roll_stats_bus_t &worker_commit_wait_cycles,
    pb_roll_stats_bus_t &worker_backpressure_cycles,
    pb_hls_u64 &scheduler_cycles,pb_hls_u64 &makespan_cycles)
{
#pragma HLS INTERFACE m_axi port=task_kind offset=slave bundle=dag depth=PB_ROLL_MAX_TASKS
#pragma HLS INTERFACE m_axi port=task_a_matrix offset=slave bundle=dag depth=PB_ROLL_MAX_TASKS
#pragma HLS INTERFACE m_axi port=task_l_matrix offset=slave bundle=dag depth=PB_ROLL_MAX_TASKS
#pragma HLS INTERFACE m_axi port=task_u_matrix offset=slave bundle=dag depth=PB_ROLL_MAX_TASKS
#pragma HLS INTERFACE m_axi port=task_a_rows offset=slave bundle=dag depth=PB_ROLL_MAX_TASKS
#pragma HLS INTERFACE m_axi port=task_a_cols offset=slave bundle=dag depth=PB_ROLL_MAX_TASKS
#pragma HLS INTERFACE m_axi port=task_shared_dim offset=slave bundle=dag depth=PB_ROLL_MAX_TASKS
#pragma HLS INTERFACE m_axi port=task_pivot_eps offset=slave bundle=dag depth=PB_ROLL_MAX_TASKS
#pragma HLS INTERFACE m_axi port=dependency_count offset=slave bundle=dag depth=PB_ROLL_MAX_TASKS
#pragma HLS INTERFACE m_axi port=successor_ptr offset=slave bundle=dag depth=PB_ROLL_MAX_TASKS+1
#pragma HLS INTERFACE m_axi port=successor_idx offset=slave bundle=dag depth=PB_ROLL_MAX_EDGES
#pragma HLS INTERFACE m_axi port=matrix_desc_words offset=slave bundle=desc depth=PB_ROLL_MAX_MATRICES*PB_GLOBAL_DESC_WORDS
#pragma HLS INTERFACE m_axi port=ptr_pool offset=slave bundle=meta depth=PB_ROLL_PTR_POOL_CAP
#pragma HLS INTERFACE m_axi port=pack_ptr_pool offset=slave bundle=meta depth=PB_ROLL_PACK_POOL_CAP
#pragma HLS INTERFACE m_axi port=lane0_pool offset=slave bundle=lane0 depth=PB_ROLL_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=lane1_pool offset=slave bundle=lane1 depth=PB_ROLL_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=lane2_pool offset=slave bundle=lane2 depth=PB_ROLL_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=lane3_pool offset=slave bundle=lane3 depth=PB_ROLL_LANE_POOL_CAP
#pragma HLS INTERFACE s_axilite port=task_count bundle=control
#pragma HLS INTERFACE s_axilite port=edge_count bundle=control
#pragma HLS INTERFACE s_axilite port=matrix_count bundle=control
#pragma HLS INTERFACE s_axilite port=ptr_pool_count bundle=control
#pragma HLS INTERFACE s_axilite port=pack_pool_count bundle=control
#pragma HLS INTERFACE s_axilite port=lane_pool_count bundle=control
#pragma HLS INTERFACE s_axilite port=issued_count bundle=control
#pragma HLS INTERFACE s_axilite port=completed_count bundle=control
#pragma HLS INTERFACE s_axilite port=max_inflight bundle=control
#pragma HLS INTERFACE s_axilite port=max_lu_inflight bundle=control
#pragma HLS INTERFACE s_axilite port=max_ssssm_inflight bundle=control
#pragma HLS INTERFACE s_axilite port=reissued_while_active bundle=control
#pragma HLS INTERFACE s_axilite port=total_read_bytes bundle=control
#pragma HLS INTERFACE s_axilite port=total_write_bytes bundle=control
#pragma HLS INTERFACE s_axilite port=ddr_read_bytes bundle=control
#pragma HLS INTERFACE s_axilite port=ddr_write_bytes bundle=control
#pragma HLS INTERFACE s_axilite port=pool_bank_conflict_cycles bundle=control
#pragma HLS INTERFACE s_axilite port=panel_cache_hits bundle=control
#pragma HLS INTERFACE s_axilite port=panel_cache_misses bundle=control
#pragma HLS INTERFACE s_axilite port=protocol_errors bundle=control
#pragma HLS INTERFACE s_axilite port=status bundle=control
#pragma HLS INTERFACE ap_vld port=worker_task_count
#pragma HLS INTERFACE ap_vld port=worker_active_cycles
#pragma HLS INTERFACE ap_vld port=worker_compute_cycles
#pragma HLS INTERFACE ap_vld port=worker_pool_wait_cycles
#pragma HLS INTERFACE ap_vld port=worker_commit_wait_cycles
#pragma HLS INTERFACE ap_vld port=worker_backpressure_cycles
#pragma HLS INTERFACE s_axilite port=makespan_cycles bundle=control
#pragma HLS INTERFACE s_axilite port=return bundle=control
    pb_global_matrix_desc desc[PB_ROLL_MAX_MATRICES];
#pragma HLS BIND_STORAGE variable=desc type=ram_2p impl=bram
    issued_count=completed_count=max_inflight=max_lu_inflight=max_ssssm_inflight=0U;
    reissued_while_active=protocol_errors=0U;total_read_bytes=total_write_bytes=0U;
    ddr_read_bytes=ddr_write_bytes=pool_bank_conflict_cycles=0U;
    panel_cache_hits=panel_cache_misses=0U;status=PB_HLS_OK;
    worker_task_count=0;worker_active_cycles=0;worker_compute_cycles=0;
    worker_pool_wait_cycles=0;worker_commit_wait_cycles=0;worker_backpressure_cycles=0;
    scheduler_cycles=0U;makespan_cycles=0U;
    if(matrix_count==0U||matrix_count>PB_ROLL_MAX_MATRICES||
       ptr_pool_count>PB_ROLL_PTR_POOL_CAP||pack_pool_count>PB_ROLL_PACK_POOL_CAP||
       lane_pool_count>PB_ROLL_LANE_POOL_CAP){status=PB_HLS_BAD_SIZE;protocol_errors=1U;return;}
    for(pb_hls_u32 i=0U;i<matrix_count;++i){
#pragma HLS PIPELINE II=1
        desc[i]=pb_roll_load_desc(matrix_desc_words,i);
    }
#ifndef __SYNTHESIS__
    pb_roll_csim(task_kind,task_a_matrix,task_l_matrix,task_u_matrix,task_a_rows,task_a_cols,
        task_shared_dim,task_pivot_eps,dependency_count,successor_ptr,successor_idx,task_count,edge_count,
        desc,matrix_count,ptr_pool,ptr_pool_count,pack_ptr_pool,pack_pool_count,lane0_pool,lane1_pool,
        lane2_pool,lane3_pool,lane_pool_count,issued_count,completed_count,max_inflight,max_lu_inflight,
        max_ssssm_inflight,reissued_while_active,total_read_bytes,total_write_bytes,protocol_errors,status);
    /* The sequential C reference does not model cycle-accurate bank
     * contention.  Preserve useful byte totals while leaving the cache and
     * contention counters explicitly zero. */
    ddr_read_bytes=total_read_bytes;ddr_write_bytes=total_write_bytes;
#else
    pb_roll_dataflow(task_kind,task_a_matrix,task_l_matrix,task_u_matrix,task_a_rows,task_a_cols,
        task_shared_dim,task_pivot_eps,dependency_count,successor_ptr,successor_idx,task_count,edge_count,
        desc,matrix_count,ptr_pool,ptr_pool_count,pack_ptr_pool,pack_pool_count,
        lane0_pool,lane1_pool,lane2_pool,lane3_pool,lane_pool_count,
        issued_count,completed_count,max_inflight,max_lu_inflight,max_ssssm_inflight,
        reissued_while_active,total_read_bytes,total_write_bytes,ddr_read_bytes,ddr_write_bytes,
        pool_bank_conflict_cycles,panel_cache_hits,panel_cache_misses,protocol_errors,status,
        worker_task_count,worker_active_cycles,worker_compute_cycles,worker_pool_wait_cycles,
        worker_commit_wait_cycles,worker_backpressure_cycles,scheduler_cycles,makespan_cycles);
#endif
}

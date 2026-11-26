#include "hybrid_global_banked_scheduler.h"
#include "hybrid_worker_pool.h"
#include <hls_stream.h>

#define PB_BANK_FIFO_DEPTH 8U
/* A scheduler iteration is only one polling step; it is not one arithmetic
 * kernel cycle.  The old 16384 bound was reached while a real GETRF worker
 * was still executing, so the scheduler reported a false deadlock before the
 * worker could emit its done event.  Keep a large synthesizable watchdog for
 * the prototype; a future production version should replace it with a
 * descriptor-derived deadline. */
#define PB_BANK_MAX_CYCLES 1000000000U
#define PB_BANK_NO_TASK 0xffffffffU

static bool pb_banked_valid_desc(const pb_global_matrix_desc &d,
                                 pb_hls_u32 matrix_count,
                                 pb_hls_u32 id)
{
    return id < matrix_count && d.rows != 0U && d.cols != 0U &&
           d.ptr_length >= d.cols + 1U &&
           d.pack_ptr_length >= d.cols + 1U &&
           d.lane_length >= d.packed_words;
}

static void pb_banked_dispatch(
    const pb_global_worker_cmd &cmd,
    const pb_global_matrix_desc desc[PB_GLOBAL_MAX_MATRICES],
    pb_hls_u32 matrix_count,
    const pb_hls_u32 *a_ptr, const pb_hls_u32 *a_pack,
    pb_hls_lword *a0, pb_hls_lword *a1, pb_hls_lword *a2, pb_hls_lword *a3,
    const pb_hls_u32 *l_ptr, const pb_hls_u32 *l_pack,
    pb_hls_lword *l0, pb_hls_lword *l1, pb_hls_lword *l2, pb_hls_lword *l3,
    const pb_hls_u32 *u_ptr, const pb_hls_u32 *u_pack,
    pb_hls_lword *u0, pb_hls_lword *u1, pb_hls_lword *u2, pb_hls_lword *u3,
    pb_hls_u32 &status)
{
#pragma HLS INLINE off
    status = PB_HLS_OK;
    if (!pb_banked_valid_desc(desc[cmd.a_matrix],matrix_count,cmd.a_matrix) ||
        !pb_banked_valid_desc(desc[cmd.l_matrix],matrix_count,cmd.l_matrix) ||
        !pb_banked_valid_desc(desc[cmd.u_matrix],matrix_count,cmd.u_matrix)) {
        status = PB_HLS_BAD_SIZE;
        return;
    }
    const pb_global_matrix_desc &a=desc[cmd.a_matrix];
    const pb_global_matrix_desc &l=desc[cmd.l_matrix];
    const pb_global_matrix_desc &u=desc[cmd.u_matrix];
    if (a.ptr_offset+a.ptr_length>PB_GLOBAL_PTR_POOL_CAP ||
        a.pack_ptr_offset+a.pack_ptr_length>PB_GLOBAL_PACK_POOL_CAP ||
        a.lane_offset+a.lane_length>PB_GLOBAL_LANE_POOL_CAP ||
        l.ptr_offset+l.ptr_length>PB_GLOBAL_PTR_POOL_CAP ||
        l.pack_ptr_offset+l.pack_ptr_length>PB_GLOBAL_PACK_POOL_CAP ||
        l.lane_offset+l.lane_length>PB_GLOBAL_LANE_POOL_CAP ||
        u.ptr_offset+u.ptr_length>PB_GLOBAL_PTR_POOL_CAP ||
        u.pack_ptr_offset+u.pack_ptr_length>PB_GLOBAL_PACK_POOL_CAP ||
        u.lane_offset+u.lane_length>PB_GLOBAL_LANE_POOL_CAP) {
        status = PB_HLS_BAD_SIZE;
        return;
    }
    const pb_hls_u32 kernel_pe = cmd.kind == PB_LU_SHARED_SSSSM ?
                                 4U + cmd.pe_id : cmd.pe_id;
    pb_hybrid_worker_dispatch(
        kernel_pe,cmd.kind,
        a_ptr+a.ptr_offset,a_pack+a.pack_ptr_offset,
        a0+a.lane_offset,a1+a.lane_offset,a2+a.lane_offset,a3+a.lane_offset,
        l_ptr+l.ptr_offset,l_pack+l.pack_ptr_offset,
        l0+l.lane_offset,l1+l.lane_offset,l2+l.lane_offset,l3+l.lane_offset,
        u_ptr+u.ptr_offset,u_pack+u.pack_ptr_offset,
        u0+u.lane_offset,u1+u.lane_offset,u2+u.lane_offset,u3+u.lane_offset,
        cmd.a_rows,cmd.a_cols,cmd.shared_dim,cmd.pivot_eps,status);
}

static pb_hls_u64 pb_banked_work(const pb_global_worker_cmd &cmd)
{
    const pb_hls_u64 m=cmd.a_rows,n=cmd.a_cols,k=cmd.shared_dim;
    if (cmd.kind==PB_LU_SHARED_GETRF) return m*m*m+1U;
    if (cmd.kind==PB_LU_SHARED_GESSM || cmd.kind==PB_LU_SHARED_TSTRF)
        return m*n*k+1U;
    return 2U*m*n*k+1U;
}

template <typename T>
static void pb_banked_done_error(const pb_global_worker_cmd &cmd,
                                 pb_hls_u32 status,
                                 hls::stream<pb_hybrid_worker_done> &out)
{
    pb_hybrid_worker_done d={}; d.task_id=cmd.task_id; d.pe_id=cmd.pe_id;
    d.kind=cmd.kind; d.status=status; d.cycles=0U; out.write(d);
}

static void pb_banked_worker(
    hls::stream<pb_global_worker_cmd> &in,
    hls::stream<pb_hybrid_worker_done> &out,
    pb_hls_u32 bank,
    const pb_global_matrix_desc desc[PB_GLOBAL_MAX_MATRICES],
    pb_hls_u32 matrix_count,
    const pb_hls_u32 *a_ptr,const pb_hls_u32 *a_pack,
    pb_hls_lword *a0,pb_hls_lword *a1,pb_hls_lword *a2,pb_hls_lword *a3,
    const pb_hls_u32 *l_ptr,const pb_hls_u32 *l_pack,
    pb_hls_lword *l0,pb_hls_lword *l1,pb_hls_lword *l2,pb_hls_lword *l3,
    const pb_hls_u32 *u_ptr,const pb_hls_u32 *u_pack,
    pb_hls_lword *u0,pb_hls_lword *u1,pb_hls_lword *u2,pb_hls_lword *u3)
{
#pragma HLS INLINE off
    /* Explicit command -> running -> done FSM.  The old blocking read inside
     * an unbounded worker loop was legal in C simulation but could leave the
     * RTL dataflow process in an unobservable wait state.  Here the command
     * is accepted only in IDLE, the arithmetic call is executed only in RUN,
     * and exactly one completion is emitted in DONE before returning to IDLE.
     * The finite guard is only a synthesis-safe emergency escape; normal
     * completion is progress-driven by the stop marker. */
    enum worker_state_t { WORKER_IDLE=0, WORKER_RUN=1, WORKER_DONE=2 };
    worker_state_t ws=WORKER_IDLE;
    pb_global_worker_cmd cmd={};
    pb_hls_u32 status=PB_HLS_OK;
    for (pb_hls_u64 guard=0U; guard<PB_BANK_MAX_CYCLES; ++guard) {
        if (ws==WORKER_IDLE) {
            if (!in.read_nb(cmd)) continue;
            if (cmd.task_id==PB_BANK_NO_TASK) {
                pb_hybrid_worker_done stop={}; stop.task_id=PB_BANK_NO_TASK;
                stop.pe_id=bank; out.write(stop); return;
            }
            if (cmd.pe_id!=bank || cmd.kind>PB_LU_SHARED_SSSSM) {
                pb_banked_done_error<int>(cmd,PB_HLS_BAD_SIZE,out);
                ws=WORKER_IDLE; continue;
            }
            status=PB_HLS_OK;
            ws=WORKER_RUN;
        }
        if (ws==WORKER_RUN) {
#ifdef PB_BANKED_PROTOCOL_ONLY
            /* Protocol probe: exercise q{bank}, d{bank}, merge, and scheduler
             * without entering a long arithmetic datapath. */
            (void)cmd;
#else
            pb_banked_dispatch(cmd,desc,matrix_count,
                               a_ptr,a_pack,a0,a1,a2,a3,
                               l_ptr,l_pack,l0,l1,l2,l3,
                               u_ptr,u_pack,u0,u1,u2,u3,status);
#endif
            ws=WORKER_DONE;
        }
        if (ws==WORKER_DONE) {
            pb_hybrid_worker_done d={}; d.task_id=cmd.task_id; d.pe_id=bank;
            d.kind=cmd.kind; d.status=status;
            d.cycles=status==PB_HLS_OK?pb_banked_work(cmd):0U; out.write(d);
            ws=WORKER_IDLE;
        }
    }
    /* A guard expiry is a real worker timeout, not a normal completion.  It
     * emits an error event so the scheduler can terminate the protocol. */
    pb_hybrid_worker_done d={}; d.task_id=PB_BANK_NO_TASK-1U; d.pe_id=bank;
    d.kind=0U; d.status=PB_HLS_TIMEOUT; d.cycles=0U; out.write(d);
}

static void pb_banked_merge(
    hls::stream<pb_hybrid_worker_done> &d0,
    hls::stream<pb_hybrid_worker_done> &d1,
    hls::stream<pb_hybrid_worker_done> &d2,
    hls::stream<pb_hybrid_worker_done> &d3,
    hls::stream<pb_hybrid_worker_done> &out)
{
#pragma HLS INLINE off
    bool ended[4]={false,false,false,false};
    pb_hls_u32 ends=0U;
    while (ends<4U) {
        /* Use read_nb directly.  The old empty()+read() pair is not atomic;
         * HLS can lower it to a FIFO status sample followed by a later read,
         * which is a common source of RTL-only dataflow deadlock. */
        pb_hybrid_worker_done d;
        if (!ended[0] && d0.read_nb(d)) { if(d.task_id==PB_BANK_NO_TASK){ended[0]=true;++ends;} else out.write(d); }
        if (!ended[1] && d1.read_nb(d)) { if(d.task_id==PB_BANK_NO_TASK){ended[1]=true;++ends;} else out.write(d); }
        if (!ended[2] && d2.read_nb(d)) { if(d.task_id==PB_BANK_NO_TASK){ended[2]=true;++ends;} else out.write(d); }
        if (!ended[3] && d3.read_nb(d)) { if(d.task_id==PB_BANK_NO_TASK){ended[3]=true;++ends;} else out.write(d); }
    }
    pb_hybrid_worker_done stop={}; stop.task_id=PB_BANK_NO_TASK; out.write(stop);
}

#ifdef PB_BANKED_PROTOCOL_ONLY
static void pb_banked_protocol_source(
    hls::stream<pb_global_worker_cmd> &q0,
    hls::stream<pb_global_worker_cmd> &q1,
    hls::stream<pb_global_worker_cmd> &q2,
    hls::stream<pb_global_worker_cmd> &q3)
{
#pragma HLS INLINE off
    pb_global_worker_cmd c={};
    c.kind=PB_LU_SHARED_GETRF;
    c.a_rows=1U; c.a_cols=1U; c.shared_dim=1U; c.pivot_eps=1.0e-6f;
    c.task_id=0U; c.pe_id=0U; q0.write(c);
    c.task_id=1U; c.pe_id=1U; q1.write(c);
    c.task_id=2U; c.pe_id=2U; q2.write(c);
    c.task_id=3U; c.pe_id=3U; q3.write(c);

    pb_global_worker_cmd stop={}; stop.task_id=PB_BANK_NO_TASK;
    stop.pe_id=0U; q0.write(stop);
    stop.pe_id=1U; q1.write(stop);
    stop.pe_id=2U; q2.write(stop);
    stop.pe_id=3U; q3.write(stop);
}

static void pb_banked_protocol_sink(
    hls::stream<pb_hybrid_worker_done> &done,
    pb_hls_u32 completion_task[PB_GLOBAL_BANKS],
    pb_hls_u32 completion_bank[PB_GLOBAL_BANKS],
    pb_hls_u32 completion_status[PB_GLOBAL_BANKS],
    pb_hls_u32 &issued_count,
    pb_hls_u32 &completed_count,
    pb_hls_u32 &protocol_errors,
    pb_hls_u32 &status)
{
#pragma HLS INLINE off
    issued_count=PB_GLOBAL_BANKS;
    completed_count=0U;
    protocol_errors=0U;
    for (pb_hls_u32 i=0U; i<PB_GLOBAL_BANKS+1U; ++i) {
#pragma HLS PIPELINE II=1
        pb_hybrid_worker_done d=done.read();
        if (d.task_id==PB_BANK_NO_TASK) break;
        if (completed_count<PB_GLOBAL_BANKS) {
            completion_task[completed_count]=d.task_id;
            completion_bank[completed_count]=d.pe_id;
            completion_status[completed_count]=d.status;
            ++completed_count;
        } else {
            ++protocol_errors;
        }
        if (d.status!=PB_HLS_OK || d.task_id>=PB_GLOBAL_BANKS ||
            d.pe_id>=PB_GLOBAL_BANKS || d.task_id!=d.pe_id) {
            ++protocol_errors;
        }
    }
    if (completed_count!=PB_GLOBAL_BANKS) ++protocol_errors;
    status=protocol_errors==0U?PB_HY_FIFO_OK:PB_HY_FIFO_PROTOCOL;
}

extern "C" void pb_hybrid_global_banked_protocol_probe(
    pb_hls_u32 completion_task[PB_GLOBAL_BANKS],
    pb_hls_u32 completion_bank[PB_GLOBAL_BANKS],
    pb_hls_u32 completion_status[PB_GLOBAL_BANKS],
    pb_hls_u32 &issued_count,
    pb_hls_u32 &completed_count,
    pb_hls_u32 &protocol_errors,
    pb_hls_u32 &status)
{
#pragma HLS INTERFACE s_axilite port=return bundle=control
#pragma HLS INTERFACE s_axilite port=issued_count bundle=control
#pragma HLS INTERFACE s_axilite port=completed_count bundle=control
#pragma HLS INTERFACE s_axilite port=protocol_errors bundle=control
#pragma HLS INTERFACE s_axilite port=status bundle=control
#pragma HLS INTERFACE ap_memory port=completion_task
#pragma HLS INTERFACE ap_memory port=completion_bank
#pragma HLS INTERFACE ap_memory port=completion_status

    hls::stream<pb_global_worker_cmd> q0,q1,q2,q3;
    hls::stream<pb_hybrid_worker_done> d0,d1,d2,d3,done;
#pragma HLS STREAM variable=q0 depth=PB_BANK_FIFO_DEPTH
#pragma HLS STREAM variable=q1 depth=PB_BANK_FIFO_DEPTH
#pragma HLS STREAM variable=q2 depth=PB_BANK_FIFO_DEPTH
#pragma HLS STREAM variable=q3 depth=PB_BANK_FIFO_DEPTH
#pragma HLS STREAM variable=d0 depth=PB_BANK_FIFO_DEPTH
#pragma HLS STREAM variable=d1 depth=PB_BANK_FIFO_DEPTH
#pragma HLS STREAM variable=d2 depth=PB_BANK_FIFO_DEPTH
#pragma HLS STREAM variable=d3 depth=PB_BANK_FIFO_DEPTH
#pragma HLS STREAM variable=done depth=PB_BANK_FIFO_DEPTH

    pb_global_matrix_desc dummy_desc[1]={};
    pb_hls_u32 dummy_u32[1]={};
    pb_hls_lword dummy_lword[1]={};

#pragma HLS DATAFLOW
    pb_banked_protocol_source(q0,q1,q2,q3);
    pb_banked_worker(q0,d0,0U,dummy_desc,0U,
        dummy_u32,dummy_u32,dummy_lword,dummy_lword,dummy_lword,dummy_lword,
        dummy_u32,dummy_u32,dummy_lword,dummy_lword,dummy_lword,dummy_lword,
        dummy_u32,dummy_u32,dummy_lword,dummy_lword,dummy_lword,dummy_lword);
    pb_banked_worker(q1,d1,1U,dummy_desc,0U,
        dummy_u32,dummy_u32,dummy_lword,dummy_lword,dummy_lword,dummy_lword,
        dummy_u32,dummy_u32,dummy_lword,dummy_lword,dummy_lword,dummy_lword,
        dummy_u32,dummy_u32,dummy_lword,dummy_lword,dummy_lword,dummy_lword);
    pb_banked_worker(q2,d2,2U,dummy_desc,0U,
        dummy_u32,dummy_u32,dummy_lword,dummy_lword,dummy_lword,dummy_lword,
        dummy_u32,dummy_u32,dummy_lword,dummy_lword,dummy_lword,dummy_lword,
        dummy_u32,dummy_u32,dummy_lword,dummy_lword,dummy_lword,dummy_lword);
    pb_banked_worker(q3,d3,3U,dummy_desc,0U,
        dummy_u32,dummy_u32,dummy_lword,dummy_lword,dummy_lword,dummy_lword,
        dummy_u32,dummy_u32,dummy_lword,dummy_lword,dummy_lword,dummy_lword,
        dummy_u32,dummy_u32,dummy_lword,dummy_lword,dummy_lword,dummy_lword);
    pb_banked_merge(d0,d1,d2,d3,done);
    pb_banked_protocol_sink(done,completion_task,completion_bank,
                            completion_status,issued_count,completed_count,
                            protocol_errors,status);
}
#endif

#ifndef PB_BANKED_PROTOCOL_ONLY
static void pb_banked_single_getrf_source(
    hls::stream<pb_global_worker_cmd> &cmd_stream,
    pb_hls_u32 n, pb_hls_f32 pivot_eps)
{
#pragma HLS INLINE off
    pb_global_worker_cmd cmd={};
    cmd.task_id=0U; cmd.kind=PB_LU_SHARED_GETRF; cmd.pe_id=0U;
    cmd.a_matrix=0U; cmd.l_matrix=0U; cmd.u_matrix=0U;
    cmd.a_rows=n; cmd.a_cols=n; cmd.shared_dim=n; cmd.pivot_eps=pivot_eps;
    cmd_stream.write(cmd);
    pb_global_worker_cmd stop={}; stop.task_id=PB_BANK_NO_TASK;
    stop.pe_id=0U; cmd_stream.write(stop);
}

static void pb_banked_single_getrf_worker(
    hls::stream<pb_global_worker_cmd> &cmd_stream,
    hls::stream<pb_hybrid_worker_done> &done_stream,
    const pb_hls_u32 *a_ptr, const pb_hls_u32 *a_pack_ptr,
    pb_hls_lword *a_lane0, pb_hls_lword *a_lane1,
    pb_hls_lword *a_lane2, pb_hls_lword *a_lane3,
    const pb_hls_u32 *l_ptr, const pb_hls_u32 *l_pack_ptr,
    pb_hls_lword *l_lane0, pb_hls_lword *l_lane1,
    pb_hls_lword *l_lane2, pb_hls_lword *l_lane3,
    const pb_hls_u32 *u_ptr, const pb_hls_u32 *u_pack_ptr,
    pb_hls_lword *u_lane0, pb_hls_lword *u_lane1,
    pb_hls_lword *u_lane2, pb_hls_lword *u_lane3,
    pb_hls_u32 n)
{
#pragma HLS INLINE off
    pb_global_matrix_desc desc[1];
    desc[0].rows=n; desc[0].cols=n; desc[0].nnz=0U;
    desc[0].packed_words=PB_GLOBAL_LANE_POOL_CAP;
    desc[0].ptr_offset=0U; desc[0].ptr_length=n+1U;
    desc[0].pack_ptr_offset=0U; desc[0].pack_ptr_length=n+1U;
    desc[0].lane_offset=0U; desc[0].lane_length=PB_GLOBAL_LANE_POOL_CAP;
    pb_banked_worker(cmd_stream,done_stream,0U,desc,1U,
        a_ptr,a_pack_ptr,a_lane0,a_lane1,a_lane2,a_lane3,
        l_ptr,l_pack_ptr,l_lane0,l_lane1,l_lane2,l_lane3,
        u_ptr,u_pack_ptr,u_lane0,u_lane1,u_lane2,u_lane3);
}

static void pb_banked_single_getrf_sink(
    hls::stream<pb_hybrid_worker_done> &done_stream,
    pb_hls_u32 &completed_task, pb_hls_u32 &completed_bank,
    pb_hls_u32 &worker_status, pb_hls_u64 &work_cycles,
    pb_hls_u32 &status)
{
#pragma HLS INLINE off
    pb_hybrid_worker_done done=done_stream.read();
    pb_hybrid_worker_done stop=done_stream.read();
    completed_task=done.task_id; completed_bank=done.pe_id;
    worker_status=done.status; work_cycles=done.cycles;
    status=(done.task_id==0U && done.pe_id==0U && done.kind==PB_LU_SHARED_GETRF &&
            done.status==PB_HLS_OK && stop.task_id==PB_BANK_NO_TASK) ?
           PB_HY_FIFO_OK : PB_HY_FIFO_PROTOCOL;
}

extern "C" void pb_hybrid_global_banked_single_getrf_probe(
    const pb_hls_u32 *a_ptr, const pb_hls_u32 *a_pack_ptr,
    pb_hls_lword *a_lane0, pb_hls_lword *a_lane1,
    pb_hls_lword *a_lane2, pb_hls_lword *a_lane3,
    const pb_hls_u32 *l_ptr, const pb_hls_u32 *l_pack_ptr,
    pb_hls_lword *l_lane0, pb_hls_lword *l_lane1,
    pb_hls_lword *l_lane2, pb_hls_lword *l_lane3,
    const pb_hls_u32 *u_ptr, const pb_hls_u32 *u_pack_ptr,
    pb_hls_lword *u_lane0, pb_hls_lword *u_lane1,
    pb_hls_lword *u_lane2, pb_hls_lword *u_lane3,
    pb_hls_u32 n, pb_hls_f32 pivot_eps,
    pb_hls_u32 &completed_task, pb_hls_u32 &completed_bank,
    pb_hls_u32 &worker_status, pb_hls_u64 &work_cycles,
    pb_hls_u32 &status)
{
#pragma HLS INTERFACE m_axi port=a_ptr offset=slave bundle=getrf_a_meta depth=4097
#pragma HLS INTERFACE m_axi port=a_pack_ptr offset=slave bundle=getrf_a_meta depth=4097
#pragma HLS INTERFACE m_axi port=a_lane0 offset=slave bundle=getrf_a0 depth=65536
#pragma HLS INTERFACE m_axi port=a_lane1 offset=slave bundle=getrf_a1 depth=65536
#pragma HLS INTERFACE m_axi port=a_lane2 offset=slave bundle=getrf_a2 depth=65536
#pragma HLS INTERFACE m_axi port=a_lane3 offset=slave bundle=getrf_a3 depth=65536
#pragma HLS INTERFACE m_axi port=l_ptr offset=slave bundle=getrf_l_meta depth=4097
#pragma HLS INTERFACE m_axi port=l_pack_ptr offset=slave bundle=getrf_l_meta depth=4097
#pragma HLS INTERFACE m_axi port=l_lane0 offset=slave bundle=getrf_l0 depth=65536
#pragma HLS INTERFACE m_axi port=l_lane1 offset=slave bundle=getrf_l1 depth=65536
#pragma HLS INTERFACE m_axi port=l_lane2 offset=slave bundle=getrf_l2 depth=65536
#pragma HLS INTERFACE m_axi port=l_lane3 offset=slave bundle=getrf_l3 depth=65536
#pragma HLS INTERFACE m_axi port=u_ptr offset=slave bundle=getrf_u_meta depth=4097
#pragma HLS INTERFACE m_axi port=u_pack_ptr offset=slave bundle=getrf_u_meta depth=4097
#pragma HLS INTERFACE m_axi port=u_lane0 offset=slave bundle=getrf_u0 depth=65536
#pragma HLS INTERFACE m_axi port=u_lane1 offset=slave bundle=getrf_u1 depth=65536
#pragma HLS INTERFACE m_axi port=u_lane2 offset=slave bundle=getrf_u2 depth=65536
#pragma HLS INTERFACE m_axi port=u_lane3 offset=slave bundle=getrf_u3 depth=65536
#pragma HLS INTERFACE s_axilite port=return bundle=control

    hls::stream<pb_global_worker_cmd> cmd_stream;
    hls::stream<pb_hybrid_worker_done> done_stream;
#pragma HLS STREAM variable=cmd_stream depth=2
#pragma HLS STREAM variable=done_stream depth=2
#pragma HLS DATAFLOW
    pb_banked_single_getrf_source(cmd_stream,n,pivot_eps);
    pb_banked_single_getrf_worker(cmd_stream,done_stream,
        a_ptr,a_pack_ptr,a_lane0,a_lane1,a_lane2,a_lane3,
        l_ptr,l_pack_ptr,l_lane0,l_lane1,l_lane2,l_lane3,
        u_ptr,u_pack_ptr,u_lane0,u_lane1,u_lane2,u_lane3,n);
    pb_banked_single_getrf_sink(done_stream,completed_task,completed_bank,
                                worker_status,work_cycles,status);
}
#endif

static void pb_banked_send(pb_hls_u32 bank,const pb_global_worker_cmd &cmd,
                           hls::stream<pb_global_worker_cmd> &q0,
                           hls::stream<pb_global_worker_cmd> &q1,
                           hls::stream<pb_global_worker_cmd> &q2,
                           hls::stream<pb_global_worker_cmd> &q3)
{
    if(bank==0U)q0.write(cmd); else if(bank==1U)q1.write(cmd);
    else if(bank==2U)q2.write(cmd); else q3.write(cmd);
}

static void pb_banked_scheduler(
    const pb_hls_u32 kind[PB_GLOBAL_MAX_TASKS],
    const pb_hls_u32 aid[PB_GLOBAL_MAX_TASKS],
    const pb_hls_u32 lid[PB_GLOBAL_MAX_TASKS],
    const pb_hls_u32 uid[PB_GLOBAL_MAX_TASKS],
    const pb_hls_u32 rows[PB_GLOBAL_MAX_TASKS],
    const pb_hls_u32 cols[PB_GLOBAL_MAX_TASKS],
    const pb_hls_u32 shared[PB_GLOBAL_MAX_TASKS],
    const pb_hls_f32 eps[PB_GLOBAL_MAX_TASKS],
    const pb_hls_u32 dep[PB_GLOBAL_MAX_TASKS],
    const pb_hls_u32 succ_ptr[PB_GLOBAL_MAX_TASKS+1U],
    const pb_hls_u32 succ_idx[PB_GLOBAL_MAX_EDGES],
    pb_hls_u32 task_count,
    hls::stream<pb_global_worker_cmd> &q0,
    hls::stream<pb_global_worker_cmd> &q1,
    hls::stream<pb_global_worker_cmd> &q2,
    hls::stream<pb_global_worker_cmd> &q3,
    hls::stream<pb_hybrid_worker_done> &done,
    pb_hls_u32 issue_order[PB_GLOBAL_MAX_TASKS],pb_hls_u32 issue_pe[PB_GLOBAL_MAX_TASKS],
    pb_hls_u32 complete_order[PB_GLOBAL_MAX_TASKS],pb_hls_u32 complete_pe[PB_GLOBAL_MAX_TASKS],
    pb_hls_u32 complete_kind[PB_GLOBAL_MAX_TASKS],pb_hls_u64 complete_cycles[PB_GLOBAL_MAX_TASKS],
    pb_hls_u32 &issued,pb_hls_u32 &completed,pb_hls_u32 &max_inflight,
    pb_hls_u32 &reissued,pb_hls_u64 &work,pb_hls_u32 &errors,pb_hls_u32 &status)
{
#pragma HLS INLINE off
    pb_global_worker_cmd cmd[PB_GLOBAL_MAX_TASKS];
    pb_hls_u32 state[PB_GLOBAL_MAX_TASKS],remaining[PB_GLOBAL_MAX_TASKS],pe_task[PB_GLOBAL_BANKS];
#pragma HLS ARRAY_PARTITION variable=pe_task complete
    issued=completed=max_inflight=reissued=errors=0U; work=0U; status=PB_HY_FIFO_OK;
    if(task_count==0U||task_count>PB_GLOBAL_MAX_TASKS||succ_ptr[task_count]>PB_GLOBAL_MAX_EDGES){status=PB_HY_FIFO_BAD_SIZE;return;}
    for(pb_hls_u32 i=0U;i<PB_GLOBAL_MAX_TASKS;++i){
#pragma HLS PIPELINE II=1
        cmd[i]={};cmd[i].task_id=i;cmd[i].kind=kind[i];cmd[i].a_matrix=aid[i];cmd[i].l_matrix=lid[i];cmd[i].u_matrix=uid[i];cmd[i].a_rows=rows[i];cmd[i].a_cols=cols[i];cmd[i].shared_dim=shared[i];cmd[i].pivot_eps=eps[i];
        remaining[i]=dep[i];state[i]=remaining[i]==0U?1U:0U;
    }
    for(pb_hls_u32 p=0U;p<PB_GLOBAL_BANKS;++p)pe_task[p]=PB_BANK_NO_TASK;
    bool stop_sent=false;pb_hls_u32 stop_count=0U;
    for(pb_hls_u32 cycle=0U;cycle<PB_BANK_MAX_CYCLES;++cycle){
#pragma HLS PIPELINE II=1
        for(pb_hls_u32 d=0U;d<PB_GLOBAL_BANKS;++d){
            pb_hybrid_worker_done x;
            if(!done.read_nb(x))break;
            if(x.task_id==PB_BANK_NO_TASK){++stop_count;continue;}
            /* Preserve the first malformed completion for post-checking.  The
             * previous implementation only collapsed all causes into
             * PB_HY_FIFO_PROTOCOL, which made an RTL-only worker error
             * indistinguishable from a lost event.  The bit mask is:
             *   bit0 bad task id, bit1 bad bank, bit2 bank ownership mismatch,
             *   bit3 task not in-flight, bit4 kernel status != OK. */
            const pb_hls_u32 bad_task=(x.task_id>=task_count)?1U:0U;
            const pb_hls_u32 bad_bank=(x.pe_id>=PB_GLOBAL_BANKS)?1U:0U;
            const pb_hls_u32 bad_owner=bad_bank?0U:(pe_task[x.pe_id]!=x.task_id?1U:0U);
            const pb_hls_u32 bad_state=bad_task?0U:(state[x.task_id]!=2U?1U:0U);
            const pb_hls_u32 bad_status=(x.status!=PB_HLS_OK)?1U:0U;
            if(bad_task||bad_bank||bad_owner||bad_state||bad_status){
                if(errors==0U){
                    complete_order[0]=x.task_id;
                    complete_pe[0]=x.pe_id;
                    complete_kind[0]=(bad_task?1U:0U)|(bad_bank?2U:0U)|
                                       (bad_owner?4U:0U)|(bad_state?8U:0U)|
                                       (bad_status?16U:0U);
                    complete_cycles[0]=x.status;
                }
                ++errors;status=PB_HY_FIFO_PROTOCOL;continue;
            }
            const pb_hls_u32 t=x.task_id;state[t]=3U;pe_task[x.pe_id]=PB_BANK_NO_TASK;
            complete_order[completed]=t;complete_pe[completed]=x.pe_id;complete_kind[completed]=x.kind;complete_cycles[completed]=x.cycles;work+=x.cycles;++completed;
            const pb_hls_u32 b=succ_ptr[t],e=succ_ptr[t+1U];if(e<b||e>succ_ptr[task_count]){++errors;status=PB_HY_FIFO_BAD_GRAPH;continue;}
            for(pb_hls_u32 j=b;j<e;++j){const pb_hls_u32 s=succ_idx[j];if(s>=task_count||remaining[s]==0U){++errors;status=PB_HY_FIFO_BAD_GRAPH;}else{--remaining[s];if(remaining[s]==0U)state[s]=1U;}}
        }
        for(pb_hls_u32 t=0U;t<task_count;++t){
#pragma HLS PIPELINE II=1
            if(state[t]!=1U)continue;pb_hls_u32 bank=PB_BANK_NO_TASK;
            for(pb_hls_u32 p=0U;p<PB_GLOBAL_BANKS;++p){
#pragma HLS UNROLL
                if(bank==PB_BANK_NO_TASK&&pe_task[p]==PB_BANK_NO_TASK)bank=p;
            }
            if(bank==PB_BANK_NO_TASK)continue;
            cmd[t].pe_id=bank;state[t]=2U;pe_task[bank]=t;pb_banked_send(bank,cmd[t],q0,q1,q2,q3);
            issue_order[issued]=t;issue_pe[issued]=bank;++issued;
        }
        const pb_hls_u32 inflight=issued-completed;if(inflight>max_inflight)max_inflight=inflight;
        if(!stop_sent&&issued==task_count){pb_global_worker_cmd s={};s.task_id=PB_BANK_NO_TASK;for(pb_hls_u32 p=0U;p<PB_GLOBAL_BANKS;++p){s.pe_id=p;pb_banked_send(p,s,q0,q1,q2,q3);}stop_sent=true;}
        /* pb_banked_merge consumes the four per-worker stop markers and
         * emits exactly one aggregate stop marker.  Waiting for four stops
         * here made an otherwise completed transaction spin until the
         * billion-cycle watchdog expired. */
        if(completed==task_count&&stop_count>=1U)break;
    }
    /* Always terminate the worker/merge side, including the watchdog path.
     * Previously a scheduler timeout returned without sending stop markers;
     * pb_banked_merge then waited forever for four end markers and RTL
     * co-simulation never reached its post-check. */
    if(!stop_sent){
        pb_global_worker_cmd s={}; s.task_id=PB_BANK_NO_TASK;
        for(pb_hls_u32 p=0U;p<PB_GLOBAL_BANKS;++p){
            s.pe_id=p; pb_banked_send(p,s,q0,q1,q2,q3);
        }
        stop_sent=true;
    }
    if(completed!=task_count&&status==PB_HY_FIFO_OK){status=PB_HY_FIFO_DEADLOCK;++errors;}
}

static void pb_banked_feedback_worker(
    hls::stream<pb_global_worker_cmd> &in,
    hls::stream<pb_hybrid_worker_done> &out,
    pb_hls_u32 bank)
{
#pragma HLS INLINE off
    for (pb_hls_u32 guard=0U; guard<PB_BANK_MAX_CYCLES; ++guard) {
#pragma HLS PIPELINE II=1
        pb_global_worker_cmd cmd;
        if (!in.read_nb(cmd)) continue;
        pb_hybrid_worker_done d={};
        d.task_id=cmd.task_id;
        d.pe_id=bank;
        if (cmd.task_id==PB_BANK_NO_TASK) {
            out.write(d);
            return;
        }
        d.kind=cmd.kind;
        d.status=(cmd.pe_id==bank && cmd.kind<=PB_LU_SHARED_SSSSM) ?
                 PB_HLS_OK : PB_HLS_BAD_SIZE;
        d.cycles=d.status==PB_HLS_OK ? pb_banked_work(cmd) : 0U;
        out.write(d);
    }
    pb_hybrid_worker_done timeout={};
    timeout.task_id=PB_BANK_NO_TASK-1U;
    timeout.pe_id=bank;
    timeout.status=PB_HLS_TIMEOUT;
    out.write(timeout);
}

extern "C" void pb_hybrid_global_banked_feedback_probe(
    const pb_hls_u32 task_kind[PB_GLOBAL_MAX_TASKS],
    const pb_hls_u32 task_a_matrix[PB_GLOBAL_MAX_TASKS],
    const pb_hls_u32 task_l_matrix[PB_GLOBAL_MAX_TASKS],
    const pb_hls_u32 task_u_matrix[PB_GLOBAL_MAX_TASKS],
    const pb_hls_u32 task_a_rows[PB_GLOBAL_MAX_TASKS],
    const pb_hls_u32 task_a_cols[PB_GLOBAL_MAX_TASKS],
    const pb_hls_u32 task_shared_dim[PB_GLOBAL_MAX_TASKS],
    const pb_hls_f32 task_pivot_eps[PB_GLOBAL_MAX_TASKS],
    const pb_hls_u32 dependency_count[PB_GLOBAL_MAX_TASKS],
    const pb_hls_u32 successor_ptr[PB_GLOBAL_MAX_TASKS+1U],
    const pb_hls_u32 successor_idx[PB_GLOBAL_MAX_EDGES],
    pb_hls_u32 task_count,
    pb_hls_u32 issue_order[PB_GLOBAL_MAX_TASKS],
    pb_hls_u32 issue_pe[PB_GLOBAL_MAX_TASKS],
    pb_hls_u32 completion_order[PB_GLOBAL_MAX_TASKS],
    pb_hls_u32 completion_pe[PB_GLOBAL_MAX_TASKS],
    pb_hls_u32 completion_kind[PB_GLOBAL_MAX_TASKS],
    pb_hls_u64 completion_cycles[PB_GLOBAL_MAX_TASKS],
    pb_hls_u32 &issued_count,pb_hls_u32 &completed_count,
    pb_hls_u32 &max_inflight,pb_hls_u32 &reissued_while_active,
    pb_hls_u64 &total_work_cycles,pb_hls_u32 &protocol_errors,
    pb_hls_u32 &status)
{
#pragma HLS INTERFACE s_axilite port=task_count bundle=control
#pragma HLS INTERFACE s_axilite port=issued_count bundle=control
#pragma HLS INTERFACE s_axilite port=completed_count bundle=control
#pragma HLS INTERFACE s_axilite port=max_inflight bundle=control
#pragma HLS INTERFACE s_axilite port=reissued_while_active bundle=control
#pragma HLS INTERFACE s_axilite port=total_work_cycles bundle=control
#pragma HLS INTERFACE s_axilite port=protocol_errors bundle=control
#pragma HLS INTERFACE s_axilite port=status bundle=control
#pragma HLS INTERFACE s_axilite port=return bundle=control
#ifndef __SYNTHESIS__
    pb_hls_u32 remaining[PB_GLOBAL_MAX_TASKS];
    pb_hls_u32 state[PB_GLOBAL_MAX_TASKS];
    issued_count=completed_count=max_inflight=reissued_while_active=0U;
    total_work_cycles=0U;
    protocol_errors=0U;
    status=PB_HY_FIFO_OK;
    if (task_count==0U || task_count>PB_GLOBAL_MAX_TASKS ||
        successor_ptr[task_count]>PB_GLOBAL_MAX_EDGES) {
        status=PB_HY_FIFO_BAD_SIZE;
        return;
    }
    for (pb_hls_u32 i=0U; i<task_count; ++i) {
        remaining[i]=dependency_count[i];
        state[i]=remaining[i]==0U ? 1U : 0U;
    }
    while (completed_count<task_count) {
        pb_hls_u32 wave[PB_GLOBAL_BANKS];
        pb_hls_u32 wave_count=0U;
        for (pb_hls_u32 t=0U; t<task_count && wave_count<PB_GLOBAL_BANKS; ++t) {
            if (state[t]!=1U) continue;
            const pb_hls_u32 bank=wave_count;
            state[t]=2U;
            wave[wave_count++]=t;
            issue_order[issued_count]=t;
            issue_pe[issued_count]=bank;
            ++issued_count;
        }
        if (wave_count==0U) {
            status=PB_HY_FIFO_DEADLOCK;
            ++protocol_errors;
            return;
        }
        if (wave_count>max_inflight) max_inflight=wave_count;
        for (pb_hls_u32 w=0U; w<wave_count; ++w) {
            const pb_hls_u32 t=wave[w];
            pb_global_worker_cmd cmd={};
            cmd.task_id=t; cmd.pe_id=w; cmd.kind=task_kind[t];
            cmd.a_matrix=task_a_matrix[t]; cmd.l_matrix=task_l_matrix[t];
            cmd.u_matrix=task_u_matrix[t]; cmd.a_rows=task_a_rows[t];
            cmd.a_cols=task_a_cols[t]; cmd.shared_dim=task_shared_dim[t];
            cmd.pivot_eps=task_pivot_eps[t];
            completion_order[completed_count]=t;
            completion_pe[completed_count]=w;
            completion_kind[completed_count]=cmd.kind;
            completion_cycles[completed_count]=pb_banked_work(cmd);
            total_work_cycles+=completion_cycles[completed_count];
            ++completed_count;
            state[t]=3U;
            for (pb_hls_u32 e=successor_ptr[t]; e<successor_ptr[t+1U]; ++e) {
                const pb_hls_u32 s=successor_idx[e];
                if (s>=task_count || remaining[s]==0U) {
                    status=PB_HY_FIFO_BAD_GRAPH;
                    ++protocol_errors;
                    return;
                }
                --remaining[s];
                if (remaining[s]==0U) state[s]=1U;
            }
        }
    }
    return;
#else
    hls::stream<pb_global_worker_cmd> q0,q1,q2,q3;
    hls::stream<pb_hybrid_worker_done> d0,d1,d2,d3,done;
#pragma HLS STREAM variable=q0 depth=PB_BANK_FIFO_DEPTH
#pragma HLS STREAM variable=q1 depth=PB_BANK_FIFO_DEPTH
#pragma HLS STREAM variable=q2 depth=PB_BANK_FIFO_DEPTH
#pragma HLS STREAM variable=q3 depth=PB_BANK_FIFO_DEPTH
#pragma HLS STREAM variable=d0 depth=PB_BANK_FIFO_DEPTH
#pragma HLS STREAM variable=d1 depth=PB_BANK_FIFO_DEPTH
#pragma HLS STREAM variable=d2 depth=PB_BANK_FIFO_DEPTH
#pragma HLS STREAM variable=d3 depth=PB_BANK_FIFO_DEPTH
#pragma HLS STREAM variable=done depth=PB_BANK_FIFO_DEPTH
#pragma HLS DATAFLOW disable_start_propagation
    pb_banked_feedback_worker(q0,d0,0U);
    pb_banked_feedback_worker(q1,d1,1U);
    pb_banked_feedback_worker(q2,d2,2U);
    pb_banked_feedback_worker(q3,d3,3U);
    pb_banked_merge(d0,d1,d2,d3,done);
    pb_banked_scheduler(task_kind,task_a_matrix,task_l_matrix,task_u_matrix,
                        task_a_rows,task_a_cols,task_shared_dim,task_pivot_eps,
                        dependency_count,successor_ptr,successor_idx,task_count,
                        q0,q1,q2,q3,done,issue_order,issue_pe,completion_order,
                        completion_pe,completion_kind,completion_cycles,
                        issued_count,completed_count,max_inflight,
                        reissued_while_active,total_work_cycles,protocol_errors,
                        status);
#endif
}

static void pb_banked_scheduler_csim(
    const pb_global_worker_cmd task[PB_GLOBAL_MAX_TASKS],const pb_hls_u32 dep[PB_GLOBAL_MAX_TASKS],
    const pb_hls_u32 succ_ptr[PB_GLOBAL_MAX_TASKS+1U],const pb_hls_u32 succ_idx[PB_GLOBAL_MAX_EDGES],pb_hls_u32 task_count,
    const pb_global_matrix_desc desc[PB_GLOBAL_MAX_MATRICES],pb_hls_u32 matrix_count,
    const pb_hls_u32 *a_ptr,const pb_hls_u32 *a_pack,pb_hls_lword *a0,pb_hls_lword *a1,pb_hls_lword *a2,pb_hls_lword *a3,
    const pb_hls_u32 *l_ptr,const pb_hls_u32 *l_pack,pb_hls_lword *l0,pb_hls_lword *l1,pb_hls_lword *l2,pb_hls_lword *l3,
    const pb_hls_u32 *u_ptr,const pb_hls_u32 *u_pack,pb_hls_lword *u0,pb_hls_lword *u1,pb_hls_lword *u2,pb_hls_lword *u3,
    pb_hls_u32 issue_order[PB_GLOBAL_MAX_TASKS],pb_hls_u32 issue_pe[PB_GLOBAL_MAX_TASKS],pb_hls_u32 complete_order[PB_GLOBAL_MAX_TASKS],pb_hls_u32 complete_pe[PB_GLOBAL_MAX_TASKS],pb_hls_u32 complete_kind[PB_GLOBAL_MAX_TASKS],pb_hls_u64 complete_cycles[PB_GLOBAL_MAX_TASKS],pb_hls_u32 &issued,pb_hls_u32 &completed,pb_hls_u32 &max_inflight,pb_hls_u32 &reissued,pb_hls_u64 &work,pb_hls_u32 &errors,pb_hls_u32 &status)
{
    pb_hls_u32 rem[PB_GLOBAL_MAX_TASKS],state[PB_GLOBAL_MAX_TASKS];issued=completed=max_inflight=reissued=errors=0U;work=0U;status=PB_HY_FIFO_OK;
    if(task_count==0U||task_count>PB_GLOBAL_MAX_TASKS||succ_ptr[task_count]>PB_GLOBAL_MAX_EDGES){status=PB_HY_FIFO_BAD_SIZE;return;}
    for(pb_hls_u32 i=0U;i<task_count;++i){rem[i]=dep[i];state[i]=rem[i]==0U?1U:0U;}
    while(completed<task_count){bool progress=false;for(pb_hls_u32 i=0U;i<task_count;++i){if(state[i]!=1U)continue;state[i]=2U;const pb_hls_u32 bank=issued%PB_GLOBAL_BANKS;pb_global_worker_cmd c=task[i];c.task_id=i;c.pe_id=bank;issue_order[issued]=i;issue_pe[issued]=bank;++issued;pb_hls_u32 ks=PB_HLS_OK;pb_banked_dispatch(c,desc,matrix_count,a_ptr,a_pack,a0,a1,a2,a3,l_ptr,l_pack,l0,l1,l2,l3,u_ptr,u_pack,u0,u1,u2,u3,ks);if(ks!=PB_HLS_OK){++errors;status=PB_HY_FIFO_PROTOCOL;return;}complete_order[completed]=i;complete_pe[completed]=bank;complete_kind[completed]=c.kind;complete_cycles[completed]=pb_banked_work(c);work+=complete_cycles[completed];++completed;state[i]=3U;for(pb_hls_u32 e=succ_ptr[i];e<succ_ptr[i+1U];++e){const pb_hls_u32 s=succ_idx[e];if(s>=task_count||rem[s]==0U){++errors;status=PB_HY_FIFO_BAD_GRAPH;return;}--rem[s];if(rem[s]==0U)state[s]=1U;}progress=true;}if(!progress){status=PB_HY_FIFO_DEADLOCK;++errors;return;}}
    max_inflight=1U;
}

extern "C" void pb_hybrid_global_banked_dependency_pool_stream_flat(
    const pb_hls_u32 task_kind[PB_GLOBAL_MAX_TASKS],const pb_hls_u32 task_a_matrix[PB_GLOBAL_MAX_TASKS],const pb_hls_u32 task_l_matrix[PB_GLOBAL_MAX_TASKS],const pb_hls_u32 task_u_matrix[PB_GLOBAL_MAX_TASKS],const pb_hls_u32 task_a_rows[PB_GLOBAL_MAX_TASKS],const pb_hls_u32 task_a_cols[PB_GLOBAL_MAX_TASKS],const pb_hls_u32 task_shared_dim[PB_GLOBAL_MAX_TASKS],const pb_hls_f32 task_pivot_eps[PB_GLOBAL_MAX_TASKS],const pb_hls_u32 dependency_count[PB_GLOBAL_MAX_TASKS],const pb_hls_u32 successor_ptr[PB_GLOBAL_MAX_TASKS+1U],const pb_hls_u32 successor_idx[PB_GLOBAL_MAX_EDGES],pb_hls_u32 task_count,const pb_global_matrix_desc matrix_desc[PB_GLOBAL_MAX_MATRICES],pb_hls_u32 matrix_count,
    const pb_hls_u32 a0_ptr_pool[PB_GLOBAL_PTR_POOL_CAP],const pb_hls_u32 a0_pack_ptr_pool[PB_GLOBAL_PACK_POOL_CAP],pb_hls_lword a0_lane0_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword a0_lane1_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword a0_lane2_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword a0_lane3_pool[PB_GLOBAL_LANE_POOL_CAP],const pb_hls_u32 l0_ptr_pool[PB_GLOBAL_PTR_POOL_CAP],const pb_hls_u32 l0_pack_ptr_pool[PB_GLOBAL_PACK_POOL_CAP],pb_hls_lword l0_lane0_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword l0_lane1_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword l0_lane2_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword l0_lane3_pool[PB_GLOBAL_LANE_POOL_CAP],const pb_hls_u32 u0_ptr_pool[PB_GLOBAL_PTR_POOL_CAP],const pb_hls_u32 u0_pack_ptr_pool[PB_GLOBAL_PACK_POOL_CAP],pb_hls_lword u0_lane0_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword u0_lane1_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword u0_lane2_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword u0_lane3_pool[PB_GLOBAL_LANE_POOL_CAP],
    const pb_hls_u32 a1_ptr_pool[PB_GLOBAL_PTR_POOL_CAP],const pb_hls_u32 a1_pack_ptr_pool[PB_GLOBAL_PACK_POOL_CAP],pb_hls_lword a1_lane0_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword a1_lane1_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword a1_lane2_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword a1_lane3_pool[PB_GLOBAL_LANE_POOL_CAP],const pb_hls_u32 l1_ptr_pool[PB_GLOBAL_PTR_POOL_CAP],const pb_hls_u32 l1_pack_ptr_pool[PB_GLOBAL_PACK_POOL_CAP],pb_hls_lword l1_lane0_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword l1_lane1_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword l1_lane2_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword l1_lane3_pool[PB_GLOBAL_LANE_POOL_CAP],const pb_hls_u32 u1_ptr_pool[PB_GLOBAL_PTR_POOL_CAP],const pb_hls_u32 u1_pack_ptr_pool[PB_GLOBAL_PACK_POOL_CAP],pb_hls_lword u1_lane0_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword u1_lane1_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword u1_lane2_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword u1_lane3_pool[PB_GLOBAL_LANE_POOL_CAP],
    const pb_hls_u32 a2_ptr_pool[PB_GLOBAL_PTR_POOL_CAP],const pb_hls_u32 a2_pack_ptr_pool[PB_GLOBAL_PACK_POOL_CAP],pb_hls_lword a2_lane0_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword a2_lane1_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword a2_lane2_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword a2_lane3_pool[PB_GLOBAL_LANE_POOL_CAP],const pb_hls_u32 l2_ptr_pool[PB_GLOBAL_PTR_POOL_CAP],const pb_hls_u32 l2_pack_ptr_pool[PB_GLOBAL_PACK_POOL_CAP],pb_hls_lword l2_lane0_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword l2_lane1_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword l2_lane2_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword l2_lane3_pool[PB_GLOBAL_LANE_POOL_CAP],const pb_hls_u32 u2_ptr_pool[PB_GLOBAL_PTR_POOL_CAP],const pb_hls_u32 u2_pack_ptr_pool[PB_GLOBAL_PACK_POOL_CAP],pb_hls_lword u2_lane0_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword u2_lane1_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword u2_lane2_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword u2_lane3_pool[PB_GLOBAL_LANE_POOL_CAP],
    const pb_hls_u32 a3_ptr_pool[PB_GLOBAL_PTR_POOL_CAP],const pb_hls_u32 a3_pack_ptr_pool[PB_GLOBAL_PACK_POOL_CAP],pb_hls_lword a3_lane0_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword a3_lane1_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword a3_lane2_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword a3_lane3_pool[PB_GLOBAL_LANE_POOL_CAP],const pb_hls_u32 l3_ptr_pool[PB_GLOBAL_PTR_POOL_CAP],const pb_hls_u32 l3_pack_ptr_pool[PB_GLOBAL_PACK_POOL_CAP],pb_hls_lword l3_lane0_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword l3_lane1_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword l3_lane2_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword l3_lane3_pool[PB_GLOBAL_LANE_POOL_CAP],const pb_hls_u32 u3_ptr_pool[PB_GLOBAL_PTR_POOL_CAP],const pb_hls_u32 u3_pack_ptr_pool[PB_GLOBAL_PACK_POOL_CAP],pb_hls_lword u3_lane0_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword u3_lane1_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword u3_lane2_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword u3_lane3_pool[PB_GLOBAL_LANE_POOL_CAP],
    pb_hls_u32 issue_order[PB_GLOBAL_MAX_TASKS],pb_hls_u32 issue_pe[PB_GLOBAL_MAX_TASKS],pb_hls_u32 completion_order[PB_GLOBAL_MAX_TASKS],pb_hls_u32 completion_pe[PB_GLOBAL_MAX_TASKS],pb_hls_u32 completion_kind[PB_GLOBAL_MAX_TASKS],pb_hls_u64 completion_cycles[PB_GLOBAL_MAX_TASKS],pb_hls_u32 &issued_count,pb_hls_u32 &completed_count,pb_hls_u32 &max_inflight,pb_hls_u32 &reissued_while_active,pb_hls_u64 &total_work_cycles,pb_hls_u32 &protocol_errors,pb_hls_u32 &status)
{
#pragma HLS INTERFACE m_axi port=task_kind offset=slave bundle=gmem_cmd
#pragma HLS INTERFACE m_axi port=task_a_matrix offset=slave bundle=gmem_cmd
#pragma HLS INTERFACE m_axi port=task_l_matrix offset=slave bundle=gmem_cmd
#pragma HLS INTERFACE m_axi port=task_u_matrix offset=slave bundle=gmem_cmd
#pragma HLS INTERFACE m_axi port=task_a_rows offset=slave bundle=gmem_cmd
#pragma HLS INTERFACE m_axi port=task_a_cols offset=slave bundle=gmem_cmd
#pragma HLS INTERFACE m_axi port=task_shared_dim offset=slave bundle=gmem_cmd
#pragma HLS INTERFACE m_axi port=task_pivot_eps offset=slave bundle=gmem_cmd
#pragma HLS INTERFACE m_axi port=dependency_count offset=slave bundle=gmem_cmd
#pragma HLS INTERFACE m_axi port=successor_ptr offset=slave bundle=gmem_cmd
#pragma HLS INTERFACE m_axi port=successor_idx offset=slave bundle=gmem_cmd
#pragma HLS INTERFACE m_axi port=matrix_desc offset=slave bundle=gmem_desc
#pragma HLS INTERFACE s_axilite port=task_count bundle=control
#pragma HLS INTERFACE s_axilite port=matrix_count bundle=control
#pragma HLS INTERFACE s_axilite port=issued_count bundle=control
#pragma HLS INTERFACE s_axilite port=completed_count bundle=control
#pragma HLS INTERFACE s_axilite port=max_inflight bundle=control
#pragma HLS INTERFACE s_axilite port=reissued_while_active bundle=control
#pragma HLS INTERFACE s_axilite port=total_work_cycles bundle=control
#pragma HLS INTERFACE s_axilite port=protocol_errors bundle=control
#pragma HLS INTERFACE s_axilite port=status bundle=control
#pragma HLS INTERFACE s_axilite port=return bundle=control
#pragma HLS INTERFACE m_axi port=a0_ptr_pool offset=slave bundle=gmem_a0_meta
#pragma HLS INTERFACE m_axi port=a0_pack_ptr_pool offset=slave bundle=gmem_a0_meta
#pragma HLS INTERFACE m_axi port=a0_lane0_pool offset=slave bundle=gmem_a0_0
#pragma HLS INTERFACE m_axi port=a0_lane1_pool offset=slave bundle=gmem_a0_1
#pragma HLS INTERFACE m_axi port=a0_lane2_pool offset=slave bundle=gmem_a0_2
#pragma HLS INTERFACE m_axi port=a0_lane3_pool offset=slave bundle=gmem_a0_3
#pragma HLS INTERFACE m_axi port=l0_ptr_pool offset=slave bundle=gmem_l0_meta
#pragma HLS INTERFACE m_axi port=l0_pack_ptr_pool offset=slave bundle=gmem_l0_meta
#pragma HLS INTERFACE m_axi port=l0_lane0_pool offset=slave bundle=gmem_l0_0
#pragma HLS INTERFACE m_axi port=l0_lane1_pool offset=slave bundle=gmem_l0_1
#pragma HLS INTERFACE m_axi port=l0_lane2_pool offset=slave bundle=gmem_l0_2
#pragma HLS INTERFACE m_axi port=l0_lane3_pool offset=slave bundle=gmem_l0_3
#pragma HLS INTERFACE m_axi port=u0_ptr_pool offset=slave bundle=gmem_u0_meta
#pragma HLS INTERFACE m_axi port=u0_pack_ptr_pool offset=slave bundle=gmem_u0_meta
#pragma HLS INTERFACE m_axi port=u0_lane0_pool offset=slave bundle=gmem_u0_0
#pragma HLS INTERFACE m_axi port=u0_lane1_pool offset=slave bundle=gmem_u0_1
#pragma HLS INTERFACE m_axi port=u0_lane2_pool offset=slave bundle=gmem_u0_2
#pragma HLS INTERFACE m_axi port=u0_lane3_pool offset=slave bundle=gmem_u0_3
#pragma HLS INTERFACE m_axi port=a1_ptr_pool offset=slave bundle=gmem_a1_meta
#pragma HLS INTERFACE m_axi port=a1_pack_ptr_pool offset=slave bundle=gmem_a1_meta
#pragma HLS INTERFACE m_axi port=a1_lane0_pool offset=slave bundle=gmem_a1_0
#pragma HLS INTERFACE m_axi port=a1_lane1_pool offset=slave bundle=gmem_a1_1
#pragma HLS INTERFACE m_axi port=a1_lane2_pool offset=slave bundle=gmem_a1_2
#pragma HLS INTERFACE m_axi port=a1_lane3_pool offset=slave bundle=gmem_a1_3
#pragma HLS INTERFACE m_axi port=l1_ptr_pool offset=slave bundle=gmem_l1_meta
#pragma HLS INTERFACE m_axi port=l1_pack_ptr_pool offset=slave bundle=gmem_l1_meta
#pragma HLS INTERFACE m_axi port=l1_lane0_pool offset=slave bundle=gmem_l1_0
#pragma HLS INTERFACE m_axi port=l1_lane1_pool offset=slave bundle=gmem_l1_1
#pragma HLS INTERFACE m_axi port=l1_lane2_pool offset=slave bundle=gmem_l1_2
#pragma HLS INTERFACE m_axi port=l1_lane3_pool offset=slave bundle=gmem_l1_3
#pragma HLS INTERFACE m_axi port=u1_ptr_pool offset=slave bundle=gmem_u1_meta
#pragma HLS INTERFACE m_axi port=u1_pack_ptr_pool offset=slave bundle=gmem_u1_meta
#pragma HLS INTERFACE m_axi port=u1_lane0_pool offset=slave bundle=gmem_u1_0
#pragma HLS INTERFACE m_axi port=u1_lane1_pool offset=slave bundle=gmem_u1_1
#pragma HLS INTERFACE m_axi port=u1_lane2_pool offset=slave bundle=gmem_u1_2
#pragma HLS INTERFACE m_axi port=u1_lane3_pool offset=slave bundle=gmem_u1_3
#pragma HLS INTERFACE m_axi port=a2_ptr_pool offset=slave bundle=gmem_a2_meta
#pragma HLS INTERFACE m_axi port=a2_pack_ptr_pool offset=slave bundle=gmem_a2_meta
#pragma HLS INTERFACE m_axi port=a2_lane0_pool offset=slave bundle=gmem_a2_0
#pragma HLS INTERFACE m_axi port=a2_lane1_pool offset=slave bundle=gmem_a2_1
#pragma HLS INTERFACE m_axi port=a2_lane2_pool offset=slave bundle=gmem_a2_2
#pragma HLS INTERFACE m_axi port=a2_lane3_pool offset=slave bundle=gmem_a2_3
#pragma HLS INTERFACE m_axi port=l2_ptr_pool offset=slave bundle=gmem_l2_meta
#pragma HLS INTERFACE m_axi port=l2_pack_ptr_pool offset=slave bundle=gmem_l2_meta
#pragma HLS INTERFACE m_axi port=l2_lane0_pool offset=slave bundle=gmem_l2_0
#pragma HLS INTERFACE m_axi port=l2_lane1_pool offset=slave bundle=gmem_l2_1
#pragma HLS INTERFACE m_axi port=l2_lane2_pool offset=slave bundle=gmem_l2_2
#pragma HLS INTERFACE m_axi port=l2_lane3_pool offset=slave bundle=gmem_l2_3
#pragma HLS INTERFACE m_axi port=u2_ptr_pool offset=slave bundle=gmem_u2_meta
#pragma HLS INTERFACE m_axi port=u2_pack_ptr_pool offset=slave bundle=gmem_u2_meta
#pragma HLS INTERFACE m_axi port=u2_lane0_pool offset=slave bundle=gmem_u2_0
#pragma HLS INTERFACE m_axi port=u2_lane1_pool offset=slave bundle=gmem_u2_1
#pragma HLS INTERFACE m_axi port=u2_lane2_pool offset=slave bundle=gmem_u2_2
#pragma HLS INTERFACE m_axi port=u2_lane3_pool offset=slave bundle=gmem_u2_3
#pragma HLS INTERFACE m_axi port=a3_ptr_pool offset=slave bundle=gmem_a3_meta
#pragma HLS INTERFACE m_axi port=a3_pack_ptr_pool offset=slave bundle=gmem_a3_meta
#pragma HLS INTERFACE m_axi port=a3_lane0_pool offset=slave bundle=gmem_a3_0
#pragma HLS INTERFACE m_axi port=a3_lane1_pool offset=slave bundle=gmem_a3_1
#pragma HLS INTERFACE m_axi port=a3_lane2_pool offset=slave bundle=gmem_a3_2
#pragma HLS INTERFACE m_axi port=a3_lane3_pool offset=slave bundle=gmem_a3_3
#pragma HLS INTERFACE m_axi port=l3_ptr_pool offset=slave bundle=gmem_l3_meta
#pragma HLS INTERFACE m_axi port=l3_pack_ptr_pool offset=slave bundle=gmem_l3_meta
#pragma HLS INTERFACE m_axi port=l3_lane0_pool offset=slave bundle=gmem_l3_0
#pragma HLS INTERFACE m_axi port=l3_lane1_pool offset=slave bundle=gmem_l3_1
#pragma HLS INTERFACE m_axi port=l3_lane2_pool offset=slave bundle=gmem_l3_2
#pragma HLS INTERFACE m_axi port=l3_lane3_pool offset=slave bundle=gmem_l3_3
#pragma HLS INTERFACE m_axi port=u3_ptr_pool offset=slave bundle=gmem_u3_meta
#pragma HLS INTERFACE m_axi port=u3_pack_ptr_pool offset=slave bundle=gmem_u3_meta
#pragma HLS INTERFACE m_axi port=u3_lane0_pool offset=slave bundle=gmem_u3_0
#pragma HLS INTERFACE m_axi port=u3_lane1_pool offset=slave bundle=gmem_u3_1
#pragma HLS INTERFACE m_axi port=u3_lane2_pool offset=slave bundle=gmem_u3_2
#pragma HLS INTERFACE m_axi port=u3_lane3_pool offset=slave bundle=gmem_u3_3
#pragma HLS INTERFACE m_axi port=issue_order offset=slave bundle=gmem_event
#pragma HLS INTERFACE m_axi port=issue_pe offset=slave bundle=gmem_event
#pragma HLS INTERFACE m_axi port=completion_order offset=slave bundle=gmem_event
#pragma HLS INTERFACE m_axi port=completion_pe offset=slave bundle=gmem_event
#pragma HLS INTERFACE m_axi port=completion_kind offset=slave bundle=gmem_event
#pragma HLS INTERFACE m_axi port=completion_cycles offset=slave bundle=gmem_event

    /* Every bank worker gets a private on-chip descriptor ROM.  Sharing one
     * descriptor array across DATAFLOW processes would make HLS infer a
     * multi-reader AXI/BRAM process and reject the design; the descriptors
     * are tiny and immutable, so four local copies are intentional. */
    pb_global_matrix_desc desc0[PB_GLOBAL_MAX_MATRICES];
    pb_global_matrix_desc desc1[PB_GLOBAL_MAX_MATRICES];
    pb_global_matrix_desc desc2[PB_GLOBAL_MAX_MATRICES];
    pb_global_matrix_desc desc3[PB_GLOBAL_MAX_MATRICES];
#if !defined(PB_BANKED_PROTOCOL_ONLY) || !defined(__SYNTHESIS__)
    for(pb_hls_u32 i=0U;i<PB_GLOBAL_MAX_MATRICES;++i){
#pragma HLS PIPELINE II=1
        desc0[i]=matrix_desc[i];
        desc1[i]=matrix_desc[i];
        desc2[i]=matrix_desc[i];
        desc3[i]=matrix_desc[i];
    }
#endif
#ifndef __SYNTHESIS__
    pb_global_worker_cmd cmds[PB_GLOBAL_MAX_TASKS];
    for(pb_hls_u32 i=0U;i<PB_GLOBAL_MAX_TASKS;++i){cmds[i]={};cmds[i].task_id=i;cmds[i].kind=task_kind[i];cmds[i].a_matrix=task_a_matrix[i];cmds[i].l_matrix=task_l_matrix[i];cmds[i].u_matrix=task_u_matrix[i];cmds[i].a_rows=task_a_rows[i];cmds[i].a_cols=task_a_cols[i];cmds[i].shared_dim=task_shared_dim[i];cmds[i].pivot_eps=task_pivot_eps[i];}
    pb_banked_scheduler_csim(cmds,dependency_count,successor_ptr,successor_idx,task_count,desc0,matrix_count,a0_ptr_pool,a0_pack_ptr_pool,a0_lane0_pool,a0_lane1_pool,a0_lane2_pool,a0_lane3_pool,l0_ptr_pool,l0_pack_ptr_pool,l0_lane0_pool,l0_lane1_pool,l0_lane2_pool,l0_lane3_pool,u0_ptr_pool,u0_pack_ptr_pool,u0_lane0_pool,u0_lane1_pool,u0_lane2_pool,u0_lane3_pool,issue_order,issue_pe,completion_order,completion_pe,completion_kind,completion_cycles,issued_count,completed_count,max_inflight,reissued_while_active,total_work_cycles,protocol_errors,status);
    return;
#else
#ifdef PB_BANKED_PROTOCOL_ONLY
    hls::stream<pb_global_worker_cmd> q0,q1,q2,q3;
    hls::stream<pb_hybrid_worker_done> d0,d1,d2,d3,done;
#pragma HLS STREAM variable=q0 depth=PB_BANK_FIFO_DEPTH
#pragma HLS STREAM variable=q1 depth=PB_BANK_FIFO_DEPTH
#pragma HLS STREAM variable=q2 depth=PB_BANK_FIFO_DEPTH
#pragma HLS STREAM variable=q3 depth=PB_BANK_FIFO_DEPTH
#pragma HLS STREAM variable=d0 depth=PB_BANK_FIFO_DEPTH
#pragma HLS STREAM variable=d1 depth=PB_BANK_FIFO_DEPTH
#pragma HLS STREAM variable=d2 depth=PB_BANK_FIFO_DEPTH
#pragma HLS STREAM variable=d3 depth=PB_BANK_FIFO_DEPTH
#pragma HLS STREAM variable=done depth=PB_BANK_FIFO_DEPTH
    /* Protocol-only RTL probe.  Do not build the cyclic scheduler dataflow
     * graph here: that graph is deliberately tested in CSim, while this RTL
     * smoke test isolates command acceptance, worker completion, and merge.
     * Each bank receives one command followed by a stop marker. */
    pb_global_matrix_desc pd[1]={};
    pb_hls_u32 du[1]={};
    pb_hls_lword dl[1]={};
    pb_global_worker_cmd c={};
    c.kind=PB_LU_SHARED_GETRF; c.a_rows=1U; c.a_cols=1U; c.shared_dim=1U;
    c.pivot_eps=1.0e-6f;
    c.task_id=0U; c.pe_id=0U; q0.write(c);
    c.task_id=1U; c.pe_id=1U; q1.write(c);
    c.task_id=2U; c.pe_id=2U; q2.write(c);
    c.task_id=3U; c.pe_id=3U; q3.write(c);
    pb_global_worker_cmd stop={}; stop.task_id=PB_BANK_NO_TASK;
    stop.pe_id=0U; q0.write(stop); stop.pe_id=1U; q1.write(stop);
    stop.pe_id=2U; q2.write(stop); stop.pe_id=3U; q3.write(stop);
    pb_banked_worker(q0,d0,0U,pd,0U,du,du,dl,dl,dl,dl,du,du,dl,dl,dl,dl,du,du,dl,dl,dl,dl);
    pb_banked_worker(q1,d1,1U,pd,0U,du,du,dl,dl,dl,dl,du,du,dl,dl,dl,dl,du,du,dl,dl,dl,dl);
    pb_banked_worker(q2,d2,2U,pd,0U,du,du,dl,dl,dl,dl,du,du,dl,dl,dl,dl,du,du,dl,dl,dl,dl);
    pb_banked_worker(q3,d3,3U,pd,0U,du,du,dl,dl,dl,dl,du,du,dl,dl,dl,dl,du,du,dl,dl,dl,dl);
    pb_banked_merge(d0,d1,d2,d3,done);
    issued_count=completed_count=0U; max_inflight=1U;
    reissued_while_active=0U; total_work_cycles=0U; protocol_errors=0U;
    for (pb_hls_u32 probe_i=0U; probe_i<5U; ++probe_i) {
        pb_hybrid_worker_done x=done.read();
        if (x.task_id==PB_BANK_NO_TASK) break;
        issue_order[issued_count]=x.task_id; issue_pe[issued_count]=x.pe_id;
        completion_order[completed_count]=x.task_id;
        completion_pe[completed_count]=x.pe_id; completion_kind[completed_count]=x.kind;
        completion_cycles[completed_count]=x.cycles;
        ++issued_count; ++completed_count; total_work_cycles+=x.cycles;
        if (x.status!=PB_HLS_OK) ++protocol_errors;
    }
    status=protocol_errors==0U?PB_HY_FIFO_OK:PB_HY_FIFO_PROTOCOL;
    return;
#else
    /* This is a cyclic KPN: the scheduler seeds command FIFOs and consumes
     * the merged completions.  disable_start_propagation is required so all
     * six persistent processes start together.  The merge emits one
     * aggregate stop marker; pb_banked_scheduler terminates on that marker. */
    hls::stream<pb_global_worker_cmd> q0,q1,q2,q3;
    hls::stream<pb_hybrid_worker_done> d0,d1,d2,d3,done;
#pragma HLS STREAM variable=q0 depth=PB_BANK_FIFO_DEPTH
#pragma HLS STREAM variable=q1 depth=PB_BANK_FIFO_DEPTH
#pragma HLS STREAM variable=q2 depth=PB_BANK_FIFO_DEPTH
#pragma HLS STREAM variable=q3 depth=PB_BANK_FIFO_DEPTH
#pragma HLS STREAM variable=d0 depth=PB_BANK_FIFO_DEPTH
#pragma HLS STREAM variable=d1 depth=PB_BANK_FIFO_DEPTH
#pragma HLS STREAM variable=d2 depth=PB_BANK_FIFO_DEPTH
#pragma HLS STREAM variable=d3 depth=PB_BANK_FIFO_DEPTH
#pragma HLS STREAM variable=done depth=PB_BANK_FIFO_DEPTH
#pragma HLS DATAFLOW disable_start_propagation
    pb_banked_worker(q0,d0,0U,desc0,matrix_count,a0_ptr_pool,a0_pack_ptr_pool,a0_lane0_pool,a0_lane1_pool,a0_lane2_pool,a0_lane3_pool,l0_ptr_pool,l0_pack_ptr_pool,l0_lane0_pool,l0_lane1_pool,l0_lane2_pool,l0_lane3_pool,u0_ptr_pool,u0_pack_ptr_pool,u0_lane0_pool,u0_lane1_pool,u0_lane2_pool,u0_lane3_pool);
    pb_banked_worker(q1,d1,1U,desc1,matrix_count,a1_ptr_pool,a1_pack_ptr_pool,a1_lane0_pool,a1_lane1_pool,a1_lane2_pool,a1_lane3_pool,l1_ptr_pool,l1_pack_ptr_pool,l1_lane0_pool,l1_lane1_pool,l1_lane2_pool,l1_lane3_pool,u1_ptr_pool,u1_pack_ptr_pool,u1_lane0_pool,u1_lane1_pool,u1_lane2_pool,u1_lane3_pool);
    pb_banked_worker(q2,d2,2U,desc2,matrix_count,a2_ptr_pool,a2_pack_ptr_pool,a2_lane0_pool,a2_lane1_pool,a2_lane2_pool,a2_lane3_pool,l2_ptr_pool,l2_pack_ptr_pool,l2_lane0_pool,l2_lane1_pool,l2_lane2_pool,l2_lane3_pool,u2_ptr_pool,u2_pack_ptr_pool,u2_lane0_pool,u2_lane1_pool,u2_lane2_pool,u2_lane3_pool);
    pb_banked_worker(q3,d3,3U,desc3,matrix_count,a3_ptr_pool,a3_pack_ptr_pool,a3_lane0_pool,a3_lane1_pool,a3_lane2_pool,a3_lane3_pool,l3_ptr_pool,l3_pack_ptr_pool,l3_lane0_pool,l3_lane1_pool,l3_lane2_pool,l3_lane3_pool,u3_ptr_pool,u3_pack_ptr_pool,u3_lane0_pool,u3_lane1_pool,u3_lane2_pool,u3_lane3_pool);
    pb_banked_merge(d0,d1,d2,d3,done);
    pb_banked_scheduler(task_kind,task_a_matrix,task_l_matrix,task_u_matrix,task_a_rows,task_a_cols,task_shared_dim,task_pivot_eps,dependency_count,successor_ptr,successor_idx,task_count,q0,q1,q2,q3,done,issue_order,issue_pe,completion_order,completion_pe,completion_kind,completion_cycles,issued_count,completed_count,max_inflight,reissued_while_active,total_work_cycles,protocol_errors,status);
#endif
#endif
}

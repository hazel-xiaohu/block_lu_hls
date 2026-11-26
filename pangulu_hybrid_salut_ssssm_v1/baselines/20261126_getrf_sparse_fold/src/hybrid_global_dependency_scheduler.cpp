#include "hybrid_global_dependency_scheduler.h"
#include "hybrid_worker_pool.h"
#include <hls_stream.h>

#define PB_GLOBAL_FIFO_DEPTH 8U
#define PB_GLOBAL_MAX_CYCLES 16384U
#define PB_GLOBAL_NO_TASK 0xffffffffU
#define PB_GLOBAL_LU_PES 4U
#define PB_GLOBAL_SSSSM_BASE 4U
#define PB_GLOBAL_PES 8U

enum pb_global_state { PB_G_BLOCKED=0U, PB_G_READY=1U, PB_G_INFLIGHT=2U, PB_G_DONE=3U };

static bool pb_global_valid_kind(pb_hls_u32 kind)
{
    return kind <= PB_LU_SHARED_SSSSM;
}

static bool pb_global_valid_desc(const pb_global_matrix_desc &d,
                                 pb_hls_u32 matrix_count,
                                 pb_hls_u32 id)
{
    if (id >= matrix_count) return false;
    return d.rows != 0U && d.cols != 0U &&
           d.ptr_length >= d.cols + 1U &&
           d.pack_ptr_length >= d.cols + 1U &&
           d.lane_length >= d.packed_words;
}

static void pb_global_dispatch(const pb_global_worker_cmd &cmd,
    const pb_global_matrix_desc desc[PB_GLOBAL_MAX_MATRICES],
    pb_hls_u32 matrix_count,
    const pb_hls_u32 *a_ptr_pool, const pb_hls_u32 *a_pack_ptr_pool,
    pb_hls_lword *a_lane0, pb_hls_lword *a_lane1,
    pb_hls_lword *a_lane2, pb_hls_lword *a_lane3,
    const pb_hls_u32 *l_ptr_pool, const pb_hls_u32 *l_pack_ptr_pool,
    pb_hls_lword *l_lane0, pb_hls_lword *l_lane1,
    pb_hls_lword *l_lane2, pb_hls_lword *l_lane3,
    const pb_hls_u32 *u_ptr_pool, const pb_hls_u32 *u_pack_ptr_pool,
    pb_hls_lword *u_lane0, pb_hls_lword *u_lane1,
    pb_hls_lword *u_lane2, pb_hls_lword *u_lane3,
    pb_hls_u32 &status)
{
#pragma HLS INLINE off
    status = PB_HLS_OK;
    if (!pb_global_valid_desc(desc[cmd.a_matrix],matrix_count,cmd.a_matrix) ||
        !pb_global_valid_desc(desc[cmd.l_matrix],matrix_count,cmd.l_matrix) ||
        !pb_global_valid_desc(desc[cmd.u_matrix],matrix_count,cmd.u_matrix)) {
        status = PB_HLS_BAD_SIZE;
        return;
    }
    const pb_global_matrix_desc &a = desc[cmd.a_matrix];
    const pb_global_matrix_desc &l = desc[cmd.l_matrix];
    const pb_global_matrix_desc &u = desc[cmd.u_matrix];
    if (a.ptr_offset + a.ptr_length > PB_GLOBAL_PTR_POOL_CAP ||
        a.pack_ptr_offset + a.pack_ptr_length > PB_GLOBAL_PACK_POOL_CAP ||
        a.lane_offset + a.lane_length > PB_GLOBAL_LANE_POOL_CAP ||
        l.ptr_offset + l.ptr_length > PB_GLOBAL_PTR_POOL_CAP ||
        l.pack_ptr_offset + l.pack_ptr_length > PB_GLOBAL_PACK_POOL_CAP ||
        l.lane_offset + l.lane_length > PB_GLOBAL_LANE_POOL_CAP ||
        u.ptr_offset + u.ptr_length > PB_GLOBAL_PTR_POOL_CAP ||
        u.pack_ptr_offset + u.pack_ptr_length > PB_GLOBAL_PACK_POOL_CAP ||
        u.lane_offset + u.lane_length > PB_GLOBAL_LANE_POOL_CAP) {
        status = PB_HLS_BAD_SIZE;
        return;
    }
    pb_hybrid_worker_dispatch(
        cmd.pe_id,cmd.kind,
        a_ptr_pool+a.ptr_offset,a_pack_ptr_pool+a.pack_ptr_offset,
        a_lane0+a.lane_offset,a_lane1+a.lane_offset,
        a_lane2+a.lane_offset,a_lane3+a.lane_offset,
        l_ptr_pool+l.ptr_offset,l_pack_ptr_pool+l.pack_ptr_offset,
        l_lane0+l.lane_offset,l_lane1+l.lane_offset,
        l_lane2+l.lane_offset,l_lane3+l.lane_offset,
        u_ptr_pool+u.ptr_offset,u_pack_ptr_pool+u.pack_ptr_offset,
        u_lane0+u.lane_offset,u_lane1+u.lane_offset,
        u_lane2+u.lane_offset,u_lane3+u.lane_offset,
        cmd.a_rows,cmd.a_cols,cmd.shared_dim,cmd.pivot_eps,status);
}

static pb_hls_u64 pb_global_work_cycles(const pb_global_worker_cmd &cmd)
{
    const pb_hls_u64 m=cmd.a_rows,n=cmd.a_cols,k=cmd.shared_dim;
    if (cmd.kind==PB_LU_SHARED_GETRF) return m*m*m+1U;
    if (cmd.kind==PB_LU_SHARED_GESSM || cmd.kind==PB_LU_SHARED_TSTRF)
        return m*n*k+1U;
    return 2U*m*n*k+1U;
}

static void pb_global_done_error(const pb_global_worker_cmd &cmd,
                                 pb_hls_u32 status,
                                 hls::stream<pb_hybrid_worker_done> &out)
{
    pb_hybrid_worker_done d={};
    d.task_id=cmd.task_id; d.pe_id=cmd.pe_id; d.kind=cmd.kind;
    d.status=status; d.cycles=0U; out.write(d);
}

static void pb_global_worker_loop(
    hls::stream<pb_global_worker_cmd> &cmd_fifo,
    hls::stream<pb_hybrid_worker_done> &done_fifo,
    pb_hls_u32 expected_pe,
    const pb_global_matrix_desc desc[PB_GLOBAL_MAX_MATRICES],
    pb_hls_u32 matrix_count,
    const pb_hls_u32 *a_ptr_pool, const pb_hls_u32 *a_pack_ptr_pool,
    pb_hls_lword *a_lane0, pb_hls_lword *a_lane1,
    pb_hls_lword *a_lane2, pb_hls_lword *a_lane3,
    const pb_hls_u32 *l_ptr_pool, const pb_hls_u32 *l_pack_ptr_pool,
    pb_hls_lword *l_lane0, pb_hls_lword *l_lane1,
    pb_hls_lword *l_lane2, pb_hls_lword *l_lane3,
    const pb_hls_u32 *u_ptr_pool, const pb_hls_u32 *u_pack_ptr_pool,
    pb_hls_lword *u_lane0, pb_hls_lword *u_lane1,
    pb_hls_lword *u_lane2, pb_hls_lword *u_lane3)
{
#pragma HLS INLINE off
    for (pb_hls_u32 iter=0U; iter<PB_GLOBAL_MAX_CYCLES; ++iter) {
#pragma HLS PIPELINE II=1
        pb_global_worker_cmd cmd;
        if (!cmd_fifo.read_nb(cmd)) continue;
        if (cmd.task_id==PB_GLOBAL_NO_TASK) {
            pb_hybrid_worker_done stop={}; stop.task_id=PB_GLOBAL_NO_TASK;
            stop.pe_id=expected_pe; done_fifo.write(stop); return;
        }
        const bool kind_ok = expected_pe < 4U ? cmd.kind <= PB_LU_SHARED_TSTRF :
                                                cmd.kind == PB_LU_SHARED_SSSSM;
        if (cmd.pe_id != expected_pe || !kind_ok) {
            pb_global_done_error(cmd,PB_HLS_BAD_SIZE,done_fifo); continue;
        }
        pb_hls_u32 kernel_status=PB_HLS_OK;
        pb_global_dispatch(cmd,desc,matrix_count,
                           a_ptr_pool,a_pack_ptr_pool,a_lane0,a_lane1,a_lane2,a_lane3,
                           l_ptr_pool,l_pack_ptr_pool,l_lane0,l_lane1,l_lane2,l_lane3,
                           u_ptr_pool,u_pack_ptr_pool,u_lane0,u_lane1,u_lane2,u_lane3,
                           kernel_status);
        pb_hybrid_worker_done done={}; done.task_id=cmd.task_id;
        done.pe_id=cmd.pe_id; done.kind=cmd.kind; done.status=kernel_status;
        done.cycles=kernel_status==PB_HLS_OK ? pb_global_work_cycles(cmd) : 0U;
        done_fifo.write(done);
    }
}

/* A global DDR pool has one logical owner in the synthesized dataflow graph.
 * The command arbiter below preserves the PE id in each descriptor, but
 * serializes the actual pool access.  This is deliberate: eight DATAFLOW
 * processes cannot legally share one AXI master in Vitis HLS.  The next
 * optimization step can replace this owner with an explicit AXI arbiter or
 * banked pool without changing the descriptor ABI. */
static void pb_global_command_arbiter(
    hls::stream<pb_global_worker_cmd> &lu0,
    hls::stream<pb_global_worker_cmd> &lu1,
    hls::stream<pb_global_worker_cmd> &lu2,
    hls::stream<pb_global_worker_cmd> &lu3,
    hls::stream<pb_global_worker_cmd> &ss0,
    hls::stream<pb_global_worker_cmd> &ss1,
    hls::stream<pb_global_worker_cmd> &ss2,
    hls::stream<pb_global_worker_cmd> &ss3,
    hls::stream<pb_global_worker_cmd> &out)
{
#pragma HLS INLINE off
    bool ended[8]={false,false,false,false,false,false,false,false};
    pb_hls_u32 end_count=0U;
    for (pb_hls_u32 cycle=0U; cycle<PB_GLOBAL_MAX_CYCLES && end_count<8U; ++cycle) {
#pragma HLS PIPELINE II=1
        if (!ended[0] && !lu0.empty()) { pb_global_worker_cmd c=lu0.read(); if(c.task_id==PB_GLOBAL_NO_TASK){ended[0]=true;++end_count;} else out.write(c); }
        if (!ended[1] && !lu1.empty()) { pb_global_worker_cmd c=lu1.read(); if(c.task_id==PB_GLOBAL_NO_TASK){ended[1]=true;++end_count;} else out.write(c); }
        if (!ended[2] && !lu2.empty()) { pb_global_worker_cmd c=lu2.read(); if(c.task_id==PB_GLOBAL_NO_TASK){ended[2]=true;++end_count;} else out.write(c); }
        if (!ended[3] && !lu3.empty()) { pb_global_worker_cmd c=lu3.read(); if(c.task_id==PB_GLOBAL_NO_TASK){ended[3]=true;++end_count;} else out.write(c); }
        if (!ended[4] && !ss0.empty()) { pb_global_worker_cmd c=ss0.read(); if(c.task_id==PB_GLOBAL_NO_TASK){ended[4]=true;++end_count;} else out.write(c); }
        if (!ended[5] && !ss1.empty()) { pb_global_worker_cmd c=ss1.read(); if(c.task_id==PB_GLOBAL_NO_TASK){ended[5]=true;++end_count;} else out.write(c); }
        if (!ended[6] && !ss2.empty()) { pb_global_worker_cmd c=ss2.read(); if(c.task_id==PB_GLOBAL_NO_TASK){ended[6]=true;++end_count;} else out.write(c); }
        if (!ended[7] && !ss3.empty()) { pb_global_worker_cmd c=ss3.read(); if(c.task_id==PB_GLOBAL_NO_TASK){ended[7]=true;++end_count;} else out.write(c); }
    }
    if (end_count==8U) { pb_global_worker_cmd stop={}; stop.task_id=PB_GLOBAL_NO_TASK; out.write(stop); }
}

static void pb_global_pooled_worker_loop(
    hls::stream<pb_global_worker_cmd> &cmd_fifo,
    hls::stream<pb_hybrid_worker_done> &done_fifo,
    const pb_global_matrix_desc desc[PB_GLOBAL_MAX_MATRICES],
    pb_hls_u32 matrix_count,
    const pb_hls_u32 *a_ptr_pool, const pb_hls_u32 *a_pack_ptr_pool,
    pb_hls_lword *a_lane0, pb_hls_lword *a_lane1,
    pb_hls_lword *a_lane2, pb_hls_lword *a_lane3,
    const pb_hls_u32 *l_ptr_pool, const pb_hls_u32 *l_pack_ptr_pool,
    pb_hls_lword *l_lane0, pb_hls_lword *l_lane1,
    pb_hls_lword *l_lane2, pb_hls_lword *l_lane3,
    const pb_hls_u32 *u_ptr_pool, const pb_hls_u32 *u_pack_ptr_pool,
    pb_hls_lword *u_lane0, pb_hls_lword *u_lane1,
    pb_hls_lword *u_lane2, pb_hls_lword *u_lane3)
{
#pragma HLS INLINE off
    for (pb_hls_u32 iter=0U; iter<PB_GLOBAL_MAX_CYCLES; ++iter) {
#pragma HLS PIPELINE II=1
        pb_global_worker_cmd cmd;
        if (!cmd_fifo.read_nb(cmd)) continue;
        if (cmd.task_id==PB_GLOBAL_NO_TASK) {
            pb_hybrid_worker_done stop={}; stop.task_id=PB_GLOBAL_NO_TASK; done_fifo.write(stop); return;
        }
        pb_hls_u32 kernel_status=PB_HLS_OK;
        if (cmd.pe_id>=PB_GLOBAL_PES || !pb_global_valid_kind(cmd.kind)) kernel_status=PB_HLS_BAD_SIZE;
        else pb_global_dispatch(cmd,desc,matrix_count,
                                a_ptr_pool,a_pack_ptr_pool,a_lane0,a_lane1,a_lane2,a_lane3,
                                l_ptr_pool,l_pack_ptr_pool,l_lane0,l_lane1,l_lane2,l_lane3,
                                u_ptr_pool,u_pack_ptr_pool,u_lane0,u_lane1,u_lane2,u_lane3,
                                kernel_status);
        pb_hybrid_worker_done done={}; done.task_id=cmd.task_id; done.pe_id=cmd.pe_id; done.kind=cmd.kind;
        done.status=kernel_status; done.cycles=kernel_status==PB_HLS_OK ? pb_global_work_cycles(cmd) : 0U; done_fifo.write(done);
    }
}

static void pb_global_merge_done(
    hls::stream<pb_hybrid_worker_done> &d0,
    hls::stream<pb_hybrid_worker_done> &d1,
    hls::stream<pb_hybrid_worker_done> &d2,
    hls::stream<pb_hybrid_worker_done> &d3,
    hls::stream<pb_hybrid_worker_done> &d4,
    hls::stream<pb_hybrid_worker_done> &d5,
    hls::stream<pb_hybrid_worker_done> &d6,
    hls::stream<pb_hybrid_worker_done> &d7,
    hls::stream<pb_hybrid_worker_done> &out)
{
#pragma HLS INLINE off
    bool ended[8]={false,false,false,false,false,false,false,false};
    pb_hls_u32 count=0U;
    while (count<8U) {
        if (!ended[0] && !d0.empty()) { pb_hybrid_worker_done d=d0.read(); if (d.task_id==PB_GLOBAL_NO_TASK) { ended[0]=true; ++count; } else out.write(d); }
        if (!ended[1] && !d1.empty()) { pb_hybrid_worker_done d=d1.read(); if (d.task_id==PB_GLOBAL_NO_TASK) { ended[1]=true; ++count; } else out.write(d); }
        if (!ended[2] && !d2.empty()) { pb_hybrid_worker_done d=d2.read(); if (d.task_id==PB_GLOBAL_NO_TASK) { ended[2]=true; ++count; } else out.write(d); }
        if (!ended[3] && !d3.empty()) { pb_hybrid_worker_done d=d3.read(); if (d.task_id==PB_GLOBAL_NO_TASK) { ended[3]=true; ++count; } else out.write(d); }
        if (!ended[4] && !d4.empty()) { pb_hybrid_worker_done d=d4.read(); if (d.task_id==PB_GLOBAL_NO_TASK) { ended[4]=true; ++count; } else out.write(d); }
        if (!ended[5] && !d5.empty()) { pb_hybrid_worker_done d=d5.read(); if (d.task_id==PB_GLOBAL_NO_TASK) { ended[5]=true; ++count; } else out.write(d); }
        if (!ended[6] && !d6.empty()) { pb_hybrid_worker_done d=d6.read(); if (d.task_id==PB_GLOBAL_NO_TASK) { ended[6]=true; ++count; } else out.write(d); }
        if (!ended[7] && !d7.empty()) { pb_hybrid_worker_done d=d7.read(); if (d.task_id==PB_GLOBAL_NO_TASK) { ended[7]=true; ++count; } else out.write(d); }
    }
}

static void pb_global_send(pb_hls_u32 pe, const pb_global_worker_cmd &cmd,
    hls::stream<pb_global_worker_cmd> &lu0,
    hls::stream<pb_global_worker_cmd> &lu1,
    hls::stream<pb_global_worker_cmd> &lu2,
    hls::stream<pb_global_worker_cmd> &lu3,
    hls::stream<pb_global_worker_cmd> &ss0,
    hls::stream<pb_global_worker_cmd> &ss1,
    hls::stream<pb_global_worker_cmd> &ss2,
    hls::stream<pb_global_worker_cmd> &ss3)
{
    if (pe==0U) lu0.write(cmd); else if (pe==1U) lu1.write(cmd);
    else if (pe==2U) lu2.write(cmd); else if (pe==3U) lu3.write(cmd);
    else if (pe==4U) ss0.write(cmd); else if (pe==5U) ss1.write(cmd);
    else if (pe==6U) ss2.write(cmd); else ss3.write(cmd);
}

static void pb_global_scheduler(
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
    hls::stream<pb_global_worker_cmd> &lu0,
    hls::stream<pb_global_worker_cmd> &lu1,
    hls::stream<pb_global_worker_cmd> &lu2,
    hls::stream<pb_global_worker_cmd> &lu3,
    hls::stream<pb_global_worker_cmd> &ss0,
    hls::stream<pb_global_worker_cmd> &ss1,
    hls::stream<pb_global_worker_cmd> &ss2,
    hls::stream<pb_global_worker_cmd> &ss3,
    hls::stream<pb_hybrid_worker_done> &done_fifo,
    pb_hls_u32 issue_order[PB_GLOBAL_MAX_TASKS],
    pb_hls_u32 issue_pe[PB_GLOBAL_MAX_TASKS],
    pb_hls_u32 completion_order[PB_GLOBAL_MAX_TASKS],
    pb_hls_u32 completion_pe[PB_GLOBAL_MAX_TASKS],
    pb_hls_u32 completion_kind[PB_GLOBAL_MAX_TASKS],
    pb_hls_u64 completion_cycles[PB_GLOBAL_MAX_TASKS],
    pb_hls_u32 &issued_count, pb_hls_u32 &completed_count,
    pb_hls_u32 &max_inflight, pb_hls_u32 &reissued,
    pb_hls_u64 &total_work, pb_hls_u32 &errors, pb_hls_u32 &status)
{
#pragma HLS INLINE off
    pb_global_worker_cmd task_cmd[PB_GLOBAL_MAX_TASKS];
    for (pb_hls_u32 i=0U;i<PB_GLOBAL_MAX_TASKS;++i) {
#pragma HLS PIPELINE II=1
        task_cmd[i]={};
        task_cmd[i].task_id=i;
        task_cmd[i].kind=task_kind[i];
        task_cmd[i].a_matrix=task_a_matrix[i];
        task_cmd[i].l_matrix=task_l_matrix[i];
        task_cmd[i].u_matrix=task_u_matrix[i];
        task_cmd[i].a_rows=task_a_rows[i];
        task_cmd[i].a_cols=task_a_cols[i];
        task_cmd[i].shared_dim=task_shared_dim[i];
        task_cmd[i].pivot_eps=task_pivot_eps[i];
    }
    pb_hls_u32 state[PB_GLOBAL_MAX_TASKS],remaining[PB_GLOBAL_MAX_TASKS];
    pb_hls_u32 pe_task[PB_GLOBAL_PES],pe_busy[PB_GLOBAL_PES];
    pb_hls_u32 target_owner[PB_GLOBAL_MAX_MATRICES];
#pragma HLS ARRAY_PARTITION variable=pe_task complete
#pragma HLS ARRAY_PARTITION variable=pe_busy complete
    issued_count=0U; completed_count=0U; max_inflight=0U; reissued=0U;
    total_work=0U; errors=0U; status=PB_HY_FIFO_OK;
    if (task_count==0U || task_count>PB_GLOBAL_MAX_TASKS) {
        status=PB_HY_FIFO_BAD_SIZE; return;
    }
    const pb_hls_u32 edge_count=successor_ptr[task_count];
    if (edge_count>PB_GLOBAL_MAX_EDGES) { status=PB_HY_FIFO_BAD_SIZE; return; }
    for (pb_hls_u32 i=0U;i<task_count;++i) {
#pragma HLS PIPELINE II=1
        remaining[i]=dependency_count[i];
        state[i]=remaining[i]==0U?PB_G_READY:PB_G_BLOCKED;
        if (!pb_global_valid_kind(task_cmd[i].kind)) { ++errors; status=PB_HY_FIFO_PROTOCOL; }
    }
    for (pb_hls_u32 p=0U;p<PB_GLOBAL_PES;++p) { pe_task[p]=PB_GLOBAL_NO_TASK; pe_busy[p]=0U; }
    for (pb_hls_u32 m=0U;m<PB_GLOBAL_MAX_MATRICES;++m) {
#pragma HLS PIPELINE II=1
        target_owner[m]=PB_GLOBAL_NO_TASK;
    }
    if (status!=PB_HY_FIFO_OK) return;
    bool stop_sent=false;
    for (pb_hls_u32 cycle=0U; cycle<PB_GLOBAL_MAX_CYCLES && completed_count<task_count; ++cycle) {
#pragma HLS PIPELINE II=1
        for (pb_hls_u32 drain=0U;drain<PB_GLOBAL_PES;++drain) {
            pb_hybrid_worker_done done;
            if (!done_fifo.read_nb(done)) break;
            if (done.pe_id>=PB_GLOBAL_PES || done.task_id>=task_count ||
                pe_task[done.pe_id]!=done.task_id || state[done.task_id]!=PB_G_INFLIGHT ||
                done.kind!=task_cmd[done.task_id].kind || done.status!=PB_HLS_OK) {
                ++errors; status=PB_HY_FIFO_PROTOCOL; continue;
            }
            const pb_hls_u32 task=done.task_id;
            state[task]=PB_G_DONE; pe_task[done.pe_id]=PB_GLOBAL_NO_TASK; pe_busy[done.pe_id]=0U;
            const pb_hls_u32 target=task_cmd[task].a_matrix;
            if (target>=PB_GLOBAL_MAX_MATRICES || target_owner[target]!=task) {
                ++errors; status=PB_HY_FIFO_PROTOCOL; continue;
            }
            target_owner[target]=PB_GLOBAL_NO_TASK;
            completion_order[completed_count]=task; completion_pe[completed_count]=done.pe_id;
            completion_kind[completed_count]=done.kind; completion_cycles[completed_count]=done.cycles;
            total_work+=done.cycles; ++completed_count;
            const pb_hls_u32 begin=successor_ptr[task], end=successor_ptr[task+1U];
            if (end<begin || end>edge_count) { ++errors; status=PB_HY_FIFO_BAD_GRAPH; continue; }
            for (pb_hls_u32 e=begin;e<end;++e) {
#pragma HLS PIPELINE II=1
                const pb_hls_u32 s=successor_idx[e];
                if (s>=task_count || remaining[s]==0U) { ++errors; status=PB_HY_FIFO_BAD_GRAPH; }
                else { --remaining[s]; if (remaining[s]==0U) state[s]=PB_G_READY; }
            }
        }
        for (pb_hls_u32 task=0U;task<task_count;++task) {
#pragma HLS PIPELINE II=1
            if (state[task]!=PB_G_READY) continue;
            const pb_hls_u32 target=task_cmd[task].a_matrix;
            if (target>=PB_GLOBAL_MAX_MATRICES) {
                ++errors; status=PB_HY_FIFO_BAD_SIZE; continue;
            }
            if (target_owner[target]!=PB_GLOBAL_NO_TASK) continue;
            const pb_hls_u32 base=task_cmd[task].kind==PB_LU_SHARED_SSSSM?PB_GLOBAL_SSSSM_BASE:0U;
            const pb_hls_u32 limit=task_cmd[task].kind==PB_LU_SHARED_SSSSM?PB_GLOBAL_PES:PB_GLOBAL_LU_PES;
            pb_hls_u32 chosen=PB_GLOBAL_NO_TASK;
            for (pb_hls_u32 p=base;p<limit;++p) {
#pragma HLS UNROLL
                if (chosen==PB_GLOBAL_NO_TASK && !pe_busy[p]) chosen=p;
            }
            if (chosen==PB_GLOBAL_NO_TASK) continue;
            pb_global_worker_cmd cmd=task_cmd[task]; cmd.task_id=task; cmd.pe_id=chosen;
            pb_global_send(chosen,cmd,lu0,lu1,lu2,lu3,ss0,ss1,ss2,ss3);
            state[task]=PB_G_INFLIGHT; pe_task[chosen]=task; pe_busy[chosen]=1U;
            target_owner[target]=task;
            issue_order[issued_count]=task; issue_pe[issued_count]=chosen; ++issued_count;
            if (issued_count>PB_GLOBAL_PES && completed_count<issued_count) ++reissued;
        }
        const pb_hls_u32 inflight=issued_count-completed_count; if (inflight>max_inflight) max_inflight=inflight;
        if (!stop_sent && issued_count==task_count) {
            pb_global_worker_cmd stop={}; stop.task_id=PB_GLOBAL_NO_TASK;
            for (pb_hls_u32 p=0U;p<PB_GLOBAL_PES;++p) { stop.pe_id=p; pb_global_send(p,stop,lu0,lu1,lu2,lu3,ss0,ss1,ss2,ss3); }
            stop_sent=true;
        }
    }
    if (completed_count!=task_count && status==PB_HY_FIFO_OK) { status=PB_HY_FIFO_DEADLOCK; ++errors; }
}

static void pb_global_scheduler_csim(
    const pb_global_worker_cmd task_cmd[PB_GLOBAL_MAX_TASKS],
    const pb_hls_u32 dependency_count[PB_GLOBAL_MAX_TASKS],
    const pb_hls_u32 successor_ptr[PB_GLOBAL_MAX_TASKS+1U],
    const pb_hls_u32 successor_idx[PB_GLOBAL_MAX_EDGES], pb_hls_u32 task_count,
    const pb_global_matrix_desc desc[PB_GLOBAL_MAX_MATRICES], pb_hls_u32 matrix_count,
    const pb_hls_u32 *a_ptr_pool,const pb_hls_u32 *a_pack_pool,pb_hls_lword *a_lane0,pb_hls_lword *a_lane1,pb_hls_lword *a_lane2,pb_hls_lword *a_lane3,
    const pb_hls_u32 *l_ptr_pool,const pb_hls_u32 *l_pack_pool,pb_hls_lword *l_lane0,pb_hls_lword *l_lane1,pb_hls_lword *l_lane2,pb_hls_lword *l_lane3,
    const pb_hls_u32 *u_ptr_pool,const pb_hls_u32 *u_pack_pool,pb_hls_lword *u_lane0,pb_hls_lword *u_lane1,pb_hls_lword *u_lane2,pb_hls_lword *u_lane3,
    pb_hls_u32 issue_order[PB_GLOBAL_MAX_TASKS],pb_hls_u32 issue_pe[PB_GLOBAL_MAX_TASKS],pb_hls_u32 completion_order[PB_GLOBAL_MAX_TASKS],pb_hls_u32 completion_pe[PB_GLOBAL_MAX_TASKS],pb_hls_u32 completion_kind[PB_GLOBAL_MAX_TASKS],pb_hls_u64 completion_cycles[PB_GLOBAL_MAX_TASKS],pb_hls_u32 &issued,pb_hls_u32 &completed,pb_hls_u32 &max_inflight,pb_hls_u32 &reissued,pb_hls_u64 &total_work,pb_hls_u32 &errors,pb_hls_u32 &status)
{
    pb_hls_u32 state[PB_GLOBAL_MAX_TASKS],rem[PB_GLOBAL_MAX_TASKS],pe_task[PB_GLOBAL_PES];
    pb_hls_u32 target_owner[PB_GLOBAL_MAX_MATRICES];
    pb_hybrid_worker_done pending[PB_GLOBAL_PES];
    bool pending_valid[PB_GLOBAL_PES];
    pb_hls_u32 pending_ready_cycle[PB_GLOBAL_PES];
    issued=completed=max_inflight=reissued=errors=0U; total_work=0U; status=PB_HY_FIFO_OK;
    if (task_count==0U || task_count>PB_GLOBAL_MAX_TASKS || successor_ptr[task_count]>PB_GLOBAL_MAX_EDGES) { status=PB_HY_FIFO_BAD_SIZE; return; }
    for(pb_hls_u32 i=0U;i<task_count;++i){state[i]=(rem[i]=dependency_count[i])==0U?PB_G_READY:PB_G_BLOCKED;}
    for(pb_hls_u32 p=0U;p<PB_GLOBAL_PES;++p){
        pe_task[p]=PB_GLOBAL_NO_TASK;
        pending_valid[p]=false;
        pending_ready_cycle[p]=0U;
    }
    for(pb_hls_u32 m=0U;m<PB_GLOBAL_MAX_MATRICES;++m)
        target_owner[m]=PB_GLOBAL_NO_TASK;
    /* C simulation executes a kernel call synchronously, but completion is
     * deliberately consumed on the next scheduler cycle.  This preserves
     * the command/done protocol and exposes independent tasks concurrently
     * in flight (for example GESSM and TSTRF in a 2x2 block LU DAG). */
    for(pb_hls_u32 cycle=0U;cycle<PB_GLOBAL_MAX_CYCLES && completed<task_count;++cycle){
        bool progress=false;
        for(pb_hls_u32 pe=0U;pe<PB_GLOBAL_PES;++pe){
            if(!pending_valid[pe] || pending_ready_cycle[pe]>cycle)continue;
            const pb_hybrid_worker_done done=pending[pe];
            pending_valid[pe]=false;
            if(done.pe_id!=pe || done.task_id>=task_count ||
               pe_task[pe]!=done.task_id || state[done.task_id]!=PB_G_INFLIGHT ||
               done.kind!=task_cmd[done.task_id].kind){
                ++errors;status=PB_HY_FIFO_PROTOCOL;return;
            }
            if(done.status!=PB_HLS_OK){
                ++errors;status=PB_HY_FIFO_PROTOCOL;return;
            }
            const pb_hls_u32 task=done.task_id;
            completion_order[completed]=task;
            completion_pe[completed]=pe;
            completion_kind[completed]=done.kind;
            completion_cycles[completed]=done.cycles;
            total_work+=done.cycles;
            ++completed;
            state[task]=PB_G_DONE;
            pe_task[pe]=PB_GLOBAL_NO_TASK;
            const pb_hls_u32 target=task_cmd[task].a_matrix;
            if(target>=matrix_count || target_owner[target]!=task){
                ++errors;status=PB_HY_FIFO_PROTOCOL;return;
            }
            target_owner[target]=PB_GLOBAL_NO_TASK;
            const pb_hls_u32 begin=successor_ptr[task],end=successor_ptr[task+1U];
            if(end<begin || end>successor_ptr[task_count]){
                ++errors;status=PB_HY_FIFO_BAD_GRAPH;return;
            }
            for(pb_hls_u32 e=begin;e<end;++e){
                const pb_hls_u32 s=successor_idx[e];
                if(s>=task_count || rem[s]==0U){
                    ++errors;status=PB_HY_FIFO_BAD_GRAPH;return;
                }
                --rem[s];
                if(rem[s]==0U)state[s]=PB_G_READY;
            }
            progress=true;
        }
        for(pb_hls_u32 i=0U;i<task_count;++i){
            if(state[i]!=PB_G_READY)continue;
            const pb_hls_u32 target=task_cmd[i].a_matrix;
            if(target>=matrix_count){++errors;status=PB_HY_FIFO_BAD_SIZE;return;}
            if(target_owner[target]!=PB_GLOBAL_NO_TASK)continue;
            const pb_hls_u32 base=task_cmd[i].kind==PB_LU_SHARED_SSSSM?4U:0U, lim=task_cmd[i].kind==PB_LU_SHARED_SSSSM?8U:4U;
            pb_hls_u32 pe=PB_GLOBAL_NO_TASK; for(pb_hls_u32 p=base;p<lim;++p)if(pe==PB_GLOBAL_NO_TASK&&pe_task[p]==PB_GLOBAL_NO_TASK)pe=p;
            if(pe==PB_GLOBAL_NO_TASK)continue;
            pb_global_worker_cmd cmd=task_cmd[i];cmd.task_id=i;cmd.pe_id=pe;state[i]=PB_G_INFLIGHT;pe_task[pe]=i;target_owner[target]=i;
            if(issued>completed)++reissued;
            issue_order[issued]=i;issue_pe[issued]=pe;++issued;progress=true;
            pb_hls_u32 ks=PB_HLS_OK;pb_global_dispatch(cmd,desc,matrix_count,
                a_ptr_pool,a_pack_pool,a_lane0,a_lane1,a_lane2,a_lane3,
                l_ptr_pool,l_pack_pool,l_lane0,l_lane1,l_lane2,l_lane3,
                u_ptr_pool,u_pack_pool,u_lane0,u_lane1,u_lane2,u_lane3,ks);
            pending[pe].task_id=i;
            pending[pe].pe_id=pe;
            pending[pe].kind=cmd.kind;
            pending[pe].status=ks;
            pending[pe].cycles=ks==PB_HLS_OK?pb_global_work_cycles(cmd):0U;
            pending_valid[pe]=true;
            pending_ready_cycle[pe]=cycle+1U;
        }
        const pb_hls_u32 inflight=issued-completed;
        if(inflight>max_inflight)max_inflight=inflight;
        if(!progress && inflight==0U){status=PB_HY_FIFO_DEADLOCK;++errors;return;}
    }
    if(completed!=task_count && status==PB_HY_FIFO_OK){
        status=PB_HY_FIFO_DEADLOCK;++errors;
    }
}

extern "C" void pb_hybrid_global_dependency_pool_stream_flat(
    const pb_hls_u32 task_kind[PB_GLOBAL_MAX_TASKS],const pb_hls_u32 task_a_matrix[PB_GLOBAL_MAX_TASKS],const pb_hls_u32 task_l_matrix[PB_GLOBAL_MAX_TASKS],const pb_hls_u32 task_u_matrix[PB_GLOBAL_MAX_TASKS],const pb_hls_u32 task_a_rows[PB_GLOBAL_MAX_TASKS],const pb_hls_u32 task_a_cols[PB_GLOBAL_MAX_TASKS],const pb_hls_u32 task_shared_dim[PB_GLOBAL_MAX_TASKS],const pb_hls_f32 task_pivot_eps[PB_GLOBAL_MAX_TASKS],const pb_hls_u32 dependency_count[PB_GLOBAL_MAX_TASKS],const pb_hls_u32 successor_ptr[PB_GLOBAL_MAX_TASKS+1U],const pb_hls_u32 successor_idx[PB_GLOBAL_MAX_EDGES],pb_hls_u32 task_count,const pb_global_matrix_desc matrix_desc[PB_GLOBAL_MAX_MATRICES],pb_hls_u32 matrix_count,
    const pb_hls_u32 a_ptr_pool[PB_GLOBAL_PTR_POOL_CAP],const pb_hls_u32 a_pack_ptr_pool[PB_GLOBAL_PACK_POOL_CAP],pb_hls_lword a_lane0_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword a_lane1_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword a_lane2_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword a_lane3_pool[PB_GLOBAL_LANE_POOL_CAP],
    const pb_hls_u32 l_ptr_pool[PB_GLOBAL_PTR_POOL_CAP],const pb_hls_u32 l_pack_ptr_pool[PB_GLOBAL_PACK_POOL_CAP],pb_hls_lword l_lane0_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword l_lane1_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword l_lane2_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword l_lane3_pool[PB_GLOBAL_LANE_POOL_CAP],
    const pb_hls_u32 u_ptr_pool[PB_GLOBAL_PTR_POOL_CAP],const pb_hls_u32 u_pack_ptr_pool[PB_GLOBAL_PACK_POOL_CAP],pb_hls_lword u_lane0_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword u_lane1_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword u_lane2_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword u_lane3_pool[PB_GLOBAL_LANE_POOL_CAP],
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
#pragma HLS INTERFACE m_axi port=a_ptr_pool offset=slave bundle=gmem_a_meta
#pragma HLS INTERFACE m_axi port=a_pack_ptr_pool offset=slave bundle=gmem_a_meta
#pragma HLS INTERFACE m_axi port=a_lane0_pool offset=slave bundle=gmem_a0
#pragma HLS INTERFACE m_axi port=a_lane1_pool offset=slave bundle=gmem_a1
#pragma HLS INTERFACE m_axi port=a_lane2_pool offset=slave bundle=gmem_a2
#pragma HLS INTERFACE m_axi port=a_lane3_pool offset=slave bundle=gmem_a3
#pragma HLS INTERFACE m_axi port=l_ptr_pool offset=slave bundle=gmem_l_meta
#pragma HLS INTERFACE m_axi port=l_pack_ptr_pool offset=slave bundle=gmem_l_meta
#pragma HLS INTERFACE m_axi port=l_lane0_pool offset=slave bundle=gmem_l0
#pragma HLS INTERFACE m_axi port=l_lane1_pool offset=slave bundle=gmem_l1
#pragma HLS INTERFACE m_axi port=l_lane2_pool offset=slave bundle=gmem_l2
#pragma HLS INTERFACE m_axi port=l_lane3_pool offset=slave bundle=gmem_l3
#pragma HLS INTERFACE m_axi port=u_ptr_pool offset=slave bundle=gmem_u_meta
#pragma HLS INTERFACE m_axi port=u_pack_ptr_pool offset=slave bundle=gmem_u_meta
#pragma HLS INTERFACE m_axi port=u_lane0_pool offset=slave bundle=gmem_u0
#pragma HLS INTERFACE m_axi port=u_lane1_pool offset=slave bundle=gmem_u1
#pragma HLS INTERFACE m_axi port=u_lane2_pool offset=slave bundle=gmem_u2
#pragma HLS INTERFACE m_axi port=u_lane3_pool offset=slave bundle=gmem_u3
#pragma HLS INTERFACE m_axi port=issue_order offset=slave bundle=gmem_event
#pragma HLS INTERFACE m_axi port=issue_pe offset=slave bundle=gmem_event
#pragma HLS INTERFACE m_axi port=completion_order offset=slave bundle=gmem_event
#pragma HLS INTERFACE m_axi port=completion_pe offset=slave bundle=gmem_event
#pragma HLS INTERFACE m_axi port=completion_kind offset=slave bundle=gmem_event
#pragma HLS INTERFACE m_axi port=completion_cycles offset=slave bundle=gmem_event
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
#ifndef __SYNTHESIS__
    pb_global_worker_cmd cmd[PB_GLOBAL_MAX_TASKS];
    for(pb_hls_u32 i=0U;i<PB_GLOBAL_MAX_TASKS;++i){cmd[i]={};cmd[i].task_id=i;cmd[i].kind=task_kind[i];cmd[i].a_matrix=task_a_matrix[i];cmd[i].l_matrix=task_l_matrix[i];cmd[i].u_matrix=task_u_matrix[i];cmd[i].a_rows=task_a_rows[i];cmd[i].a_cols=task_a_cols[i];cmd[i].shared_dim=task_shared_dim[i];cmd[i].pivot_eps=task_pivot_eps[i];}
    pb_global_scheduler_csim(cmd,dependency_count,successor_ptr,successor_idx,task_count,matrix_desc,matrix_count,
        a_ptr_pool,a_pack_ptr_pool,a_lane0_pool,a_lane1_pool,a_lane2_pool,a_lane3_pool,
        l_ptr_pool,l_pack_ptr_pool,l_lane0_pool,l_lane1_pool,l_lane2_pool,l_lane3_pool,
        u_ptr_pool,u_pack_ptr_pool,u_lane0_pool,u_lane1_pool,u_lane2_pool,u_lane3_pool,
        issue_order,issue_pe,completion_order,completion_pe,completion_kind,completion_cycles,issued_count,completed_count,max_inflight,reissued_while_active,total_work_cycles,protocol_errors,status); return;
#else
    hls::stream<pb_global_worker_cmd> lu0,lu1,lu2,lu3,ss0,ss1,ss2,ss3,pooled_cmd;
    hls::stream<pb_hybrid_worker_done> done;
#pragma HLS STREAM variable=lu0 depth=PB_GLOBAL_FIFO_DEPTH
#pragma HLS STREAM variable=lu1 depth=PB_GLOBAL_FIFO_DEPTH
#pragma HLS STREAM variable=lu2 depth=PB_GLOBAL_FIFO_DEPTH
#pragma HLS STREAM variable=lu3 depth=PB_GLOBAL_FIFO_DEPTH
#pragma HLS STREAM variable=ss0 depth=PB_GLOBAL_FIFO_DEPTH
#pragma HLS STREAM variable=ss1 depth=PB_GLOBAL_FIFO_DEPTH
#pragma HLS STREAM variable=ss2 depth=PB_GLOBAL_FIFO_DEPTH
#pragma HLS STREAM variable=ss3 depth=PB_GLOBAL_FIFO_DEPTH
#pragma HLS STREAM variable=pooled_cmd depth=PB_GLOBAL_FIFO_DEPTH
#pragma HLS STREAM variable=done depth=PB_GLOBAL_FIFO_DEPTH
#pragma HLS DATAFLOW
    pb_global_command_arbiter(lu0,lu1,lu2,lu3,ss0,ss1,ss2,ss3,pooled_cmd);
    pb_global_pooled_worker_loop(pooled_cmd,done,matrix_desc,matrix_count,
        a_ptr_pool,a_pack_ptr_pool,a_lane0_pool,a_lane1_pool,a_lane2_pool,a_lane3_pool,
        l_ptr_pool,l_pack_ptr_pool,l_lane0_pool,l_lane1_pool,l_lane2_pool,l_lane3_pool,
        u_ptr_pool,u_pack_ptr_pool,u_lane0_pool,u_lane1_pool,u_lane2_pool,u_lane3_pool);
    pb_global_scheduler(task_kind,task_a_matrix,task_l_matrix,task_u_matrix,
        task_a_rows,task_a_cols,task_shared_dim,task_pivot_eps,
        dependency_count,successor_ptr,successor_idx,task_count,
        lu0,lu1,lu2,lu3,ss0,ss1,ss2,ss3,done,
        issue_order,issue_pe,completion_order,completion_pe,completion_kind,
        completion_cycles,issued_count,completed_count,max_inflight,
        reissued_while_active,total_work_cycles,protocol_errors,status);
#endif
}

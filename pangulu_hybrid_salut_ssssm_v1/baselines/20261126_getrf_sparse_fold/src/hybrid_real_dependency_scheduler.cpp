#include "hybrid_real_dependency_scheduler.h"
#include "hybrid_event_fifo_scheduler.h"
#include "hybrid_worker_pool.h"

#define PB_REAL_MAX_TASKS 64U
#define PB_REAL_MAX_EDGES 256U
#define PB_REAL_PES 8U
#define PB_REAL_LU_PES 4U
#define PB_REAL_SSSSM_BASE 4U
#define PB_REAL_FIFO_DEPTH 8U
#define PB_REAL_MAX_CYCLES 16384U
#define PB_REAL_NO_TASK 0xffffffffU

enum pb_real_state {
    PB_REAL_BLOCKED = 0U,
    PB_REAL_READY = 1U,
    PB_REAL_INFLIGHT = 2U,
    PB_REAL_COMPLETE = 3U
};

static bool pb_real_valid_kind(pb_hls_u32 kind)
{
    return kind <= PB_LU_SHARED_SSSSM;
}

static bool pb_real_is_ssssm(pb_hls_u32 kind)
{
    return kind == PB_LU_SHARED_SSSSM;
}

static void pb_real_send_cmd(
    pb_hls_u32 pe,
    const pb_hybrid_worker_cmd &cmd,
    hls::stream<pb_hybrid_worker_cmd> &lu0,
    hls::stream<pb_hybrid_worker_cmd> &lu1,
    hls::stream<pb_hybrid_worker_cmd> &lu2,
    hls::stream<pb_hybrid_worker_cmd> &lu3,
    hls::stream<pb_hybrid_worker_cmd> &ss0,
    hls::stream<pb_hybrid_worker_cmd> &ss1,
    hls::stream<pb_hybrid_worker_cmd> &ss2,
    hls::stream<pb_hybrid_worker_cmd> &ss3)
{
    if (pe == 0U) lu0.write(cmd);
    else if (pe == 1U) lu1.write(cmd);
    else if (pe == 2U) lu2.write(cmd);
    else if (pe == 3U) lu3.write(cmd);
    else if (pe == 4U) ss0.write(cmd);
    else if (pe == 5U) ss1.write(cmd);
    else if (pe == 6U) ss2.write(cmd);
    else if (pe == 7U) ss3.write(cmd);
}

static void pb_real_scheduler_core(
    const pb_hybrid_worker_cmd task_cmd[64],
    const pb_hls_u32 dependency_count[64],
    const pb_hls_u32 successor_ptr[65],
    const pb_hls_u32 successor_idx[256],
    pb_hls_u32 task_count,
    hls::stream<pb_hybrid_worker_cmd> &lu0,
    hls::stream<pb_hybrid_worker_cmd> &lu1,
    hls::stream<pb_hybrid_worker_cmd> &lu2,
    hls::stream<pb_hybrid_worker_cmd> &lu3,
    hls::stream<pb_hybrid_worker_cmd> &ss0,
    hls::stream<pb_hybrid_worker_cmd> &ss1,
    hls::stream<pb_hybrid_worker_cmd> &ss2,
    hls::stream<pb_hybrid_worker_cmd> &ss3,
    hls::stream<pb_hybrid_worker_done> &done_fifo,
    pb_hls_u32 issue_order[64],
    pb_hls_u32 issue_pe[64],
    pb_hls_u32 completion_order[64],
    pb_hls_u32 completion_pe[64],
    pb_hls_u32 completion_kind[64],
    pb_hls_u64 completion_cycles[64],
    pb_hls_u32 &issued_count,
    pb_hls_u32 &completed_count,
    pb_hls_u32 &max_inflight,
    pb_hls_u32 &reissued_while_active,
    pb_hls_u64 &total_work_cycles,
    pb_hls_u32 &protocol_errors,
    pb_hls_u32 &status)
{
#pragma HLS INLINE off
    pb_hls_u32 state[PB_REAL_MAX_TASKS];
    pb_hls_u32 remaining[PB_REAL_MAX_TASKS];
    pb_hls_u32 pe_task[PB_REAL_PES];
    pb_hls_u32 pe_busy[PB_REAL_PES];
#pragma HLS ARRAY_PARTITION variable=pe_task complete
#pragma HLS ARRAY_PARTITION variable=pe_busy complete

    issued_count = 0U;
    completed_count = 0U;
    max_inflight = 0U;
    reissued_while_active = 0U;
    total_work_cycles = 0U;
    protocol_errors = 0U;
    status = PB_HY_FIFO_OK;

    if (task_count == 0U || task_count > PB_REAL_MAX_TASKS) {
        status = PB_HY_FIFO_BAD_SIZE;
        return;
    }
    const pb_hls_u32 edge_count = successor_ptr[task_count];
    if (edge_count > PB_REAL_MAX_EDGES) {
        status = PB_HY_FIFO_BAD_SIZE;
        return;
    }
    for (pb_hls_u32 task = 0U; task < task_count; ++task) {
#pragma HLS PIPELINE II=1
        remaining[task] = dependency_count[task];
        state[task] = remaining[task] == 0U ? PB_REAL_READY : PB_REAL_BLOCKED;
        if (!pb_real_valid_kind(task_cmd[task].kind)) {
            ++protocol_errors;
            status = PB_HY_FIFO_PROTOCOL;
        }
    }
    for (pb_hls_u32 pe = 0U; pe < PB_REAL_PES; ++pe) {
#pragma HLS UNROLL
        pe_task[pe] = PB_REAL_NO_TASK;
        pe_busy[pe] = 0U;
    }
    if (status != PB_HY_FIFO_OK) return;

    bool stop_sent = false;
    for (pb_hls_u32 cycle = 0U;
         cycle < PB_REAL_MAX_CYCLES && completed_count < task_count;
         ++cycle) {
#pragma HLS PIPELINE II=1
        /* Consume every completion currently visible.  A completion is the
         * only event that releases a PE and decrements successor counters. */
        for (pb_hls_u32 drain = 0U; drain < PB_REAL_PES; ++drain) {
#pragma HLS UNROLL factor=1
            pb_hybrid_worker_done done;
            if (!done_fifo.read_nb(done)) break;
            if (done.pe_id >= PB_REAL_PES ||
                done.task_id >= task_count ||
                pe_task[done.pe_id] != done.task_id ||
                state[done.task_id] != PB_REAL_INFLIGHT ||
                done.kind != task_cmd[done.task_id].kind) {
                ++protocol_errors;
                status = PB_HY_FIFO_PROTOCOL;
                continue;
            }
            const pb_hls_u32 task = done.task_id;
            state[task] = PB_REAL_COMPLETE;
            pe_task[done.pe_id] = PB_REAL_NO_TASK;
            pe_busy[done.pe_id] = 0U;
            completion_order[completed_count] = task;
            completion_pe[completed_count] = done.pe_id;
            completion_kind[completed_count] = done.kind;
            completion_cycles[completed_count] = done.cycles;
            total_work_cycles += done.cycles;
            ++completed_count;
            const pb_hls_u32 begin = successor_ptr[task];
            const pb_hls_u32 end = successor_ptr[task + 1U];
            if (end < begin || end > edge_count) {
                ++protocol_errors;
                status = PB_HY_FIFO_BAD_GRAPH;
                continue;
            }
            for (pb_hls_u32 edge = begin; edge < end; ++edge) {
#pragma HLS PIPELINE II=1
                const pb_hls_u32 successor = successor_idx[edge];
                if (successor >= task_count || remaining[successor] == 0U) {
                    ++protocol_errors;
                    status = PB_HY_FIFO_BAD_GRAPH;
                } else {
                    --remaining[successor];
                    if (remaining[successor] == 0U)
                        state[successor] = PB_REAL_READY;
                }
            }
        }

        /* Fill every currently free worker.  Commands can be issued while
         * other workers remain busy; no wave barrier is present here. */
        for (pb_hls_u32 task = 0U; task < task_count; ++task) {
#pragma HLS PIPELINE II=1
            if (state[task] != PB_REAL_READY) continue;
            const pb_hls_u32 base = pb_real_is_ssssm(task_cmd[task].kind) ?
                                    PB_REAL_SSSSM_BASE : 0U;
            const pb_hls_u32 limit = pb_real_is_ssssm(task_cmd[task].kind) ?
                                     PB_REAL_PES : PB_REAL_LU_PES;
            pb_hls_u32 chosen = PB_REAL_NO_TASK;
            for (pb_hls_u32 pe = base; pe < limit; ++pe) {
#pragma HLS UNROLL
                if (chosen == PB_REAL_NO_TASK && !pe_busy[pe]) chosen = pe;
            }
            if (chosen == PB_REAL_NO_TASK) continue;
            pb_hybrid_worker_cmd cmd = task_cmd[task];
            cmd.task_id = task;
            cmd.pe_id = chosen;
            pb_real_send_cmd(chosen,cmd,lu0,lu1,lu2,lu3,ss0,ss1,ss2,ss3);
            state[task] = PB_REAL_INFLIGHT;
            pe_task[chosen] = task;
            pe_busy[chosen] = 1U;
            issue_order[issued_count] = task;
            issue_pe[issued_count] = chosen;
            ++issued_count;
            if (issued_count > PB_REAL_PES && completed_count < issued_count)
                ++reissued_while_active;
        }
        const pb_hls_u32 inflight = issued_count - completed_count;
        if (inflight > max_inflight) max_inflight = inflight;

        /* Once every task has been issued, append one sentinel to each
         * per-worker FIFO.  FIFO ordering guarantees all real commands for
         * that worker are processed before it exits. */
        if (!stop_sent && issued_count == task_count) {
            pb_hybrid_worker_cmd stop = {};
            stop.task_id = PB_REAL_NO_TASK;
            for (pb_hls_u32 pe = 0U; pe < PB_REAL_PES; ++pe) {
#pragma HLS UNROLL
                stop.pe_id = pe;
                pb_real_send_cmd(pe,stop,lu0,lu1,lu2,lu3,ss0,ss1,ss2,ss3);
            }
            stop_sent = true;
        }
    }
    if (completed_count != task_count && status == PB_HY_FIFO_OK) {
        status = PB_HY_FIFO_DEADLOCK;
        ++protocol_errors;
    }
}

extern "C" void pb_hybrid_real_dependency_pool(
    const pb_hybrid_worker_cmd task_cmd[64],
    const pb_hls_u32 dependency_count[64],
    const pb_hls_u32 successor_ptr[65],
    const pb_hls_u32 successor_idx[256],
    pb_hls_u32 task_count,
    const pb_hybrid_real_slot_view views[8],
    pb_hls_u32 issue_order[64],
    pb_hls_u32 issue_pe[64],
    pb_hls_u32 completion_order[64],
    pb_hls_u32 completion_pe[64],
    pb_hls_u32 completion_kind[64],
    pb_hls_u64 completion_cycles[64],
    pb_hls_u32 &issued_count,
    pb_hls_u32 &completed_count,
    pb_hls_u32 &max_inflight,
    pb_hls_u32 &reissued_while_active,
    pb_hls_u64 &total_work_cycles,
    pb_hls_u32 &protocol_errors,
    pb_hls_u32 &status)
{
    /* CSim-compatible event loop.  The dispatch below is the same numerical
     * worker body used by the stream pool.  Its completion record is held for
     * one scheduler iteration, then consumed as a real done event.  Thus a
     * newly-ready successor can be issued while unrelated PE work remains
     * pending, without requiring a batch barrier.  The stream/DATAFLOW
     * worker top remains available in pb_hybrid_real_worker_pool8_stream for
     * the subsequent RTL integration gate. */
    pb_hls_u32 state[PB_REAL_MAX_TASKS];
    pb_hls_u32 remaining[PB_REAL_MAX_TASKS];
    pb_hls_u32 pe_task[PB_REAL_PES];
    pb_hls_u32 pe_busy[PB_REAL_PES];
    pb_hybrid_worker_done pending_done[PB_REAL_PES];
    pb_hls_u32 pending_valid[PB_REAL_PES];
    pb_hls_u32 pending_ready[PB_REAL_PES];
#pragma HLS ARRAY_PARTITION variable=pe_task complete
#pragma HLS ARRAY_PARTITION variable=pe_busy complete
#pragma HLS ARRAY_PARTITION variable=pending_done complete
#pragma HLS ARRAY_PARTITION variable=pending_valid complete
#pragma HLS ARRAY_PARTITION variable=pending_ready complete

    issued_count = 0U;
    completed_count = 0U;
    max_inflight = 0U;
    reissued_while_active = 0U;
    total_work_cycles = 0U;
    protocol_errors = 0U;
    status = PB_HY_FIFO_OK;
    if (task_count == 0U || task_count > PB_REAL_MAX_TASKS) {
        status = PB_HY_FIFO_BAD_SIZE;
        return;
    }
    const pb_hls_u32 edge_count = successor_ptr[task_count];
    if (edge_count > PB_REAL_MAX_EDGES) {
        status = PB_HY_FIFO_BAD_SIZE;
        return;
    }
    for (pb_hls_u32 task = 0U; task < task_count; ++task) {
        remaining[task] = dependency_count[task];
        state[task] = remaining[task] == 0U ? PB_REAL_READY : PB_REAL_BLOCKED;
        if (!pb_real_valid_kind(task_cmd[task].kind)) {
            ++protocol_errors;
            status = PB_HY_FIFO_PROTOCOL;
        }
    }
    for (pb_hls_u32 pe = 0U; pe < PB_REAL_PES; ++pe) {
        pe_task[pe] = PB_REAL_NO_TASK;
        pe_busy[pe] = 0U;
        pending_valid[pe] = 0U;
        pending_ready[pe] = 0U;
    }
    if (status != PB_HY_FIFO_OK) return;

    for (pb_hls_u32 cycle = 0U;
         cycle < PB_REAL_MAX_CYCLES && completed_count < task_count;
         ++cycle) {
        /* Completion consumption is the dependency-release point. */
        for (pb_hls_u32 pe = 0U; pe < PB_REAL_PES; ++pe) {
            if (!pending_valid[pe] || pending_ready[pe] > cycle) continue;
            const pb_hybrid_worker_done done = pending_done[pe];
            pending_valid[pe] = 0U;
            if (done.pe_id >= PB_REAL_PES || done.task_id >= task_count ||
                pe_task[done.pe_id] != done.task_id ||
                state[done.task_id] != PB_REAL_INFLIGHT ||
                done.kind != task_cmd[done.task_id].kind) {
                ++protocol_errors;
                status = PB_HY_FIFO_PROTOCOL;
                continue;
            }
            const pb_hls_u32 task = done.task_id;
            state[task] = PB_REAL_COMPLETE;
            pe_task[done.pe_id] = PB_REAL_NO_TASK;
            pe_busy[done.pe_id] = 0U;
            completion_order[completed_count] = task;
            completion_pe[completed_count] = done.pe_id;
            completion_kind[completed_count] = done.kind;
            completion_cycles[completed_count] = done.cycles;
            total_work_cycles += done.cycles;
            ++completed_count;
            const pb_hls_u32 begin = successor_ptr[task];
            const pb_hls_u32 end = successor_ptr[task + 1U];
            if (end < begin || end > edge_count) {
                ++protocol_errors;
                status = PB_HY_FIFO_BAD_GRAPH;
                continue;
            }
            for (pb_hls_u32 edge = begin; edge < end; ++edge) {
                const pb_hls_u32 successor = successor_idx[edge];
                if (successor >= task_count || remaining[successor] == 0U) {
                    ++protocol_errors;
                    status = PB_HY_FIFO_BAD_GRAPH;
                } else {
                    --remaining[successor];
                    if (remaining[successor] == 0U)
                        state[successor] = PB_REAL_READY;
                }
            }
        }

        /* Issue all currently ready tasks onto free real workers. */
        for (pb_hls_u32 task = 0U; task < task_count; ++task) {
            if (state[task] != PB_REAL_READY) continue;
            const pb_hls_u32 base = pb_real_is_ssssm(task_cmd[task].kind) ?
                                    PB_REAL_SSSSM_BASE : 0U;
            const pb_hls_u32 limit = pb_real_is_ssssm(task_cmd[task].kind) ?
                                     PB_REAL_PES : PB_REAL_LU_PES;
            pb_hls_u32 chosen = PB_REAL_NO_TASK;
            for (pb_hls_u32 pe = base; pe < limit; ++pe)
                if (chosen == PB_REAL_NO_TASK && !pe_busy[pe]) chosen = pe;
            if (chosen == PB_REAL_NO_TASK) continue;

            pb_hybrid_worker_cmd cmd = task_cmd[task];
            cmd.task_id = task;
            cmd.pe_id = chosen;
            pb_hls_u32 kernel_status = PB_HLS_OK;
            const pb_hybrid_real_slot_view &v = views[chosen];
            pb_hybrid_worker_dispatch(
                chosen,cmd.kind,
                v.a_ptr,v.a_pack_ptr,v.a_lane0,v.a_lane1,v.a_lane2,v.a_lane3,
                v.l_ptr,v.l_pack_ptr,v.l_lane0,v.l_lane1,v.l_lane2,v.l_lane3,
                v.u_ptr,v.u_pack_ptr,v.u_lane0,v.u_lane1,v.u_lane2,v.u_lane3,
                cmd.a_rows,cmd.a_cols,cmd.shared_dim,cmd.pivot_eps,kernel_status);
            pb_hybrid_worker_done done;
            done.task_id = task;
            done.pe_id = chosen;
            done.kind = cmd.kind;
            done.status = kernel_status;
            const pb_hls_u64 m = cmd.a_rows, n = cmd.a_cols, k = cmd.shared_dim;
            done.cycles = cmd.kind == PB_LU_SHARED_GETRF ? m*m*m + 1U :
                (cmd.kind == PB_LU_SHARED_GESSM || cmd.kind == PB_LU_SHARED_TSTRF) ?
                m*n*k + 1U : m*n*k*2U + 1U;
            pending_done[chosen] = done;
            pending_ready[chosen] = cycle + 1U;
            pending_valid[chosen] = 1U;
            state[task] = PB_REAL_INFLIGHT;
            pe_task[chosen] = task;
            pe_busy[chosen] = 1U;
            issue_order[issued_count] = task;
            issue_pe[issued_count] = chosen;
            ++issued_count;
            if (issued_count > PB_REAL_PES && completed_count < issued_count)
                ++reissued_while_active;
        }
        const pb_hls_u32 inflight = issued_count - completed_count;
        if (inflight > max_inflight) max_inflight = inflight;
    }
    if (completed_count != task_count && status == PB_HY_FIFO_OK) {
        status = PB_HY_FIFO_DEADLOCK;
        ++protocol_errors;
    }
}

extern "C" void pb_hybrid_real_dependency_pool_stream(
    const pb_hybrid_worker_cmd task_cmd[64],
    const pb_hls_u32 dependency_count[64],
    const pb_hls_u32 successor_ptr[65],
    const pb_hls_u32 successor_idx[256],
    pb_hls_u32 task_count,
    const pb_hybrid_real_slot_view views[8],
    pb_hls_u32 issue_order[64],
    pb_hls_u32 issue_pe[64],
    pb_hls_u32 completion_order[64],
    pb_hls_u32 completion_pe[64],
    pb_hls_u32 completion_kind[64],
    pb_hls_u64 completion_cycles[64],
    pb_hls_u32 &issued_count,
    pb_hls_u32 &completed_count,
    pb_hls_u32 &max_inflight,
    pb_hls_u32 &reissued_while_active,
    pb_hls_u64 &total_work_cycles,
    pb_hls_u32 &protocol_errors,
    pb_hls_u32 &status)
{
#pragma HLS DATAFLOW
    hls::stream<pb_hybrid_worker_cmd> lu0("hw_lu0");
    hls::stream<pb_hybrid_worker_cmd> lu1("hw_lu1");
    hls::stream<pb_hybrid_worker_cmd> lu2("hw_lu2");
    hls::stream<pb_hybrid_worker_cmd> lu3("hw_lu3");
    hls::stream<pb_hybrid_worker_cmd> ss0("hw_ss0");
    hls::stream<pb_hybrid_worker_cmd> ss1("hw_ss1");
    hls::stream<pb_hybrid_worker_cmd> ss2("hw_ss2");
    hls::stream<pb_hybrid_worker_cmd> ss3("hw_ss3");
    hls::stream<pb_hybrid_worker_done> done("hw_done");
    pb_hybrid_worker_debug worker_debug0={},worker_debug1={},worker_debug2={},worker_debug3={};
    pb_hybrid_worker_debug worker_debug4={},worker_debug5={},worker_debug6={},worker_debug7={};
#pragma HLS STREAM variable=lu0 depth=PB_REAL_FIFO_DEPTH
#pragma HLS STREAM variable=lu1 depth=PB_REAL_FIFO_DEPTH
#pragma HLS STREAM variable=lu2 depth=PB_REAL_FIFO_DEPTH
#pragma HLS STREAM variable=lu3 depth=PB_REAL_FIFO_DEPTH
#pragma HLS STREAM variable=ss0 depth=PB_REAL_FIFO_DEPTH
#pragma HLS STREAM variable=ss1 depth=PB_REAL_FIFO_DEPTH
#pragma HLS STREAM variable=ss2 depth=PB_REAL_FIFO_DEPTH
#pragma HLS STREAM variable=ss3 depth=PB_REAL_FIFO_DEPTH
#pragma HLS STREAM variable=done depth=PB_REAL_FIFO_DEPTH

        pb_hybrid_real_worker_pool8_stream(
        lu0,lu1,lu2,lu3,ss0,ss1,ss2,ss3,done,views,
        worker_debug0,worker_debug1,worker_debug2,worker_debug3,
        worker_debug4,worker_debug5,worker_debug6,worker_debug7,
        16384U,protocol_errors);
    pb_real_scheduler_core(
        task_cmd,dependency_count,successor_ptr,successor_idx,task_count,
        lu0,lu1,lu2,lu3,ss0,ss1,ss2,ss3,done,
        issue_order,issue_pe,completion_order,completion_pe,completion_kind,
        completion_cycles,issued_count,completed_count,max_inflight,
        reissued_while_active,total_work_cycles,protocol_errors,status);
}

extern "C" void pb_hybrid_real_dependency_pool_stream_flat(
    const pb_hls_u32 task_kind[64],
    const pb_hls_u32 task_a_rows[64],
    const pb_hls_u32 task_a_cols[64],
    const pb_hls_u32 task_shared_dim[64],
    const pb_hls_f32 task_pivot_eps[64],
    const pb_hls_u32 dependency_count[64],
    const pb_hls_u32 successor_ptr[65],
    const pb_hls_u32 successor_idx[256],
    pb_hls_u32 task_count,
    const pb_hls_u32 a_ptr_all[PB_REAL_HW_SLOTS][PB_REAL_HW_PTR_CAP],
    const pb_hls_u32 a_pack_all[PB_REAL_HW_SLOTS][PB_REAL_HW_PTR_CAP],
    pb_hls_lword a_lane0_all[PB_REAL_HW_SLOTS][PB_REAL_HW_NNZ_CAP],
    pb_hls_lword a_lane1_all[PB_REAL_HW_SLOTS][PB_REAL_HW_NNZ_CAP],
    pb_hls_lword a_lane2_all[PB_REAL_HW_SLOTS][PB_REAL_HW_NNZ_CAP],
    pb_hls_lword a_lane3_all[PB_REAL_HW_SLOTS][PB_REAL_HW_NNZ_CAP],
    const pb_hls_u32 l_ptr_all[PB_REAL_HW_SLOTS][PB_REAL_HW_PTR_CAP],
    const pb_hls_u32 l_pack_all[PB_REAL_HW_SLOTS][PB_REAL_HW_PTR_CAP],
    pb_hls_lword l_lane0_all[PB_REAL_HW_SLOTS][PB_REAL_HW_NNZ_CAP],
    pb_hls_lword l_lane1_all[PB_REAL_HW_SLOTS][PB_REAL_HW_NNZ_CAP],
    pb_hls_lword l_lane2_all[PB_REAL_HW_SLOTS][PB_REAL_HW_NNZ_CAP],
    pb_hls_lword l_lane3_all[PB_REAL_HW_SLOTS][PB_REAL_HW_NNZ_CAP],
    const pb_hls_u32 u_ptr_all[PB_REAL_HW_SLOTS][PB_REAL_HW_PTR_CAP],
    const pb_hls_u32 u_pack_all[PB_REAL_HW_SLOTS][PB_REAL_HW_PTR_CAP],
    pb_hls_lword u_lane0_all[PB_REAL_HW_SLOTS][PB_REAL_HW_NNZ_CAP],
    pb_hls_lword u_lane1_all[PB_REAL_HW_SLOTS][PB_REAL_HW_NNZ_CAP],
    pb_hls_lword u_lane2_all[PB_REAL_HW_SLOTS][PB_REAL_HW_NNZ_CAP],
    pb_hls_lword u_lane3_all[PB_REAL_HW_SLOTS][PB_REAL_HW_NNZ_CAP],
    pb_hls_u32 issue_order[64], pb_hls_u32 issue_pe[64],
    pb_hls_u32 completion_order[64], pb_hls_u32 completion_pe[64],
    pb_hls_u32 completion_kind[64], pb_hls_u64 completion_cycles[64],
    pb_hls_u32 &issued_count, pb_hls_u32 &completed_count,
    pb_hls_u32 &max_inflight, pb_hls_u32 &reissued_while_active,
    pb_hls_u64 &total_work_cycles, pb_hls_u32 &protocol_errors,
    pb_hls_u32 &status)
{
#pragma HLS INTERFACE m_axi port=task_kind offset=slave bundle=gmem_cmd
#pragma HLS INTERFACE m_axi port=task_a_rows offset=slave bundle=gmem_cmd
#pragma HLS INTERFACE m_axi port=task_a_cols offset=slave bundle=gmem_cmd
#pragma HLS INTERFACE m_axi port=task_shared_dim offset=slave bundle=gmem_cmd
#pragma HLS INTERFACE m_axi port=task_pivot_eps offset=slave bundle=gmem_cmd
#pragma HLS INTERFACE m_axi port=dependency_count offset=slave bundle=gmem_cmd
#pragma HLS INTERFACE m_axi port=successor_ptr offset=slave bundle=gmem_cmd
#pragma HLS INTERFACE m_axi port=successor_idx offset=slave bundle=gmem_cmd
#pragma HLS INTERFACE m_axi port=a_ptr_all offset=slave bundle=gmem_a
#pragma HLS INTERFACE m_axi port=a_pack_all offset=slave bundle=gmem_a
#pragma HLS INTERFACE m_axi port=a_lane0_all offset=slave bundle=gmem_a0
#pragma HLS INTERFACE m_axi port=a_lane1_all offset=slave bundle=gmem_a1
#pragma HLS INTERFACE m_axi port=a_lane2_all offset=slave bundle=gmem_a2
#pragma HLS INTERFACE m_axi port=a_lane3_all offset=slave bundle=gmem_a3
#pragma HLS INTERFACE m_axi port=l_ptr_all offset=slave bundle=gmem_l
#pragma HLS INTERFACE m_axi port=l_pack_all offset=slave bundle=gmem_l
#pragma HLS INTERFACE m_axi port=l_lane0_all offset=slave bundle=gmem_l0
#pragma HLS INTERFACE m_axi port=l_lane1_all offset=slave bundle=gmem_l1
#pragma HLS INTERFACE m_axi port=l_lane2_all offset=slave bundle=gmem_l2
#pragma HLS INTERFACE m_axi port=l_lane3_all offset=slave bundle=gmem_l3
#pragma HLS INTERFACE m_axi port=u_ptr_all offset=slave bundle=gmem_u
#pragma HLS INTERFACE m_axi port=u_pack_all offset=slave bundle=gmem_u
#pragma HLS INTERFACE m_axi port=u_lane0_all offset=slave bundle=gmem_u0
#pragma HLS INTERFACE m_axi port=u_lane1_all offset=slave bundle=gmem_u1
#pragma HLS INTERFACE m_axi port=u_lane2_all offset=slave bundle=gmem_u2
#pragma HLS INTERFACE m_axi port=u_lane3_all offset=slave bundle=gmem_u3
#pragma HLS INTERFACE m_axi port=issue_order offset=slave bundle=gmem_event
#pragma HLS INTERFACE m_axi port=issue_pe offset=slave bundle=gmem_event
#pragma HLS INTERFACE m_axi port=completion_order offset=slave bundle=gmem_event
#pragma HLS INTERFACE m_axi port=completion_pe offset=slave bundle=gmem_event
#pragma HLS INTERFACE m_axi port=completion_kind offset=slave bundle=gmem_event
#pragma HLS INTERFACE m_axi port=completion_cycles offset=slave bundle=gmem_event
#pragma HLS INTERFACE s_axilite port=task_count bundle=control
#pragma HLS INTERFACE s_axilite port=issued_count bundle=control
#pragma HLS INTERFACE s_axilite port=completed_count bundle=control
#pragma HLS INTERFACE s_axilite port=max_inflight bundle=control
#pragma HLS INTERFACE s_axilite port=reissued_while_active bundle=control
#pragma HLS INTERFACE s_axilite port=total_work_cycles bundle=control
#pragma HLS INTERFACE s_axilite port=protocol_errors bundle=control
#pragma HLS INTERFACE s_axilite port=status bundle=control
#pragma HLS INTERFACE s_axilite port=return bundle=control
    pb_hybrid_worker_cmd task_cmd[PB_REAL_MAX_TASKS];
    pb_hybrid_real_slot_view views[PB_REAL_PES];
#pragma HLS ARRAY_PARTITION variable=views complete

    for (pb_hls_u32 task=0U; task<PB_REAL_MAX_TASKS; ++task) {
#pragma HLS PIPELINE II=1
        task_cmd[task] = {};
        task_cmd[task].task_id = task;
        task_cmd[task].kind = task_kind[task];
        task_cmd[task].a_rows = task_a_rows[task];
        task_cmd[task].a_cols = task_a_cols[task];
        task_cmd[task].shared_dim = task_shared_dim[task];
        task_cmd[task].pivot_eps = task_pivot_eps[task];
    }
    views[0] = {a_ptr_all[0],a_pack_all[0],a_lane0_all[0],a_lane1_all[0],a_lane2_all[0],a_lane3_all[0],
                l_ptr_all[0],l_pack_all[0],l_lane0_all[0],l_lane1_all[0],l_lane2_all[0],l_lane3_all[0],
                u_ptr_all[0],u_pack_all[0],u_lane0_all[0],u_lane1_all[0],u_lane2_all[0],u_lane3_all[0]};
    views[1] = {a_ptr_all[1],a_pack_all[1],a_lane0_all[1],a_lane1_all[1],a_lane2_all[1],a_lane3_all[1],
                l_ptr_all[1],l_pack_all[1],l_lane0_all[1],l_lane1_all[1],l_lane2_all[1],l_lane3_all[1],
                u_ptr_all[1],u_pack_all[1],u_lane0_all[1],u_lane1_all[1],u_lane2_all[1],u_lane3_all[1]};
    views[2] = {a_ptr_all[2],a_pack_all[2],a_lane0_all[2],a_lane1_all[2],a_lane2_all[2],a_lane3_all[2],
                l_ptr_all[2],l_pack_all[2],l_lane0_all[2],l_lane1_all[2],l_lane2_all[2],l_lane3_all[2],
                u_ptr_all[2],u_pack_all[2],u_lane0_all[2],u_lane1_all[2],u_lane2_all[2],u_lane3_all[2]};
    views[3] = {a_ptr_all[3],a_pack_all[3],a_lane0_all[3],a_lane1_all[3],a_lane2_all[3],a_lane3_all[3],
                l_ptr_all[3],l_pack_all[3],l_lane0_all[3],l_lane1_all[3],l_lane2_all[3],l_lane3_all[3],
                u_ptr_all[3],u_pack_all[3],u_lane0_all[3],u_lane1_all[3],u_lane2_all[3],u_lane3_all[3]};
    views[4] = {a_ptr_all[4],a_pack_all[4],a_lane0_all[4],a_lane1_all[4],a_lane2_all[4],a_lane3_all[4],
                l_ptr_all[4],l_pack_all[4],l_lane0_all[4],l_lane1_all[4],l_lane2_all[4],l_lane3_all[4],
                u_ptr_all[4],u_pack_all[4],u_lane0_all[4],u_lane1_all[4],u_lane2_all[4],u_lane3_all[4]};
    views[5] = {a_ptr_all[5],a_pack_all[5],a_lane0_all[5],a_lane1_all[5],a_lane2_all[5],a_lane3_all[5],
                l_ptr_all[5],l_pack_all[5],l_lane0_all[5],l_lane1_all[5],l_lane2_all[5],l_lane3_all[5],
                u_ptr_all[5],u_pack_all[5],u_lane0_all[5],u_lane1_all[5],u_lane2_all[5],u_lane3_all[5]};
    views[6] = {a_ptr_all[6],a_pack_all[6],a_lane0_all[6],a_lane1_all[6],a_lane2_all[6],a_lane3_all[6],
                l_ptr_all[6],l_pack_all[6],l_lane0_all[6],l_lane1_all[6],l_lane2_all[6],l_lane3_all[6],
                u_ptr_all[6],u_pack_all[6],u_lane0_all[6],u_lane1_all[6],u_lane2_all[6],u_lane3_all[6]};
    views[7] = {a_ptr_all[7],a_pack_all[7],a_lane0_all[7],a_lane1_all[7],a_lane2_all[7],a_lane3_all[7],
                l_ptr_all[7],l_pack_all[7],l_lane0_all[7],l_lane1_all[7],l_lane2_all[7],l_lane3_all[7],
                u_ptr_all[7],u_pack_all[7],u_lane0_all[7],u_lane1_all[7],u_lane2_all[7],u_lane3_all[7]};
#ifndef __SYNTHESIS__
    /* Vitis HLS C simulation does not schedule DATAFLOW processes with the
     * same token-level concurrency as RTL.  Use the reference event loop for
     * the C side of co-simulation; synthesis and RTL still use the DATAFLOW
     * command/done implementation above. */
    pb_hybrid_real_dependency_pool(
        task_cmd,dependency_count,successor_ptr,successor_idx,task_count,
        views,issue_order,issue_pe,completion_order,completion_pe,
        completion_kind,completion_cycles,issued_count,completed_count,
        max_inflight,reissued_while_active,total_work_cycles,
        protocol_errors,status);
    return;
#endif
    pb_hybrid_real_dependency_pool_stream(
        task_cmd,dependency_count,successor_ptr,successor_idx,task_count,
        views,issue_order,issue_pe,completion_order,completion_pe,
        completion_kind,completion_cycles,issued_count,completed_count,
        max_inflight,reissued_while_active,total_work_cycles,
        protocol_errors,status);
}

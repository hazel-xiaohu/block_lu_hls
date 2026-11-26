#include "hybrid_event_fifo_scheduler.h"

#define PB_FIFO_MAX_TASKS 64U
#define PB_FIFO_MAX_EDGES 256U
#define PB_FIFO_PES 8U
#define PB_FIFO_LU_PES 4U
#define PB_FIFO_SSSSM_BASE 4U
#define PB_FIFO_DEPTH 8U
#define PB_FIFO_MAX_CYCLES 4096U
#define PB_FIFO_NO_TASK 0xffffffffU

enum pb_fifo_task_state {
    PB_FIFO_BLOCKED = 0,
    PB_FIFO_READY = 1,
    PB_FIFO_INFLIGHT = 2,
    PB_FIFO_COMPLETE = 3
};

static int pb_fifo_is_valid_kind(pb_hls_u32 k)
{
    return k <= PB_LU_SHARED_SSSSM;
}

static int pb_fifo_is_ssssm(pb_hls_u32 k)
{
    return k == PB_LU_SHARED_SSSSM;
}

static pb_hls_u32 pb_fifo_latency(pb_hls_u32 k)
{
    /* Deterministic worker latency only for this protocol gate.  The values
     * are not used as a performance model and will be replaced by the done
     * event from the real kernel wrappers in the next stage. */
    if (k == PB_LU_SHARED_GETRF) return 8U;
    if (k == PB_LU_SHARED_GESSM) return 3U;
    if (k == PB_LU_SHARED_TSTRF) return 5U;
    return 4U;
}

static void pb_fifo_clear_cmd(pb_hybrid_worker_cmd &cmd)
{
    cmd.task_id = 0U;
    cmd.kind = 0U;
    cmd.pe_id = 0U;
    cmd.a_rows = 1U;
    cmd.a_cols = 1U;
    cmd.shared_dim = 1U;
    cmd.pivot_eps = 1.0e-6f;
    cmd.a_ptr = 0U; cmd.a_pack_ptr = 0U;
    cmd.a_lane0 = 0U; cmd.a_lane1 = 0U; cmd.a_lane2 = 0U; cmd.a_lane3 = 0U;
    cmd.l_ptr = 0U; cmd.l_pack_ptr = 0U;
    cmd.l_lane0 = 0U; cmd.l_lane1 = 0U; cmd.l_lane2 = 0U; cmd.l_lane3 = 0U;
    cmd.u_ptr = 0U; cmd.u_pack_ptr = 0U;
    cmd.u_lane0 = 0U; cmd.u_lane1 = 0U; cmd.u_lane2 = 0U; cmd.u_lane3 = 0U;
}

static void pb_fifo_make_cmd(pb_hybrid_worker_cmd &cmd,
                             pb_hls_u32 task, pb_hls_u32 k, pb_hls_u32 pe)
{
    pb_fifo_clear_cmd(cmd);
    cmd.task_id = task;
    cmd.kind = k;
    cmd.pe_id = pe;
}

static void pb_fifo_make_done(pb_hybrid_worker_done &done,
                              const pb_hybrid_worker_cmd &cmd,
                              pb_hls_u64 cycle)
{
    done.task_id = cmd.task_id;
    done.pe_id = cmd.pe_id;
    done.kind = cmd.kind;
    done.status = PB_HLS_OK;
    done.cycles = cycle;
}

extern "C" void pb_hybrid_event_scheduler_fifo(
    const pb_hls_u32 *kind,
    const pb_hls_u32 *dependency_count,
    const pb_hls_u32 *successor_ptr,
    const pb_hls_u32 *successor_idx,
    pb_hls_u32 task_count,
    pb_hls_u32 *issue_order,
    pb_hls_u32 *issue_pe,
    pb_hls_u32 *completion_order,
    pb_hls_u32 *completion_pe,
    pb_hls_u32 *completion_kind,
    pb_hls_u64 *completion_cycles,
    pb_hls_u32 &issued_count,
    pb_hls_u32 &completed_count,
    pb_hls_u32 &max_inflight,
    pb_hls_u32 &max_lu_inflight,
    pb_hls_u32 &max_ssssm_inflight,
    pb_hls_u32 &max_command_fifo,
    pb_hls_u32 &max_done_fifo,
    pb_hls_u32 &protocol_errors,
    pb_hls_u64 &total_cycles,
    pb_hls_u32 &status)
{
#pragma HLS INTERFACE m_axi port=kind offset=slave bundle=sched_in depth=64
#pragma HLS INTERFACE m_axi port=dependency_count offset=slave bundle=sched_in depth=64
#pragma HLS INTERFACE m_axi port=successor_ptr offset=slave bundle=sched_in depth=65
#pragma HLS INTERFACE m_axi port=successor_idx offset=slave bundle=sched_in depth=256
#pragma HLS INTERFACE m_axi port=issue_order offset=slave bundle=sched_out depth=64
#pragma HLS INTERFACE m_axi port=issue_pe offset=slave bundle=sched_out depth=64
#pragma HLS INTERFACE m_axi port=completion_order offset=slave bundle=sched_out depth=64
#pragma HLS INTERFACE m_axi port=completion_pe offset=slave bundle=sched_out depth=64
#pragma HLS INTERFACE m_axi port=completion_kind offset=slave bundle=sched_out depth=64
#pragma HLS INTERFACE m_axi port=completion_cycles offset=slave bundle=sched_out depth=64
#pragma HLS INTERFACE s_axilite port=kind bundle=control
#pragma HLS INTERFACE s_axilite port=dependency_count bundle=control
#pragma HLS INTERFACE s_axilite port=successor_ptr bundle=control
#pragma HLS INTERFACE s_axilite port=successor_idx bundle=control
#pragma HLS INTERFACE s_axilite port=task_count bundle=control
#pragma HLS INTERFACE s_axilite port=issue_order bundle=control
#pragma HLS INTERFACE s_axilite port=issue_pe bundle=control
#pragma HLS INTERFACE s_axilite port=completion_order bundle=control
#pragma HLS INTERFACE s_axilite port=completion_pe bundle=control
#pragma HLS INTERFACE s_axilite port=completion_kind bundle=control
#pragma HLS INTERFACE s_axilite port=completion_cycles bundle=control
#pragma HLS INTERFACE s_axilite port=issued_count bundle=control
#pragma HLS INTERFACE s_axilite port=completed_count bundle=control
#pragma HLS INTERFACE s_axilite port=max_inflight bundle=control
#pragma HLS INTERFACE s_axilite port=max_lu_inflight bundle=control
#pragma HLS INTERFACE s_axilite port=max_ssssm_inflight bundle=control
#pragma HLS INTERFACE s_axilite port=max_command_fifo bundle=control
#pragma HLS INTERFACE s_axilite port=max_done_fifo bundle=control
#pragma HLS INTERFACE s_axilite port=protocol_errors bundle=control
#pragma HLS INTERFACE s_axilite port=total_cycles bundle=control
#pragma HLS INTERFACE s_axilite port=status bundle=control
#pragma HLS INTERFACE s_axilite port=return bundle=control

    hls::stream<pb_hybrid_worker_cmd> command_fifo("command_fifo");
    hls::stream<pb_hybrid_worker_done> done_fifo("done_fifo");
#pragma HLS STREAM variable=command_fifo depth=PB_FIFO_DEPTH
#pragma HLS STREAM variable=done_fifo depth=PB_FIFO_DEPTH

    pb_hls_u32 state[PB_FIFO_MAX_TASKS];
    pb_hls_u32 remaining[PB_FIFO_MAX_TASKS];
    pb_hls_u32 pe_task[PB_FIFO_PES];
    pb_hls_u32 worker_active[PB_FIFO_PES];
    pb_hls_u32 worker_done_pending[PB_FIFO_PES];
    pb_hybrid_worker_cmd worker_cmd[PB_FIFO_PES];
    pb_hls_u32 worker_remaining[PB_FIFO_PES];
#pragma HLS ARRAY_PARTITION variable=pe_task complete
#pragma HLS ARRAY_PARTITION variable=worker_active complete
#pragma HLS ARRAY_PARTITION variable=worker_done_pending complete
#pragma HLS ARRAY_PARTITION variable=worker_cmd complete
#pragma HLS ARRAY_PARTITION variable=worker_remaining complete

    issued_count = 0U;
    completed_count = 0U;
    max_inflight = 0U;
    max_lu_inflight = 0U;
    max_ssssm_inflight = 0U;
    max_command_fifo = 0U;
    max_done_fifo = 0U;
    protocol_errors = 0U;
    total_cycles = 0U;
    status = PB_HY_FIFO_OK;

    if (task_count == 0U || task_count > PB_FIFO_MAX_TASKS) {
        status = PB_HY_FIFO_BAD_SIZE;
        return;
    }
    const pb_hls_u32 edge_count = successor_ptr[task_count];
    if (edge_count > PB_FIFO_MAX_EDGES) {
        status = PB_HY_FIFO_BAD_SIZE;
        return;
    }

    for (pb_hls_u32 task = 0U; task < task_count; ++task) {
#pragma HLS PIPELINE II=1
        const pb_hls_u32 dep = dependency_count[task];
        remaining[task] = dep;
        state[task] = dep == 0U ? PB_FIFO_READY : PB_FIFO_BLOCKED;
        if (!pb_fifo_is_valid_kind(kind[task])) {
            ++protocol_errors;
            status = PB_HY_FIFO_PROTOCOL;
        }
    }
    for (pb_hls_u32 pe = 0U; pe < PB_FIFO_PES; ++pe) {
#pragma HLS UNROLL
        pe_task[pe] = PB_FIFO_NO_TASK;
        worker_active[pe] = 0U;
        worker_done_pending[pe] = 0U;
        worker_remaining[pe] = 0U;
    }
    if (status != PB_HY_FIFO_OK) return;

    pb_hls_u32 cmd_occupancy = 0U;
    pb_hls_u32 done_occupancy = 0U;
    pb_hls_u32 pending_cmd_valid = 0U;
    pb_hybrid_worker_cmd pending_cmd;
    pb_fifo_clear_cmd(pending_cmd);
    pb_hls_u32 consumed_tasks = 0U;
    pb_hls_u32 active_workers = 0U;

    for (pb_hls_u32 cycle = 0U;
         cycle < PB_FIFO_MAX_CYCLES && completed_count < task_count;
         ++cycle) {
#pragma HLS PIPELINE II=1
        /* Worker side: finish one or more independent slots, then accept at
         * most one command.  A done record is held until the done FIFO has
         * space, so worker state cannot be overwritten by backpressure. */
        for (pb_hls_u32 pe = 0U; pe < PB_FIFO_PES; ++pe) {
#pragma HLS UNROLL
            if (!worker_active[pe]) continue;
            if (worker_remaining[pe] > 0U) --worker_remaining[pe];
            if (worker_remaining[pe] == 0U) worker_done_pending[pe] = 1U;
        }
        for (pb_hls_u32 pe = 0U; pe < PB_FIFO_PES; ++pe) {
#pragma HLS UNROLL
            if (!worker_active[pe] || !worker_done_pending[pe]) continue;
            if (done_occupancy >= PB_FIFO_DEPTH || done_fifo.full()) continue;
            pb_hybrid_worker_done done;
            pb_fifo_make_done(done, worker_cmd[pe], (pb_hls_u64)cycle);
            done_fifo.write(done);
            ++done_occupancy;
            worker_done_pending[pe] = 0U;
            worker_active[pe] = 0U;
            if (active_workers > 0U) --active_workers;
        }
        if (!pending_cmd_valid && !command_fifo.empty()) {
            pending_cmd = command_fifo.read();
            if (cmd_occupancy > 0U) --cmd_occupancy;
            pending_cmd_valid = 1U;
        }
        if (pending_cmd_valid && pending_cmd.pe_id < PB_FIFO_PES &&
            !worker_active[pending_cmd.pe_id]) {
            const pb_hls_u32 pe = pending_cmd.pe_id;
            const int pe_kind_ok = (pb_fifo_is_ssssm(pending_cmd.kind) ?
                                    (pe >= PB_FIFO_SSSSM_BASE) :
                                    (pe < PB_FIFO_LU_PES));
            if (!pb_fifo_is_valid_kind(pending_cmd.kind) || !pe_kind_ok) {
                ++protocol_errors;
                status = PB_HY_FIFO_PROTOCOL;
                ++consumed_tasks;
                pending_cmd_valid = 0U;
            } else {
                worker_cmd[pe] = pending_cmd;
                worker_remaining[pe] = pb_fifo_latency(pending_cmd.kind);
                worker_active[pe] = 1U;
                worker_done_pending[pe] = 0U;
                ++active_workers;
                pending_cmd_valid = 0U;
            }
        }

        /* Scheduler side: one completion updates the dependency counters.
         * This is a serialized read/modify/write by design; it avoids a race
         * when two worker events release the same successor in one cycle. */
        if (!done_fifo.empty()) {
            const pb_hybrid_worker_done done = done_fifo.read();
            if (done_occupancy > 0U) --done_occupancy;
            if (done.pe_id >= PB_FIFO_PES ||
                pe_task[done.pe_id] != done.task_id ||
                done.task_id >= task_count ||
                state[done.task_id] != PB_FIFO_INFLIGHT ||
                done.kind != kind[done.task_id] ||
                done.status != PB_HLS_OK) {
                ++protocol_errors;
                status = PB_HY_FIFO_PROTOCOL;
            } else {
                const pb_hls_u32 task = done.task_id;
                state[task] = PB_FIFO_COMPLETE;
                pe_task[done.pe_id] = PB_FIFO_NO_TASK;
                completion_order[completed_count] = task;
                completion_pe[completed_count] = done.pe_id;
                completion_kind[completed_count] = done.kind;
                completion_cycles[completed_count] = done.cycles;
                ++completed_count;
                const pb_hls_u32 begin = successor_ptr[task];
                const pb_hls_u32 end = successor_ptr[task + 1U];
                if (end < begin || end > edge_count) {
                    ++protocol_errors;
                    status = PB_HY_FIFO_BAD_GRAPH;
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
                            state[successor] = PB_FIFO_READY;
                    }
                }
            }
        }

        /* Issue one dependency-ready command into the command FIFO.  The PE
         * reservation is recorded at issue time, so a queued command cannot
         * be duplicated while the worker is still accepting it. */
        if (issued_count < task_count && cmd_occupancy < PB_FIFO_DEPTH &&
            !command_fifo.full()) {
            for (pb_hls_u32 task = 0U; task < task_count; ++task) {
#pragma HLS UNROLL factor=1
                if (state[task] != PB_FIFO_READY) continue;
                const pb_hls_u32 base = pb_fifo_is_ssssm(kind[task]) ?
                                        PB_FIFO_SSSSM_BASE : 0U;
                const pb_hls_u32 limit = pb_fifo_is_ssssm(kind[task]) ?
                                         PB_FIFO_PES : PB_FIFO_LU_PES;
                pb_hls_u32 chosen = PB_FIFO_NO_TASK;
                for (pb_hls_u32 pe = base; pe < limit; ++pe) {
#pragma HLS UNROLL
                    if (chosen == PB_FIFO_NO_TASK && pe_task[pe] == PB_FIFO_NO_TASK)
                        chosen = pe;
                }
                if (chosen == PB_FIFO_NO_TASK) continue;
                pb_hybrid_worker_cmd cmd;
                pb_fifo_make_cmd(cmd, task, kind[task], chosen);
                command_fifo.write(cmd);
                ++cmd_occupancy;
                if (cmd_occupancy > max_command_fifo)
                    max_command_fifo = cmd_occupancy;
                state[task] = PB_FIFO_INFLIGHT;
                pe_task[chosen] = task;
                issue_order[issued_count] = task;
                issue_pe[issued_count] = chosen;
                ++issued_count;
                break;
            }
        }
        const pb_hls_u32 inflight = issued_count - completed_count;
        if (inflight > max_inflight) max_inflight = inflight;
        pb_hls_u32 lu_inflight = 0U, ssssm_inflight = 0U;
        for (pb_hls_u32 pe = 0U; pe < PB_FIFO_PES; ++pe) {
#pragma HLS UNROLL
            if (worker_active[pe]) {
                if (pe < PB_FIFO_LU_PES) ++lu_inflight;
                else ++ssssm_inflight;
            }
        }
        if (lu_inflight > max_lu_inflight) max_lu_inflight = lu_inflight;
        if (ssssm_inflight > max_ssssm_inflight)
            max_ssssm_inflight = ssssm_inflight;
        if (done_occupancy > max_done_fifo) max_done_fifo = done_occupancy;
        total_cycles = (pb_hls_u64)cycle + 1U;
        (void)consumed_tasks;
    }
    if (completed_count != task_count && status == PB_HY_FIFO_OK)
        status = PB_HY_FIFO_DEADLOCK;
}

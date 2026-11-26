#include "hybrid_scheduler_shadow.h"

#define PB_HYBRID_MAX_TASKS 512U
#define PB_HYBRID_MAX_EDGES 2048U
#define PB_HYBRID_READY_DEPTH 8U
#define PB_HYBRID_LU_PES 4U
#define PB_HYBRID_SSSSM_PES 4U
#define PB_HYBRID_NO_TASK 0xffffffffU

enum pb_task_state {
    PB_TASK_BLOCKED = 0,
    PB_TASK_PENDING_READY = 1,
    PB_TASK_QUEUED = 2,
    PB_TASK_INFLIGHT = 3,
    PB_TASK_COMPLETE = 4
};

struct pb_ready_queue {
    pb_hls_u32 item[PB_HYBRID_READY_DEPTH];
    pb_hls_u32 head;
    pb_hls_u32 tail;
    pb_hls_u32 count;
};

static void pb_queue_reset(pb_ready_queue &queue)
{
    queue.head = 0U;
    queue.tail = 0U;
    queue.count = 0U;
}

static void pb_queue_push(pb_ready_queue &queue, pb_hls_u32 task)
{
    queue.item[queue.tail] = task;
    queue.tail = (queue.tail + 1U) % PB_HYBRID_READY_DEPTH;
    ++queue.count;
}

static pb_hls_u32 pb_queue_pop(pb_ready_queue &queue)
{
    const pb_hls_u32 task = queue.item[queue.head];
    queue.head = (queue.head + 1U) % PB_HYBRID_READY_DEPTH;
    --queue.count;
    return task;
}

static int pb_is_ssssm(pb_hls_u32 kind)
{
    return kind == PB_LU_SHARED_SSSSM;
}

static void pb_fill_ready_queues(const pb_hls_u32 *kind,
                                 pb_hls_u32 task_count,
                                 pb_hls_u32 *state,
                                 pb_ready_queue &lu_queue,
                                 pb_ready_queue &ssssm_queue,
                                 pb_hls_u32 &max_lu_ready,
                                 pb_hls_u32 &max_ssssm_ready,
                                 pb_hls_u32 &backpressure_events)
{
    int lu_blocked = 0;
    int ssssm_blocked = 0;
    for (pb_hls_u32 task = 0U; task < task_count; ++task) {
#pragma HLS PIPELINE II=1
        if (state[task] != PB_TASK_PENDING_READY) continue;
        pb_ready_queue &queue = pb_is_ssssm(kind[task]) ? ssssm_queue : lu_queue;
        if (queue.count < PB_HYBRID_READY_DEPTH) {
            pb_queue_push(queue, task);
            state[task] = PB_TASK_QUEUED;
        } else if (pb_is_ssssm(kind[task])) {
            ssssm_blocked = 1;
        } else {
            lu_blocked = 1;
        }
    }
    if (lu_blocked) ++backpressure_events;
    if (ssssm_blocked) ++backpressure_events;
    if (lu_queue.count > max_lu_ready) max_lu_ready = lu_queue.count;
    if (ssssm_queue.count > max_ssssm_ready)
        max_ssssm_ready = ssssm_queue.count;
}

static void pb_dispatch_queue(pb_ready_queue &queue,
                              pb_hls_u32 pe_base,
                              pb_hls_u32 pe_count,
                              const pb_hls_u32 *estimated_cycles,
                              pb_hls_u32 *state,
                              pb_hls_u32 *pe_task,
                              pb_hls_u64 *pe_finish,
                              pb_hls_u64 now,
                              pb_hls_u32 *issue_order,
                              pb_hls_u32 *pe_assignment,
                              pb_hls_u64 *start_cycle,
                              pb_hls_u64 *finish_cycle,
                              pb_hls_u32 &issued_count)
{
    for (pb_hls_u32 local_pe = 0U; local_pe < pe_count; ++local_pe) {
#pragma HLS PIPELINE II=1
        const pb_hls_u32 pe = pe_base + local_pe;
        if (pe_task[pe] != PB_HYBRID_NO_TASK || queue.count == 0U) continue;
        const pb_hls_u32 task = pb_queue_pop(queue);
        const pb_hls_u32 duration = estimated_cycles[task] == 0U ?
                                    1U : estimated_cycles[task];
        state[task] = PB_TASK_INFLIGHT;
        pe_task[pe] = task;
        pe_finish[pe] = now + (pb_hls_u64)duration;
        issue_order[issued_count++] = task;
        pe_assignment[task] = pe;
        start_cycle[task] = now;
        finish_cycle[task] = pe_finish[pe];
    }
}

extern "C" void pb_hybrid_scheduler_shadow(
    const pb_hls_u32 *kind,
    const pb_hls_u32 *dependency_count,
    const pb_hls_u32 *successor_ptr,
    const pb_hls_u32 *successor_idx,
    const pb_hls_u32 *estimated_cycles,
    pb_hls_u32 task_count,
    pb_hls_u32 *issue_order,
    pb_hls_u32 *pe_assignment,
    pb_hls_u64 *start_cycle,
    pb_hls_u64 *finish_cycle,
    pb_hls_u32 &issued_count,
    pb_hls_u32 &completed_count,
    pb_hls_u32 &max_lu_ready,
    pb_hls_u32 &max_ssssm_ready,
    pb_hls_u32 &backpressure_events,
    pb_hls_u32 &status)
{
#pragma HLS INTERFACE m_axi port=kind offset=slave bundle=sched_in depth=512
#pragma HLS INTERFACE m_axi port=dependency_count offset=slave bundle=sched_in depth=512
#pragma HLS INTERFACE m_axi port=successor_ptr offset=slave bundle=sched_in depth=513
#pragma HLS INTERFACE m_axi port=successor_idx offset=slave bundle=sched_in depth=2048
#pragma HLS INTERFACE m_axi port=estimated_cycles offset=slave bundle=sched_in depth=512
#pragma HLS INTERFACE m_axi port=issue_order offset=slave bundle=sched_out depth=512
#pragma HLS INTERFACE m_axi port=pe_assignment offset=slave bundle=sched_out depth=512
#pragma HLS INTERFACE m_axi port=start_cycle offset=slave bundle=sched_out depth=512
#pragma HLS INTERFACE m_axi port=finish_cycle offset=slave bundle=sched_out depth=512
#pragma HLS INTERFACE s_axilite port=kind bundle=control
#pragma HLS INTERFACE s_axilite port=dependency_count bundle=control
#pragma HLS INTERFACE s_axilite port=successor_ptr bundle=control
#pragma HLS INTERFACE s_axilite port=successor_idx bundle=control
#pragma HLS INTERFACE s_axilite port=estimated_cycles bundle=control
#pragma HLS INTERFACE s_axilite port=task_count bundle=control
#pragma HLS INTERFACE s_axilite port=issue_order bundle=control
#pragma HLS INTERFACE s_axilite port=pe_assignment bundle=control
#pragma HLS INTERFACE s_axilite port=start_cycle bundle=control
#pragma HLS INTERFACE s_axilite port=finish_cycle bundle=control
#pragma HLS INTERFACE s_axilite port=issued_count bundle=control
#pragma HLS INTERFACE s_axilite port=completed_count bundle=control
#pragma HLS INTERFACE s_axilite port=max_lu_ready bundle=control
#pragma HLS INTERFACE s_axilite port=max_ssssm_ready bundle=control
#pragma HLS INTERFACE s_axilite port=backpressure_events bundle=control
#pragma HLS INTERFACE s_axilite port=status bundle=control
#pragma HLS INTERFACE s_axilite port=return bundle=control
    pb_hls_u32 remaining[PB_HYBRID_MAX_TASKS];
    pb_hls_u32 state[PB_HYBRID_MAX_TASKS];
    pb_hls_u32 kind_local[PB_HYBRID_MAX_TASKS];
    pb_hls_u32 duration_local[PB_HYBRID_MAX_TASKS];
    pb_hls_u32 successor_ptr_local[PB_HYBRID_MAX_TASKS + 1U];
    pb_hls_u32 successor_idx_local[PB_HYBRID_MAX_EDGES];
    pb_hls_u32 pe_task[PB_HYBRID_LU_PES + PB_HYBRID_SSSSM_PES];
    pb_hls_u64 pe_finish[PB_HYBRID_LU_PES + PB_HYBRID_SSSSM_PES];
#pragma HLS BIND_STORAGE variable=remaining type=ram_2p impl=bram
#pragma HLS BIND_STORAGE variable=state type=ram_2p impl=bram
#pragma HLS BIND_STORAGE variable=kind_local type=ram_2p impl=bram
#pragma HLS BIND_STORAGE variable=duration_local type=ram_2p impl=bram
#pragma HLS BIND_STORAGE variable=successor_ptr_local type=ram_2p impl=bram
#pragma HLS BIND_STORAGE variable=successor_idx_local type=ram_2p impl=bram
#pragma HLS ARRAY_PARTITION variable=pe_task complete
#pragma HLS ARRAY_PARTITION variable=pe_finish complete

    issued_count = 0U;
    completed_count = 0U;
    max_lu_ready = 0U;
    max_ssssm_ready = 0U;
    backpressure_events = 0U;
    status = PB_HY_SCHED_OK;
    if (task_count == 0U || task_count > PB_HYBRID_MAX_TASKS) {
        status = PB_HY_SCHED_BAD_SIZE;
        return;
    }
    const pb_hls_u32 edge_count = successor_ptr[task_count];
    if (edge_count > PB_HYBRID_MAX_EDGES) {
        status = PB_HY_SCHED_BAD_SIZE;
        return;
    }
    for (pb_hls_u32 task = 0U; task <= task_count; ++task) {
#pragma HLS PIPELINE II=1
        successor_ptr_local[task] = successor_ptr[task];
    }
    for (pb_hls_u32 edge = 0U; edge < edge_count; ++edge) {
#pragma HLS PIPELINE II=1
        successor_idx_local[edge] = successor_idx[edge];
    }

    pb_ready_queue lu_queue, ssssm_queue;
    pb_queue_reset(lu_queue);
    pb_queue_reset(ssssm_queue);
    for (pb_hls_u32 pe = 0U; pe < PB_HYBRID_LU_PES + PB_HYBRID_SSSSM_PES;
         ++pe) {
#pragma HLS UNROLL
        pe_task[pe] = PB_HYBRID_NO_TASK;
        pe_finish[pe] = 0U;
    }
    /* Preload one AXI array per loop.  The previous combined loop issued
     * three reads plus four 64-bit output writes through two AXI bundles;
     * address arbitration forced II=8 and formed the 8.732 ns critical path.
     * Every output entry is written when its task is dispatched, so clearing
     * output arrays here was redundant. */
    for (pb_hls_u32 task = 0U; task < task_count; ++task) {
#pragma HLS PIPELINE II=1
        kind_local[task] = kind[task];
    }
    bool bad_kind=false;
    for (pb_hls_u32 task = 0U; task < task_count; ++task) {
#pragma HLS PIPELINE II=1
        if (kind_local[task] > PB_LU_SHARED_SSSSM) {
            bad_kind=true;
        }
    }
    if (bad_kind) {
        status=PB_HY_SCHED_BAD_KIND;
        return;
    }
    for (pb_hls_u32 task = 0U; task < task_count; ++task) {
#pragma HLS PIPELINE II=1
        duration_local[task] = estimated_cycles[task];
    }
    for (pb_hls_u32 task = 0U; task < task_count; ++task) {
#pragma HLS PIPELINE II=1
        const pb_hls_u32 dependency=dependency_count[task];
        remaining[task] = dependency;
        state[task] = dependency == 0U ?
                      PB_TASK_PENDING_READY : PB_TASK_BLOCKED;
    }

    pb_hls_u64 now = 0U;
    while (completed_count < task_count) {
        /* Refill then dispatch repeatedly so queue depth limits storage, not
         * the number of tasks released by one completion event. */
        for (pb_hls_u32 refill = 0U; refill < PB_HYBRID_MAX_TASKS; ++refill) {
            const pb_hls_u32 before = issued_count;
            pb_fill_ready_queues(kind_local, task_count, state, lu_queue, ssssm_queue,
                                 max_lu_ready, max_ssssm_ready,
                                 backpressure_events);
            pb_dispatch_queue(lu_queue, 0U, PB_HYBRID_LU_PES,
                              duration_local, state, pe_task, pe_finish, now,
                              issue_order, pe_assignment, start_cycle,
                              finish_cycle, issued_count);
            pb_dispatch_queue(ssssm_queue, PB_HYBRID_LU_PES,
                              PB_HYBRID_SSSSM_PES, duration_local, state,
                              pe_task, pe_finish, now, issue_order,
                              pe_assignment, start_cycle, finish_cycle,
                              issued_count);
            if (issued_count == before) break;
        }

        pb_hls_u64 next = ~(pb_hls_u64)0U;
        for (pb_hls_u32 pe = 0U;
             pe < PB_HYBRID_LU_PES + PB_HYBRID_SSSSM_PES; ++pe) {
#pragma HLS UNROLL
            if (pe_task[pe] != PB_HYBRID_NO_TASK && pe_finish[pe] < next)
                next = pe_finish[pe];
        }
        if (next == ~(pb_hls_u64)0U) {
            status = PB_HY_SCHED_DEADLOCK;
            return;
        }
        now = next;

        for (pb_hls_u32 pe = 0U;
             pe < PB_HYBRID_LU_PES + PB_HYBRID_SSSSM_PES; ++pe) {
            /* Completion updates are intentionally serialized.  Two PEs can
             * finish on the same logical cycle and share a successor; an
             * unrolled loop would then issue concurrent read/modify/write
             * operations to remaining[successor].  Serializing eight tiny
             * control records does not affect the long arithmetic kernels,
             * removes that race, and shortens the scheduler critical path. */
            const pb_hls_u32 done = pe_task[pe];
            if (done == PB_HYBRID_NO_TASK || pe_finish[pe] != now) continue;
            pe_task[pe] = PB_HYBRID_NO_TASK;
            state[done] = PB_TASK_COMPLETE;
            ++completed_count;
            const pb_hls_u32 begin = successor_ptr_local[done];
            const pb_hls_u32 end = successor_ptr_local[done + 1U];
            for (pb_hls_u32 p = begin; p < end; ++p) {
#pragma HLS PIPELINE II=1
                const pb_hls_u32 successor = successor_idx_local[p];
                if (successor >= task_count || remaining[successor] == 0U) {
                    status = PB_HY_SCHED_BAD_GRAPH;
                    return;
                }
                --remaining[successor];
                if (remaining[successor] == 0U)
                    state[successor] = PB_TASK_PENDING_READY;
            }
        }
    }
}

static void pb_event_enqueue_ready(const pb_hls_u32 *kind,
                                   pb_hls_u32 task_count,
                                   pb_hls_u32 *state,
                                   pb_ready_queue &lu_queue,
                                   pb_ready_queue &ssssm_queue,
                                   pb_hls_u32 &max_lu_ready,
                                   pb_hls_u32 &max_ssssm_ready,
                                   pb_hls_u32 &backpressure_events)
{
    int lu_blocked=0;
    int ssss_blocked=0;
    for (pb_hls_u32 task=0U; task<task_count; ++task) {
#pragma HLS PIPELINE II=1
        if (state[task]!=PB_TASK_PENDING_READY) continue;
        pb_ready_queue &queue=pb_is_ssssm(kind[task]) ? ssssm_queue : lu_queue;
        if (queue.count<PB_HYBRID_READY_DEPTH) {
            pb_queue_push(queue,task);
            state[task]=PB_TASK_QUEUED;
        } else if (pb_is_ssssm(kind[task])) {
            ssss_blocked=1;
        } else {
            lu_blocked=1;
        }
    }
    if (lu_blocked) ++backpressure_events;
    if (ssss_blocked) ++backpressure_events;
    if (lu_queue.count>max_lu_ready) max_lu_ready=lu_queue.count;
    if (ssssm_queue.count>max_ssssm_ready) max_ssssm_ready=ssssm_queue.count;
}

static void pb_event_dispatch_ready(pb_ready_queue &queue,
                                    pb_hls_u32 pe_base,
                                    pb_hls_u32 pe_count,
                                    pb_hls_u32 *state,
                                    pb_hls_u32 *pe_task,
                                    pb_hls_u32 *issue_order,
                                    pb_hls_u32 *pe_assignment,
                                    pb_hls_u32 &issued_count)
{
    for (pb_hls_u32 local=0U; local<pe_count; ++local) {
#pragma HLS PIPELINE II=1
        const pb_hls_u32 pe=pe_base+local;
        if (pe_task[pe]!=PB_HYBRID_NO_TASK || queue.count==0U) continue;
        const pb_hls_u32 task=pb_queue_pop(queue);
        state[task]=PB_TASK_INFLIGHT;
        pe_task[pe]=task;
        issue_order[issued_count]=task;
        pe_assignment[task]=pe;
        ++issued_count;
    }
}

extern "C" void pb_hybrid_scheduler_event_shadow(
    const pb_hls_u32 *kind,
    const pb_hls_u32 *dependency_count,
    const pb_hls_u32 *successor_ptr,
    const pb_hls_u32 *successor_idx,
    pb_hls_u32 task_count,
    const pb_hls_u32 *completion_task,
    const pb_hls_u32 *completion_pe,
    const pb_hls_u32 *completion_status,
    pb_hls_u32 completion_count,
    pb_hls_u32 *issue_order,
    pb_hls_u32 *pe_assignment,
    pb_hls_u32 *pe_task_trace,
    pb_hls_u32 &issued_count,
    pb_hls_u32 &completed_count,
    pb_hls_u32 &max_lu_ready,
    pb_hls_u32 &max_ssssm_ready,
    pb_hls_u32 &backpressure_events,
    pb_hls_u32 &status)
{
#pragma HLS INTERFACE m_axi port=kind offset=slave bundle=event_in depth=512
#pragma HLS INTERFACE m_axi port=dependency_count offset=slave bundle=event_in depth=512
#pragma HLS INTERFACE m_axi port=successor_ptr offset=slave bundle=event_in depth=513
#pragma HLS INTERFACE m_axi port=successor_idx offset=slave bundle=event_in depth=2048
#pragma HLS INTERFACE m_axi port=completion_task offset=slave bundle=event_in depth=512
#pragma HLS INTERFACE m_axi port=completion_pe offset=slave bundle=event_in depth=512
#pragma HLS INTERFACE m_axi port=completion_status offset=slave bundle=event_in depth=512
#pragma HLS INTERFACE m_axi port=issue_order offset=slave bundle=event_out depth=512
#pragma HLS INTERFACE m_axi port=pe_assignment offset=slave bundle=event_out depth=512
#pragma HLS INTERFACE m_axi port=pe_task_trace offset=slave bundle=event_out depth=512
#pragma HLS INTERFACE s_axilite port=kind bundle=control
#pragma HLS INTERFACE s_axilite port=dependency_count bundle=control
#pragma HLS INTERFACE s_axilite port=successor_ptr bundle=control
#pragma HLS INTERFACE s_axilite port=successor_idx bundle=control
#pragma HLS INTERFACE s_axilite port=task_count bundle=control
#pragma HLS INTERFACE s_axilite port=completion_task bundle=control
#pragma HLS INTERFACE s_axilite port=completion_pe bundle=control
#pragma HLS INTERFACE s_axilite port=completion_status bundle=control
#pragma HLS INTERFACE s_axilite port=completion_count bundle=control
#pragma HLS INTERFACE s_axilite port=issue_order bundle=control
#pragma HLS INTERFACE s_axilite port=pe_assignment bundle=control
#pragma HLS INTERFACE s_axilite port=pe_task_trace bundle=control
#pragma HLS INTERFACE s_axilite port=issued_count bundle=control
#pragma HLS INTERFACE s_axilite port=completed_count bundle=control
#pragma HLS INTERFACE s_axilite port=max_lu_ready bundle=control
#pragma HLS INTERFACE s_axilite port=max_ssssm_ready bundle=control
#pragma HLS INTERFACE s_axilite port=backpressure_events bundle=control
#pragma HLS INTERFACE s_axilite port=status bundle=control
#pragma HLS INTERFACE s_axilite port=return bundle=control
    pb_hls_u32 remaining[PB_HYBRID_MAX_TASKS];
    pb_hls_u32 state[PB_HYBRID_MAX_TASKS];
    pb_hls_u32 kind_local[PB_HYBRID_MAX_TASKS];
    pb_hls_u32 successor_ptr_local[PB_HYBRID_MAX_TASKS+1U];
    pb_hls_u32 successor_idx_local[PB_HYBRID_MAX_EDGES];
    pb_hls_u32 pe_task[PB_HYBRID_LU_PES+PB_HYBRID_SSSSM_PES];
#pragma HLS BIND_STORAGE variable=remaining type=ram_2p impl=bram
#pragma HLS BIND_STORAGE variable=state type=ram_2p impl=bram
#pragma HLS BIND_STORAGE variable=kind_local type=ram_2p impl=bram
#pragma HLS BIND_STORAGE variable=successor_ptr_local type=ram_2p impl=bram
#pragma HLS BIND_STORAGE variable=successor_idx_local type=ram_2p impl=bram
#pragma HLS ARRAY_PARTITION variable=pe_task complete
    issued_count=0U;
    completed_count=0U;
    max_lu_ready=0U;
    max_ssssm_ready=0U;
    backpressure_events=0U;
    status=PB_HY_SCHED_OK;
    if (task_count==0U || task_count>PB_HYBRID_MAX_TASKS ||
        completion_count>PB_HYBRID_MAX_TASKS) {
        status=PB_HY_SCHED_BAD_SIZE;
        return;
    }
    const pb_hls_u32 edge_count=successor_ptr[task_count];
    if (edge_count>PB_HYBRID_MAX_EDGES) {
        status=PB_HY_SCHED_BAD_SIZE;
        return;
    }
    for (pb_hls_u32 t=0U; t<task_count; ++t) {
#pragma HLS PIPELINE II=1
        kind_local[t]=kind[t];
        remaining[t]=dependency_count[t];
        state[t]=(remaining[t]==0U) ? PB_TASK_PENDING_READY : PB_TASK_BLOCKED;
        pe_assignment[t]=PB_HYBRID_NO_TASK;
    }
    for (pb_hls_u32 t=0U; t<=task_count; ++t) {
#pragma HLS PIPELINE II=1
        successor_ptr_local[t]=successor_ptr[t];
    }
    for (pb_hls_u32 e=0U; e<edge_count; ++e) {
#pragma HLS PIPELINE II=1
        successor_idx_local[e]=successor_idx[e];
    }
    for (pb_hls_u32 pe=0U; pe<8U; ++pe) {
#pragma HLS UNROLL
        pe_task[pe]=PB_HYBRID_NO_TASK;
    }
    pb_ready_queue lu_queue,ssss_queue;
    pb_queue_reset(lu_queue);
    pb_queue_reset(ssss_queue);
    pb_event_enqueue_ready(kind_local,task_count,state,lu_queue,ssss_queue,
                           max_lu_ready,max_ssssm_ready,backpressure_events);
    pb_event_dispatch_ready(lu_queue,0U,PB_HYBRID_LU_PES,state,pe_task,
                            issue_order,pe_assignment,issued_count);
    pb_event_dispatch_ready(ssss_queue,PB_HYBRID_LU_PES,
                            PB_HYBRID_SSSSM_PES,state,pe_task,
                            issue_order,pe_assignment,issued_count);
    for (pb_hls_u32 event=0U; event<completion_count; ++event) {
        const pb_hls_u32 done=completion_task[event];
        const pb_hls_u32 pe=completion_pe[event];
        if (done>=task_count || pe>=8U || completion_status[event]!=PB_HLS_OK ||
            pe_task[pe]!=done || state[done]!=PB_TASK_INFLIGHT) {
            status=PB_HY_SCHED_BAD_GRAPH;
            return;
        }
        pe_task_trace[event]=done;
        pe_task[pe]=PB_HYBRID_NO_TASK;
        state[done]=PB_TASK_COMPLETE;
        ++completed_count;
        const pb_hls_u32 begin=successor_ptr_local[done];
        const pb_hls_u32 end=successor_ptr_local[done+1U];
        for (pb_hls_u32 p=begin; p<end; ++p) {
#pragma HLS PIPELINE II=1
            const pb_hls_u32 successor=successor_idx_local[p];
            if (successor>=task_count || remaining[successor]==0U) {
                status=PB_HY_SCHED_BAD_GRAPH;
                return;
            }
            --remaining[successor];
            if (remaining[successor]==0U)
                state[successor]=PB_TASK_PENDING_READY;
        }
        pb_event_enqueue_ready(kind_local,task_count,state,lu_queue,ssss_queue,
                               max_lu_ready,max_ssssm_ready,backpressure_events);
        pb_event_dispatch_ready(lu_queue,0U,PB_HYBRID_LU_PES,state,pe_task,
                                issue_order,pe_assignment,issued_count);
        pb_event_dispatch_ready(ssss_queue,PB_HYBRID_LU_PES,
                                PB_HYBRID_SSSSM_PES,state,pe_task,
                                issue_order,pe_assignment,issued_count);
    }
    if (completed_count!=task_count || issued_count!=task_count) {
        status=PB_HY_SCHED_DEADLOCK;
    }
}

#include "hybrid_ddr_window_scheduler.h"
#include "hybrid_event_fifo_scheduler.h"
#include "hybrid_worker_pool.h"

#define PB_DDR_PES 8U
#define PB_DDR_LU_PES 4U
#define PB_DDR_SSSSM_BASE 4U
#define PB_DDR_FIFO_DEPTH 8U
#define PB_DDR_NO_TASK 0xffffffffU
#define PB_DDR_SLOT_FREE 0U
#define PB_DDR_SLOT_READY 1U
#define PB_DDR_SLOT_INFLIGHT 2U

static bool pb_ddr_valid_kind(pb_hls_u32 kind)
{
    return kind <= PB_LU_SHARED_SSSSM;
}

static pb_hls_u64 pb_ddr_work(const pb_global_worker_cmd &cmd)
{
    const pb_hls_u64 m=cmd.a_rows,n=cmd.a_cols,k=cmd.shared_dim;
    if(cmd.kind==PB_LU_SHARED_GETRF)return m*m*m+1U;
    if(cmd.kind==PB_LU_SHARED_GESSM||cmd.kind==PB_LU_SHARED_TSTRF)
        return m*n*k+1U;
    return 2U*m*n*k+1U;
}

static pb_global_worker_cmd pb_ddr_load_cmd(
    pb_hls_u32 task,
    const pb_hls_u32 kind[PB_DDR_MAX_TASKS],
    const pb_hls_u32 aid[PB_DDR_MAX_TASKS],
    const pb_hls_u32 lid[PB_DDR_MAX_TASKS],
    const pb_hls_u32 uid[PB_DDR_MAX_TASKS],
    const pb_hls_u32 rows[PB_DDR_MAX_TASKS],
    const pb_hls_u32 cols[PB_DDR_MAX_TASKS],
    const pb_hls_u32 shared[PB_DDR_MAX_TASKS],
    const pb_hls_f32 eps[PB_DDR_MAX_TASKS])
{
    pb_global_worker_cmd c={};c.task_id=task;c.kind=kind[task];
    c.a_matrix=aid[task];c.l_matrix=lid[task];c.u_matrix=uid[task];
    c.a_rows=rows[task];c.a_cols=cols[task];c.shared_dim=shared[task];
    c.pivot_eps=eps[task];return c;
}

static void pb_ddr_send(pb_hls_u32 pe,const pb_global_worker_cmd &cmd,
    hls::stream<pb_global_worker_cmd> &q0,hls::stream<pb_global_worker_cmd> &q1,
    hls::stream<pb_global_worker_cmd> &q2,hls::stream<pb_global_worker_cmd> &q3,
    hls::stream<pb_global_worker_cmd> &q4,hls::stream<pb_global_worker_cmd> &q5,
    hls::stream<pb_global_worker_cmd> &q6,hls::stream<pb_global_worker_cmd> &q7)
{
    if(pe==0U)q0.write(cmd);else if(pe==1U)q1.write(cmd);
    else if(pe==2U)q2.write(cmd);else if(pe==3U)q3.write(cmd);
    else if(pe==4U)q4.write(cmd);else if(pe==5U)q5.write(cmd);
    else if(pe==6U)q6.write(cmd);else q7.write(cmd);
}

static void pb_ddr_send_stops(
    hls::stream<pb_global_worker_cmd> &q0,hls::stream<pb_global_worker_cmd> &q1,
    hls::stream<pb_global_worker_cmd> &q2,hls::stream<pb_global_worker_cmd> &q3,
    hls::stream<pb_global_worker_cmd> &q4,hls::stream<pb_global_worker_cmd> &q5,
    hls::stream<pb_global_worker_cmd> &q6,hls::stream<pb_global_worker_cmd> &q7)
{
    pb_global_worker_cmd stop={};stop.task_id=PB_DDR_NO_TASK;
    for(pb_hls_u32 p=0U;p<PB_DDR_PES;++p){
#pragma HLS UNROLL
        stop.pe_id=p;pb_ddr_send(p,stop,q0,q1,q2,q3,q4,q5,q6,q7);
    }
}

static void pb_ddr_window_scheduler(
    const pb_hls_u32 kind[PB_DDR_MAX_TASKS],const pb_hls_u32 aid[PB_DDR_MAX_TASKS],
    const pb_hls_u32 lid[PB_DDR_MAX_TASKS],const pb_hls_u32 uid[PB_DDR_MAX_TASKS],
    const pb_hls_u32 rows[PB_DDR_MAX_TASKS],const pb_hls_u32 cols[PB_DDR_MAX_TASKS],
    const pb_hls_u32 shared[PB_DDR_MAX_TASKS],const pb_hls_f32 eps[PB_DDR_MAX_TASKS],
    const pb_hls_u32 dep[PB_DDR_MAX_TASKS],const pb_hls_u32 succ_ptr[PB_DDR_MAX_TASKS+1U],
    const pb_hls_u32 succ_idx[PB_DDR_MAX_EDGES],pb_hls_u32 task_count,pb_hls_u32 edge_count,
    pb_hls_u32 remaining[PB_DDR_MAX_TASKS],pb_hls_u32 task_state[PB_DDR_MAX_TASKS],
    pb_hls_u32 ready_queue[PB_DDR_MAX_TASKS],
    hls::stream<pb_global_worker_cmd> &q0,hls::stream<pb_global_worker_cmd> &q1,
    hls::stream<pb_global_worker_cmd> &q2,hls::stream<pb_global_worker_cmd> &q3,
    hls::stream<pb_global_worker_cmd> &q4,hls::stream<pb_global_worker_cmd> &q5,
    hls::stream<pb_global_worker_cmd> &q6,hls::stream<pb_global_worker_cmd> &q7,
    hls::stream<pb_hybrid_worker_done> &done,
    pb_hls_u32 issue_order[PB_DDR_MAX_TASKS],pb_hls_u32 issue_pe[PB_DDR_MAX_TASKS],
    pb_hls_u32 complete_order[PB_DDR_MAX_TASKS],pb_hls_u32 complete_pe[PB_DDR_MAX_TASKS],
    pb_hls_u32 complete_kind[PB_DDR_MAX_TASKS],pb_hls_u64 complete_cycles[PB_DDR_MAX_TASKS],
    pb_hls_u32 &issued,pb_hls_u32 &completed,pb_hls_u32 &max_inflight,
    pb_hls_u32 &max_window,pb_hls_u32 &ready_peak,pb_hls_u32 &refills,
    pb_hls_u64 &work,pb_hls_u32 &errors,pb_hls_u32 &status)
{
#pragma HLS INLINE off
    pb_global_worker_cmd window[PB_DDR_WINDOW_SIZE];
    pb_hls_u32 slot_state[PB_DDR_WINDOW_SIZE];
    pb_hls_u32 pe_task[PB_DDR_PES],pe_slot[PB_DDR_PES];
#pragma HLS ARRAY_PARTITION variable=window complete dim=1
#pragma HLS ARRAY_PARTITION variable=slot_state complete dim=1
#pragma HLS ARRAY_PARTITION variable=pe_task complete
#pragma HLS ARRAY_PARTITION variable=pe_slot complete
    issued=completed=max_inflight=max_window=ready_peak=refills=errors=0U;
    work=0U;status=PB_HY_FIFO_OK;
    if(task_count==0U||task_count>PB_DDR_MAX_TASKS||edge_count>PB_DDR_MAX_EDGES||
       succ_ptr[task_count]!=edge_count){
        status=PB_HY_FIFO_BAD_SIZE;pb_ddr_send_stops(q0,q1,q2,q3,q4,q5,q6,q7);return;
    }
    pb_hls_u32 ready_head=0U,ready_tail=0U;
    for(pb_hls_u32 i=0U;i<task_count;++i){
#pragma HLS PIPELINE II=1
        remaining[i]=dep[i];task_state[i]=PB_DDR_WAITING;
        if(!pb_ddr_valid_kind(kind[i])){
            ++errors;
#ifdef PB_TEST_DDR_WINDOW
            status=101U;
#else
            status=PB_HY_FIFO_PROTOCOL;
#endif
        }
        if(dep[i]==0U){ready_queue[ready_tail++]=i;task_state[i]=PB_DDR_QUEUED;}
    }
    if(ready_tail>ready_peak)ready_peak=ready_tail;
    for(pb_hls_u32 s=0U;s<PB_DDR_WINDOW_SIZE;++s){
#pragma HLS PIPELINE II=1
        slot_state[s]=PB_DDR_SLOT_FREE;window[s]={};
    }
    for(pb_hls_u32 p=0U;p<PB_DDR_PES;++p){
#pragma HLS UNROLL
        pe_task[p]=PB_DDR_NO_TASK;pe_slot[p]=PB_DDR_NO_TASK;
    }
    if(status!=PB_HY_FIFO_OK){pb_ddr_send_stops(q0,q1,q2,q3,q4,q5,q6,q7);return;}
    bool stop_sent=false,stop_seen=false;
    for(pb_hls_u64 guard=0U;guard<PB_DDR_MAX_CYCLES;++guard){
        for(pb_hls_u32 drain=0U;drain<PB_DDR_PES+1U;++drain){
            pb_hybrid_worker_done x;if(!done.read_nb(x))break;
            if(x.task_id==PB_DDR_NO_TASK){stop_seen=true;continue;}
            /* pe_slot is the unique ownership map established before the
             * command is published.  It avoids a priority scan of the whole
             * rolling window on every completion. */
            const pb_hls_u32 slot=x.window_slot;
            pb_hls_u32 completion_fault=0U;
            if(slot>=PB_DDR_WINDOW_SIZE)completion_fault|=1U;
            if(x.task_id>=task_count)completion_fault|=2U;
            if(x.pe_id>=PB_DDR_PES)completion_fault|=4U;
            if(x.pe_id<PB_DDR_PES&&pe_task[x.pe_id]!=x.task_id)completion_fault|=8U;
            if(x.pe_id<PB_DDR_PES&&pe_slot[x.pe_id]!=slot)completion_fault|=16U;
            if(x.task_id<task_count&&x.kind!=kind[x.task_id])completion_fault|=32U;
            if(x.status!=PB_HLS_OK)completion_fault|=64U;
            const bool malformed=completion_fault!=0U;
            /* slot_state, pe_task and pe_slot are the authoritative on-chip
             * ownership records.  Re-reading task_state here is redundant
             * and can observe the preceding AXI write before its response in
             * a DATAFLOW implementation, falsely rejecting a valid done
             * event.  task_state remains an externally visible audit log. */
            if(malformed){
#ifdef PB_TEST_DDR_WINDOW
                /* Test builds retain the exact completion fault and worker
                 * status so a DATAFLOW/cosim failure is actionable. */
                errors=completion_fault|((slot&255U)<<8)|(x.status<<16)|
                       ((x.pe_id&15U)<<24);
                status=1000U+completion_fault;
#else
                ++errors;
                status=PB_HY_FIFO_PROTOCOL;
#endif
                continue;
            }
            const pb_hls_u32 t=x.task_id;
            task_state[t]=PB_DDR_COMPLETE;slot_state[slot]=PB_DDR_SLOT_FREE;
            pe_task[x.pe_id]=PB_DDR_NO_TASK;pe_slot[x.pe_id]=PB_DDR_NO_TASK;
            complete_order[completed]=t;complete_pe[completed]=x.pe_id;
            complete_kind[completed]=x.kind;complete_cycles[completed]=x.cycles;
            work+=x.cycles;++completed;
            const pb_hls_u32 begin=succ_ptr[t],end=succ_ptr[t+1U];
            if(end<begin||end>edge_count){++errors;status=PB_HY_FIFO_BAD_GRAPH;continue;}
            for(pb_hls_u32 e=begin;e<end;++e){
                const pb_hls_u32 s=succ_idx[e];
                /* remaining>0 implies WAITING: this scheduler is the sole
                 * writer and changes state only when the count reaches zero.
                 * Avoid a redundant DDR state read on the release path. */
                if(s>=task_count||remaining[s]==0U){
                    ++errors;status=PB_HY_FIFO_BAD_GRAPH;continue;
                }
                const pb_hls_u32 next=remaining[s]-1U;remaining[s]=next;
                if(next==0U){
                    if(ready_tail>=task_count){++errors;status=PB_HY_FIFO_BAD_GRAPH;}
                    else{ready_queue[ready_tail++]=s;task_state[s]=PB_DDR_QUEUED;}
                }
            }
            const pb_hls_u32 queued=ready_tail-ready_head;if(queued>ready_peak)ready_peak=queued;
        }
        for(pb_hls_u32 fill=0U;fill<PB_DDR_WINDOW_SIZE;++fill){
            if(ready_head>=ready_tail)break;
            pb_hls_u32 free_slot=PB_DDR_NO_TASK;
            for(pb_hls_u32 s=0U;s<PB_DDR_WINDOW_SIZE;++s){
#pragma HLS UNROLL
                if(free_slot==PB_DDR_NO_TASK&&slot_state[s]==PB_DDR_SLOT_FREE)free_slot=s;
            }
            if(free_slot==PB_DDR_NO_TASK)break;
            const pb_hls_u32 t=ready_queue[ready_head++];
            /* Only this scheduler appends to ready_queue, immediately after
             * marking the task QUEUED.  Re-reading that state from DDR here
             * created a second dependent AXI transaction and the 15.6 ns
             * critical path. */
            if(t>=task_count){++errors;status=PB_HY_FIFO_BAD_GRAPH;continue;}
            window[free_slot]=pb_ddr_load_cmd(t,kind,aid,lid,uid,rows,cols,shared,eps);
            if(!pb_ddr_valid_kind(window[free_slot].kind)){
                ++errors;
#ifdef PB_TEST_DDR_WINDOW
                status=102U;
#else
                status=PB_HY_FIFO_PROTOCOL;
#endif
                task_state[t]=PB_DDR_WAITING;continue;
            }
            slot_state[free_slot]=PB_DDR_SLOT_READY;task_state[t]=PB_DDR_WINDOW_READY;++refills;
        }
        for(pb_hls_u32 s=0U;s<PB_DDR_WINDOW_SIZE;++s){
#pragma HLS PIPELINE II=1
            if(slot_state[s]!=PB_DDR_SLOT_READY)continue;
            const pb_hls_u32 base=window[s].kind==PB_LU_SHARED_SSSSM?PB_DDR_SSSSM_BASE:0U;
            const pb_hls_u32 limit=window[s].kind==PB_LU_SHARED_SSSSM?PB_DDR_PES:PB_DDR_LU_PES;
            pb_hls_u32 pe=PB_DDR_NO_TASK;
            for(pb_hls_u32 p=base;p<limit;++p){
#pragma HLS UNROLL
                if(pe==PB_DDR_NO_TASK&&pe_task[p]==PB_DDR_NO_TASK)pe=p;
            }
            if(pe==PB_DDR_NO_TASK)continue;
            /* Publish a fully formed command value.  Writing individual
             * fields of window[s] and reading the whole record for the FIFO
             * in the same pipelined iteration lets HLS schedule the stream
             * write before the field update. */
            pb_global_worker_cmd issued_cmd=window[s];
            issued_cmd.pe_id=pe;issued_cmd.window_slot=s;
            window[s]=issued_cmd;
            slot_state[s]=PB_DDR_SLOT_INFLIGHT;
            task_state[issued_cmd.task_id]=PB_DDR_INFLIGHT;
            pe_task[pe]=issued_cmd.task_id;pe_slot[pe]=s;
            pb_ddr_send(pe,issued_cmd,q0,q1,q2,q3,q4,q5,q6,q7);
            issue_order[issued]=issued_cmd.task_id;issue_pe[issued]=pe;++issued;
        }
        pb_hls_u32 occupancy=0U;
        for(pb_hls_u32 s=0U;s<PB_DDR_WINDOW_SIZE;++s){
#pragma HLS UNROLL
            if(slot_state[s]!=PB_DDR_SLOT_FREE)++occupancy;
        }
        if(occupancy>max_window)max_window=occupancy;
        const pb_hls_u32 inflight=issued-completed;if(inflight>max_inflight)max_inflight=inflight;
        if(completed==task_count&&!stop_sent){pb_ddr_send_stops(q0,q1,q2,q3,q4,q5,q6,q7);stop_sent=true;}
        if(stop_sent&&stop_seen)break;
        if(completed<task_count&&inflight==0U&&occupancy==0U&&ready_head==ready_tail){
            status=PB_HY_FIFO_DEADLOCK;++errors;pb_ddr_send_stops(q0,q1,q2,q3,q4,q5,q6,q7);stop_sent=true;
        }
    }
    if(!stop_sent)pb_ddr_send_stops(q0,q1,q2,q3,q4,q5,q6,q7);
    if((completed!=task_count||!stop_seen)&&status==PB_HY_FIFO_OK){status=PB_HY_FIFO_DEADLOCK;++errors;}
}

static void pb_ddr_arbiter(
    hls::stream<pb_global_worker_cmd> &q0,hls::stream<pb_global_worker_cmd> &q1,
    hls::stream<pb_global_worker_cmd> &q2,hls::stream<pb_global_worker_cmd> &q3,
    hls::stream<pb_global_worker_cmd> &q4,hls::stream<pb_global_worker_cmd> &q5,
    hls::stream<pb_global_worker_cmd> &q6,hls::stream<pb_global_worker_cmd> &q7,
    hls::stream<pb_global_worker_cmd> &out)
{
#pragma HLS INLINE off
    bool ended[PB_DDR_PES]={false,false,false,false,false,false,false,false};pb_hls_u32 ends=0U;
    for(pb_hls_u64 guard=0U;guard<PB_DDR_MAX_CYCLES&&ends<PB_DDR_PES;++guard){
#pragma HLS PIPELINE II=1
        pb_global_worker_cmd c;bool got=false;
        if(!ended[0]&&q0.read_nb(c))got=true;else if(!ended[1]&&q1.read_nb(c))got=true;
        else if(!ended[2]&&q2.read_nb(c))got=true;else if(!ended[3]&&q3.read_nb(c))got=true;
        else if(!ended[4]&&q4.read_nb(c))got=true;else if(!ended[5]&&q5.read_nb(c))got=true;
        else if(!ended[6]&&q6.read_nb(c))got=true;else if(!ended[7]&&q7.read_nb(c))got=true;
        if(!got)continue;
        if(c.task_id==PB_DDR_NO_TASK){if(c.pe_id<PB_DDR_PES&&!ended[c.pe_id]){ended[c.pe_id]=true;++ends;}}
        else out.write(c);
    }
    pb_global_worker_cmd stop={};stop.task_id=PB_DDR_NO_TASK;out.write(stop);
}

static void pb_ddr_staged_worker(
    hls::stream<pb_global_worker_cmd> &in,hls::stream<pb_hybrid_worker_done> &out,
    const pb_global_matrix_desc *desc,pb_hls_u32 matrix_count,pb_hls_u32 matrix_capacity,
    const pb_hls_u32 *ptr_pool,pb_hls_u32 ptr_capacity,
    const pb_hls_u32 *pack_pool,pb_hls_u32 pack_capacity,
    pb_hls_lword *lane0,pb_hls_lword *lane1,pb_hls_lword *lane2,pb_hls_lword *lane3,
    pb_hls_u32 lane_capacity,
    pb_hls_u32 &committed,pb_hls_u64 &read_bytes,pb_hls_u64 &write_bytes)
{
#pragma HLS INLINE off
    pb_hls_u32 ap[PB_STAGED_PTR_CAP],app[PB_STAGED_PTR_CAP],lp[PB_STAGED_PTR_CAP],lpp[PB_STAGED_PTR_CAP],up[PB_STAGED_PTR_CAP],upp[PB_STAGED_PTR_CAP];
    pb_hls_lword a0[PB_STAGED_LANE_CAP],a1[PB_STAGED_LANE_CAP],a2[PB_STAGED_LANE_CAP],a3[PB_STAGED_LANE_CAP];
    pb_hls_lword l0[PB_STAGED_LANE_CAP],l1[PB_STAGED_LANE_CAP],l2[PB_STAGED_LANE_CAP],l3[PB_STAGED_LANE_CAP];
    pb_hls_lword u0[PB_STAGED_LANE_CAP],u1[PB_STAGED_LANE_CAP],u2[PB_STAGED_LANE_CAP],u3[PB_STAGED_LANE_CAP];
    committed=0U;read_bytes=write_bytes=0U;
    for(pb_hls_u64 guard=0U;guard<PB_DDR_MAX_CYCLES;++guard){
        pb_global_worker_cmd c;if(!in.read_nb(c))continue;
        if(c.task_id==PB_DDR_NO_TASK){pb_hybrid_worker_done stop={};stop.task_id=PB_DDR_NO_TASK;out.write(stop);return;}
        pb_hls_u64 rb=0U,wb=0U;pb_hls_u32 ks=PB_HLS_OK;
        pb_coherent_staged_dispatch_runtime_flat(c,desc,matrix_count,matrix_capacity,
            ptr_pool,ptr_capacity,pack_pool,pack_capacity,lane0,lane1,lane2,lane3,lane_capacity,
            ap,app,a0,a1,a2,a3,lp,lpp,l0,l1,l2,l3,up,upp,u0,u1,u2,u3,rb,wb,ks);
        read_bytes+=rb;write_bytes+=wb;if(ks==PB_HLS_OK)++committed;
        pb_hybrid_worker_done d={};d.task_id=c.task_id;d.pe_id=c.pe_id;d.kind=c.kind;d.status=ks;
        d.window_slot=c.window_slot;
        d.cycles=ks==PB_HLS_OK?pb_ddr_work(c):0U;out.write(d);
    }
}

/* RTL smoke path used when PB_DDR_RTL_SAFE is defined.  It deliberately
 * keeps the same runtime descriptor validation, staging buffers, arithmetic
 * workers, and canonical lane write-back as the DATAFLOW scheduler, but
 * executes one ready task at a time.  This isolates AXI/pool correctness from
 * the non-blocking FIFO merge, whose XSIM implementation can otherwise stop
 * at time zero before any descriptor transaction is observable.  The normal
 * build does not define this macro and keeps the rolling-window DATAFLOW
 * implementation below. */
static void pb_ddr_window_sequential(
    const pb_hls_u32 kind[PB_DDR_MAX_TASKS],const pb_hls_u32 aid[PB_DDR_MAX_TASKS],
    const pb_hls_u32 lid[PB_DDR_MAX_TASKS],const pb_hls_u32 uid[PB_DDR_MAX_TASKS],
    const pb_hls_u32 rows[PB_DDR_MAX_TASKS],const pb_hls_u32 cols[PB_DDR_MAX_TASKS],
    const pb_hls_u32 shared[PB_DDR_MAX_TASKS],const pb_hls_f32 eps[PB_DDR_MAX_TASKS],
    const pb_hls_u32 dep[PB_DDR_MAX_TASKS],const pb_hls_u32 sp[PB_DDR_MAX_TASKS+1U],
    const pb_hls_u32 si[PB_DDR_MAX_EDGES],pb_hls_u32 tasks,pb_hls_u32 edges,
    pb_hls_u32 remaining[PB_DDR_MAX_TASKS],pb_hls_u32 state[PB_DDR_MAX_TASKS],
    pb_hls_u32 ready_queue[PB_DDR_MAX_TASKS],
    const pb_global_matrix_desc *desc,pb_hls_u32 matrices,pb_hls_u32 matrix_capacity,
    const pb_hls_u32 *ptr,pb_hls_u32 ptr_capacity,
    const pb_hls_u32 *pack,pb_hls_u32 pack_capacity,
    pb_hls_lword *lane0,pb_hls_lword *lane1,pb_hls_lword *lane2,pb_hls_lword *lane3,
    pb_hls_u32 lane_capacity,
    pb_hls_u32 issue_order[PB_DDR_MAX_TASKS],pb_hls_u32 issue_pe[PB_DDR_MAX_TASKS],
    pb_hls_u32 complete_order[PB_DDR_MAX_TASKS],pb_hls_u32 complete_pe[PB_DDR_MAX_TASKS],
    pb_hls_u32 complete_kind[PB_DDR_MAX_TASKS],pb_hls_u64 complete_cycles[PB_DDR_MAX_TASKS],
    pb_hls_u32 &issued,pb_hls_u32 &completed,pb_hls_u32 &committed,
    pb_hls_u32 &max_inflight,pb_hls_u32 &max_window,pb_hls_u32 &ready_peak,
    pb_hls_u32 &refills,pb_hls_u64 &work,pb_hls_u64 &read_bytes,pb_hls_u64 &write_bytes,
    pb_hls_u32 &errors,pb_hls_u32 &status)
{
#pragma HLS INLINE off
    pb_hls_u32 queue_head=0U,queue_tail=0U;
    /* Keep the control state on chip for the RTL-safe path.  AXI writes to
     * remaining_dep/task_state are posted transactions; reading those same
     * locations immediately can observe the old value in simulation (and is
     * also an unnecessary DDR round trip in hardware). */
    pb_hls_u32 rem_local[PB_DDR_MAX_TASKS],state_local[PB_DDR_MAX_TASKS];
    pb_hls_u32 rq_local[PB_DDR_MAX_TASKS];
    issued=completed=committed=max_inflight=max_window=ready_peak=refills=errors=0U;
    work=read_bytes=write_bytes=0U;status=PB_HY_FIFO_OK;
    if(tasks==0U||tasks>PB_DDR_MAX_TASKS||edges>PB_DDR_MAX_EDGES||sp[tasks]!=edges){
        status=PB_HY_FIFO_BAD_SIZE;return;
    }
    for(pb_hls_u32 i=0U;i<tasks;++i){
#pragma HLS PIPELINE II=1
        rem_local[i]=dep[i];state_local[i]=PB_DDR_WAITING;
        if(!pb_ddr_valid_kind(kind[i])){++errors;status=PB_HY_FIFO_PROTOCOL;}
        if(dep[i]==0U){rq_local[queue_tail++]=i;state_local[i]=PB_DDR_QUEUED;}
    }
    ready_peak=queue_tail;
    if(status!=PB_HY_FIFO_OK)return;
    pb_staged_slot slot;
    pb_hls_u32 ap[PB_STAGED_PTR_CAP],app[PB_STAGED_PTR_CAP],lp[PB_STAGED_PTR_CAP],lpp[PB_STAGED_PTR_CAP],up[PB_STAGED_PTR_CAP],upp[PB_STAGED_PTR_CAP];
    pb_hls_lword a0[PB_STAGED_LANE_CAP],a1[PB_STAGED_LANE_CAP],a2[PB_STAGED_LANE_CAP],a3[PB_STAGED_LANE_CAP];
    pb_hls_lword l0[PB_STAGED_LANE_CAP],l1[PB_STAGED_LANE_CAP],l2[PB_STAGED_LANE_CAP],l3[PB_STAGED_LANE_CAP];
    pb_hls_lword u0[PB_STAGED_LANE_CAP],u1[PB_STAGED_LANE_CAP],u2[PB_STAGED_LANE_CAP],u3[PB_STAGED_LANE_CAP];
    for(pb_hls_u64 guard=0U;guard<PB_DDR_MAX_CYCLES&&completed<tasks;++guard){
        if(queue_head>=queue_tail){status=PB_HY_FIFO_DEADLOCK;++errors;break;}
        const pb_hls_u32 t=rq_local[queue_head++];
        if(t>=tasks||state_local[t]!=PB_DDR_QUEUED){status=PB_HY_FIFO_BAD_GRAPH;++errors;break;}
        pb_global_worker_cmd c=pb_ddr_load_cmd(t,kind,aid,lid,uid,rows,cols,shared,eps);
        c.pe_id=(c.kind==PB_LU_SHARED_SSSSM)?4U:0U;c.window_slot=0U;
        state_local[t]=PB_DDR_INFLIGHT;issue_order[issued]=t;issue_pe[issued]=c.pe_id;++issued;
        ++refills;max_window=1U;max_inflight=1U;
        pb_hls_u64 rb=0U,wb=0U;pb_hls_u32 ks=PB_HLS_OK;
        pb_coherent_staged_dispatch_runtime_flat(c,desc,matrices,matrix_capacity,
            ptr,ptr_capacity,pack,pack_capacity,lane0,lane1,lane2,lane3,lane_capacity,
            ap,app,a0,a1,a2,a3,lp,lpp,l0,l1,l2,l3,up,upp,u0,u1,u2,u3,rb,wb,ks);
        read_bytes+=rb;write_bytes+=wb;
        if(ks!=PB_HLS_OK){status=PB_HY_FIFO_PROTOCOL;++errors;break;}
        state_local[t]=PB_DDR_COMPLETE;complete_order[completed]=t;complete_pe[completed]=c.pe_id;
        complete_kind[completed]=c.kind;complete_cycles[completed]=pb_ddr_work(c);
        work+=pb_ddr_work(c);++completed;++committed;
        const pb_hls_u32 begin=sp[t],end=sp[t+1U];
        if(end<begin||end>edges){status=PB_HY_FIFO_BAD_GRAPH;++errors;break;}
        for(pb_hls_u32 e=begin;e<end;++e){
            const pb_hls_u32 s=si[e];
            if(s>=tasks||rem_local[s]==0U){status=PB_HY_FIFO_BAD_GRAPH;++errors;break;}
            --rem_local[s];
            if(rem_local[s]==0U){rq_local[queue_tail++]=s;state_local[s]=PB_DDR_QUEUED;}
        }
        const pb_hls_u32 queued=queue_tail-queue_head;if(queued>ready_peak)ready_peak=queued;
    }
    for(pb_hls_u32 i=0U;i<tasks;++i){
#pragma HLS PIPELINE II=1
        remaining[i]=rem_local[i];state[i]=state_local[i];
    }
    for(pb_hls_u32 i=0U;i<queue_tail;++i){
#pragma HLS PIPELINE II=1
        ready_queue[i]=rq_local[i];
    }
    if(completed!=tasks&&status==PB_HY_FIFO_OK){status=PB_HY_FIFO_DEADLOCK;++errors;}
}

/* Software model of the same rolling-window policy.  Kernel calls are
 * synchronous in CSim, but done records are consumed on the next iteration. */
static void pb_ddr_window_csim(
    const pb_hls_u32 kind[PB_DDR_MAX_TASKS],const pb_hls_u32 aid[PB_DDR_MAX_TASKS],
    const pb_hls_u32 lid[PB_DDR_MAX_TASKS],const pb_hls_u32 uid[PB_DDR_MAX_TASKS],
    const pb_hls_u32 rows[PB_DDR_MAX_TASKS],const pb_hls_u32 cols[PB_DDR_MAX_TASKS],
    const pb_hls_u32 shared[PB_DDR_MAX_TASKS],const pb_hls_f32 eps[PB_DDR_MAX_TASKS],
    const pb_hls_u32 dep[PB_DDR_MAX_TASKS],const pb_hls_u32 sp[PB_DDR_MAX_TASKS+1U],
    const pb_hls_u32 si[PB_DDR_MAX_EDGES],pb_hls_u32 tasks,pb_hls_u32 edges,
    pb_hls_u32 rem[PB_DDR_MAX_TASKS],pb_hls_u32 state[PB_DDR_MAX_TASKS],pb_hls_u32 rq[PB_DDR_MAX_TASKS],
    const pb_global_matrix_desc *desc,pb_hls_u32 matrices,pb_hls_u32 matrix_capacity,
    const pb_hls_u32 *ptr,pb_hls_u32 ptr_capacity,
    const pb_hls_u32 *pack,pb_hls_u32 pack_capacity,
    pb_hls_lword *x0,pb_hls_lword *x1,pb_hls_lword *x2,pb_hls_lword *x3,
    pb_hls_u32 lane_capacity,
    pb_hls_u32 io[PB_DDR_MAX_TASKS],pb_hls_u32 ip[PB_DDR_MAX_TASKS],pb_hls_u32 co[PB_DDR_MAX_TASKS],
    pb_hls_u32 cp[PB_DDR_MAX_TASKS],pb_hls_u32 ck[PB_DDR_MAX_TASKS],pb_hls_u64 cc[PB_DDR_MAX_TASKS],
    pb_hls_u32 &issued,pb_hls_u32 &completed,pb_hls_u32 &committed,pb_hls_u32 &max_inflight,
    pb_hls_u32 &max_window,pb_hls_u32 &ready_peak,pb_hls_u32 &refills,pb_hls_u64 &work,
    pb_hls_u64 &read_bytes,pb_hls_u64 &write_bytes,pb_hls_u32 &errors,pb_hls_u32 &status)
{
    pb_global_worker_cmd window[PB_DDR_WINDOW_SIZE]={};pb_hls_u32 ws[PB_DDR_WINDOW_SIZE]={};
    pb_hls_u32 pe_task[PB_DDR_PES],pe_slot[PB_DDR_PES];pb_hybrid_worker_done pending[PB_DDR_PES];bool valid[PB_DDR_PES]={};
    issued=completed=committed=max_inflight=max_window=ready_peak=refills=errors=0U;work=read_bytes=write_bytes=0U;status=PB_HY_FIFO_OK;
    if(tasks==0U||tasks>PB_DDR_MAX_TASKS||edges>PB_DDR_MAX_EDGES||sp[tasks]!=edges){status=PB_HY_FIFO_BAD_SIZE;return;}
    pb_hls_u32 head=0U,tail=0U;
    for(pb_hls_u32 i=0U;i<tasks;++i){rem[i]=dep[i];state[i]=PB_DDR_WAITING;if(!pb_ddr_valid_kind(kind[i])){status=PB_HY_FIFO_PROTOCOL;++errors;return;}if(!dep[i]){rq[tail++]=i;state[i]=PB_DDR_QUEUED;}}
    ready_peak=tail;for(pb_hls_u32 p=0U;p<PB_DDR_PES;++p){pe_task[p]=pe_slot[p]=PB_DDR_NO_TASK;}
    static pb_staged_slot slot;
    for(pb_hls_u64 cycle=0U;cycle<PB_DDR_MAX_CYCLES&&completed<tasks;++cycle){
        for(pb_hls_u32 p=0U;p<PB_DDR_PES;++p){
            if(!valid[p])continue;const pb_hybrid_worker_done d=pending[p];valid[p]=false;
            const pb_hls_u32 s=d.window_slot;
            pb_hls_u32 fault=0U;
            if(s>=PB_DDR_WINDOW_SIZE)fault|=1U;
            if(pe_slot[p]!=s)fault|=2U;
            if(pe_task[p]!=d.task_id)fault|=4U;
            if(d.status!=PB_HLS_OK)fault|=8U;
            if(fault){
                status=2000U+fault;
                errors=fault|((s&255U)<<8)|(d.status<<16)|((p&15U)<<24);
                return;
            }
            const pb_hls_u32 t=d.task_id;co[completed]=t;cp[completed]=p;ck[completed]=d.kind;cc[completed]=d.cycles;work+=d.cycles;++completed;
            state[t]=PB_DDR_COMPLETE;ws[s]=PB_DDR_SLOT_FREE;pe_task[p]=pe_slot[p]=PB_DDR_NO_TASK;
            const pb_hls_u32 b=sp[t],e=sp[t+1U];if(e<b||e>edges){status=PB_HY_FIFO_BAD_GRAPH;++errors;return;}
            for(pb_hls_u32 j=b;j<e;++j){const pb_hls_u32 n=si[j];if(n>=tasks||!rem[n]||state[n]!=PB_DDR_WAITING){status=PB_HY_FIFO_BAD_GRAPH;++errors;return;}--rem[n];if(!rem[n]){if(tail>=tasks){status=PB_HY_FIFO_BAD_GRAPH;++errors;return;}rq[tail++]=n;state[n]=PB_DDR_QUEUED;}}
        }
        const pb_hls_u32 queued=tail-head;if(queued>ready_peak)ready_peak=queued;
        for(pb_hls_u32 f=0U;f<PB_DDR_WINDOW_SIZE&&head<tail;++f){pb_hls_u32 s=PB_DDR_NO_TASK;for(pb_hls_u32 x=0U;x<PB_DDR_WINDOW_SIZE;++x)if(s==PB_DDR_NO_TASK&&!ws[x])s=x;if(s==PB_DDR_NO_TASK)break;const pb_hls_u32 t=rq[head++];if(state[t]!=PB_DDR_QUEUED){status=PB_HY_FIFO_BAD_GRAPH;++errors;return;}window[s]=pb_ddr_load_cmd(t,kind,aid,lid,uid,rows,cols,shared,eps);ws[s]=PB_DDR_SLOT_READY;state[t]=PB_DDR_WINDOW_READY;++refills;}
        for(pb_hls_u32 s=0U;s<PB_DDR_WINDOW_SIZE;++s){if(ws[s]!=PB_DDR_SLOT_READY)continue;const pb_hls_u32 base=window[s].kind==PB_LU_SHARED_SSSSM?4U:0U,limit=window[s].kind==PB_LU_SHARED_SSSSM?8U:4U;pb_hls_u32 pe=PB_DDR_NO_TASK;for(pb_hls_u32 p=base;p<limit;++p)if(pe==PB_DDR_NO_TASK&&pe_task[p]==PB_DDR_NO_TASK)pe=p;if(pe==PB_DDR_NO_TASK)continue;window[s].pe_id=pe;window[s].window_slot=s;ws[s]=PB_DDR_SLOT_INFLIGHT;state[window[s].task_id]=PB_DDR_INFLIGHT;pe_task[pe]=window[s].task_id;pe_slot[pe]=s;io[issued]=window[s].task_id;ip[issued]=pe;++issued;pb_hls_u64 rb=0U,wb=0U;pb_hls_u32 ks=PB_HLS_OK;pb_coherent_staged_dispatch_runtime(window[s],desc,matrices,matrix_capacity,ptr,ptr_capacity,pack,pack_capacity,x0,x1,x2,x3,lane_capacity,slot,rb,wb,ks);read_bytes+=rb;write_bytes+=wb;if(ks==PB_HLS_OK)++committed;pending[pe]={};pending[pe].task_id=window[s].task_id;pending[pe].pe_id=pe;pending[pe].kind=window[s].kind;pending[pe].status=ks;pending[pe].window_slot=s;pending[pe].cycles=ks==PB_HLS_OK?pb_ddr_work(window[s]):0U;valid[pe]=true;}
        pb_hls_u32 occupancy=0U;for(pb_hls_u32 s=0U;s<PB_DDR_WINDOW_SIZE;++s)if(ws[s])++occupancy;if(occupancy>max_window)max_window=occupancy;const pb_hls_u32 inflight=issued-completed;if(inflight>max_inflight)max_inflight=inflight;
        if(completed<tasks&&inflight==0U&&occupancy==0U&&head==tail){status=PB_HY_FIFO_DEADLOCK;++errors;return;}
    }
    if(completed!=tasks){status=PB_HY_FIFO_DEADLOCK;++errors;}
}

extern "C" void pb_hybrid_ddr_window_dependency_flat(
    const pb_hls_u32 task_kind[PB_DDR_MAX_TASKS],const pb_hls_u32 task_a_matrix[PB_DDR_MAX_TASKS],
    const pb_hls_u32 task_l_matrix[PB_DDR_MAX_TASKS],const pb_hls_u32 task_u_matrix[PB_DDR_MAX_TASKS],
    const pb_hls_u32 task_a_rows[PB_DDR_MAX_TASKS],const pb_hls_u32 task_a_cols[PB_DDR_MAX_TASKS],
    const pb_hls_u32 task_shared_dim[PB_DDR_MAX_TASKS],const pb_hls_f32 task_pivot_eps[PB_DDR_MAX_TASKS],
    const pb_hls_u32 dependency_count[PB_DDR_MAX_TASKS],const pb_hls_u32 successor_ptr[PB_DDR_MAX_TASKS+1U],
    const pb_hls_u32 successor_idx[PB_DDR_MAX_EDGES],pb_hls_u32 task_count,pb_hls_u32 edge_count,
    pb_hls_u32 remaining_dep[PB_DDR_MAX_TASKS],pb_hls_u32 task_state[PB_DDR_MAX_TASKS],pb_hls_u32 ready_queue[PB_DDR_MAX_TASKS],
    const pb_hls_u32 matrix_desc_words[PB_GLOBAL_MAX_MATRICES*PB_GLOBAL_DESC_WORDS],
    pb_hls_u32 matrix_count,pb_hls_u32 matrix_capacity,
    const pb_hls_u32 *ptr_pool,pb_hls_u32 ptr_pool_capacity,
    const pb_hls_u32 *pack_ptr_pool,pb_hls_u32 pack_ptr_pool_capacity,
    pb_hls_lword *lane0_pool,pb_hls_lword *lane1_pool,
    pb_hls_lword *lane2_pool,pb_hls_lword *lane3_pool,pb_hls_u32 lane_pool_capacity,
    pb_hls_u32 issue_order[PB_DDR_MAX_TASKS],pb_hls_u32 issue_pe[PB_DDR_MAX_TASKS],
    pb_hls_u32 completion_order[PB_DDR_MAX_TASKS],pb_hls_u32 completion_pe[PB_DDR_MAX_TASKS],
    pb_hls_u32 completion_kind[PB_DDR_MAX_TASKS],pb_hls_u64 completion_cycles[PB_DDR_MAX_TASKS],
    pb_hls_u32 &issued_count,pb_hls_u32 &completed_count,pb_hls_u32 &committed_count,
    pb_hls_u32 &max_inflight,pb_hls_u32 &max_window_occupancy,pb_hls_u32 &ready_queue_peak,
    pb_hls_u32 &window_refills,pb_hls_u64 &total_work_cycles,pb_hls_u64 &total_read_bytes,
    pb_hls_u64 &total_write_bytes,pb_hls_u32 &protocol_errors,pb_hls_u32 &status)
{
#pragma HLS INTERFACE m_axi port=task_kind offset=slave bundle=gmem_dag depth=PB_DDR_MAX_TASKS
#pragma HLS INTERFACE m_axi port=task_a_matrix offset=slave bundle=gmem_dag depth=PB_DDR_MAX_TASKS
#pragma HLS INTERFACE m_axi port=task_l_matrix offset=slave bundle=gmem_dag depth=PB_DDR_MAX_TASKS
#pragma HLS INTERFACE m_axi port=task_u_matrix offset=slave bundle=gmem_dag depth=PB_DDR_MAX_TASKS
#pragma HLS INTERFACE m_axi port=task_a_rows offset=slave bundle=gmem_dag depth=PB_DDR_MAX_TASKS
#pragma HLS INTERFACE m_axi port=task_a_cols offset=slave bundle=gmem_dag depth=PB_DDR_MAX_TASKS
#pragma HLS INTERFACE m_axi port=task_shared_dim offset=slave bundle=gmem_dag depth=PB_DDR_MAX_TASKS
#pragma HLS INTERFACE m_axi port=task_pivot_eps offset=slave bundle=gmem_dag depth=PB_DDR_MAX_TASKS
#pragma HLS INTERFACE m_axi port=dependency_count offset=slave bundle=gmem_dag depth=PB_DDR_MAX_TASKS
#pragma HLS INTERFACE m_axi port=successor_ptr offset=slave bundle=gmem_dag depth=PB_DDR_MAX_TASKS+1
#pragma HLS INTERFACE m_axi port=successor_idx offset=slave bundle=gmem_dag depth=PB_DDR_MAX_EDGES
#pragma HLS INTERFACE m_axi port=remaining_dep offset=slave bundle=gmem_remaining depth=PB_DDR_MAX_TASKS
#pragma HLS INTERFACE m_axi port=task_state offset=slave bundle=gmem_task_state depth=PB_DDR_MAX_TASKS
#pragma HLS INTERFACE m_axi port=ready_queue offset=slave bundle=gmem_ready depth=PB_DDR_MAX_TASKS
#pragma HLS INTERFACE m_axi port=matrix_desc_words offset=slave bundle=gmem_desc depth=PB_GLOBAL_MAX_MATRICES*PB_GLOBAL_DESC_WORDS
#pragma HLS INTERFACE m_axi port=ptr_pool offset=slave bundle=gmem_meta depth=PB_GLOBAL_PTR_POOL_CAP
#pragma HLS INTERFACE m_axi port=pack_ptr_pool offset=slave bundle=gmem_meta depth=PB_GLOBAL_PACK_POOL_CAP
#pragma HLS INTERFACE m_axi port=lane0_pool offset=slave bundle=gmem_lane0 depth=PB_GLOBAL_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=lane1_pool offset=slave bundle=gmem_lane1 depth=PB_GLOBAL_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=lane2_pool offset=slave bundle=gmem_lane2 depth=PB_GLOBAL_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=lane3_pool offset=slave bundle=gmem_lane3 depth=PB_GLOBAL_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=issue_order offset=slave bundle=gmem_event depth=PB_DDR_MAX_TASKS
#pragma HLS INTERFACE m_axi port=issue_pe offset=slave bundle=gmem_event depth=PB_DDR_MAX_TASKS
#pragma HLS INTERFACE m_axi port=completion_order offset=slave bundle=gmem_event depth=PB_DDR_MAX_TASKS
#pragma HLS INTERFACE m_axi port=completion_pe offset=slave bundle=gmem_event depth=PB_DDR_MAX_TASKS
#pragma HLS INTERFACE m_axi port=completion_kind offset=slave bundle=gmem_event depth=PB_DDR_MAX_TASKS
#pragma HLS INTERFACE m_axi port=completion_cycles offset=slave bundle=gmem_event depth=PB_DDR_MAX_TASKS
#pragma HLS INTERFACE s_axilite port=task_count bundle=control
#pragma HLS INTERFACE s_axilite port=edge_count bundle=control
#pragma HLS INTERFACE s_axilite port=matrix_count bundle=control
#pragma HLS INTERFACE s_axilite port=matrix_capacity bundle=control
#pragma HLS INTERFACE s_axilite port=ptr_pool_capacity bundle=control
#pragma HLS INTERFACE s_axilite port=pack_ptr_pool_capacity bundle=control
#pragma HLS INTERFACE s_axilite port=lane_pool_capacity bundle=control
#pragma HLS INTERFACE s_axilite port=issued_count bundle=control
#pragma HLS INTERFACE s_axilite port=completed_count bundle=control
#pragma HLS INTERFACE s_axilite port=committed_count bundle=control
#pragma HLS INTERFACE s_axilite port=max_inflight bundle=control
#pragma HLS INTERFACE s_axilite port=max_window_occupancy bundle=control
#pragma HLS INTERFACE s_axilite port=ready_queue_peak bundle=control
#pragma HLS INTERFACE s_axilite port=window_refills bundle=control
#pragma HLS INTERFACE s_axilite port=total_work_cycles bundle=control
#pragma HLS INTERFACE s_axilite port=total_read_bytes bundle=control
#pragma HLS INTERFACE s_axilite port=total_write_bytes bundle=control
#pragma HLS INTERFACE s_axilite port=protocol_errors bundle=control
#pragma HLS INTERFACE s_axilite port=status bundle=control
#pragma HLS INTERFACE s_axilite port=return bundle=control
    /* matrix_desc_words is a runtime-sized descriptor allocation supplied by
     * the PS.  Never read beyond matrix_capacity: doing so would turn an
     * exact host allocation into an implicit PB_GLOBAL_MAX_MATRICES-sized
     * allocation.  The compiled descriptor table remains the hard upper
     * bound of this IP ABI. */
    if (matrix_count == 0U || matrix_count > matrix_capacity ||
        matrix_capacity > PB_GLOBAL_MAX_MATRICES) {
        issued_count = completed_count = committed_count = 0U;
        max_inflight = max_window_occupancy = ready_queue_peak = 0U;
        window_refills = 0U;
        total_work_cycles = total_read_bytes = total_write_bytes = 0U;
        protocol_errors = 1U;
        status = PB_HY_FIFO_BAD_SIZE;
        return;
    }
    /* Descriptor records are transferred as scalar 32-bit words.  This
     * avoids the aggregate-m_axi packing ambiguity in Vitis HLS 2022.2 while
     * retaining the pointer-free descriptor ABI in the internal workers. */
    pb_global_matrix_desc matrix_desc[PB_GLOBAL_MAX_MATRICES];
    for(pb_hls_u32 i=0U;i<matrix_capacity;++i){
#pragma HLS PIPELINE II=1
        const pb_hls_u32 b=i*PB_GLOBAL_DESC_WORDS;
        matrix_desc[i].rows=matrix_desc_words[b+0U];
        matrix_desc[i].cols=matrix_desc_words[b+1U];
        matrix_desc[i].nnz=matrix_desc_words[b+2U];
        matrix_desc[i].packed_words=matrix_desc_words[b+3U];
        matrix_desc[i].ptr_offset=matrix_desc_words[b+4U];
        matrix_desc[i].ptr_length=matrix_desc_words[b+5U];
        matrix_desc[i].pack_ptr_offset=matrix_desc_words[b+6U];
        matrix_desc[i].pack_ptr_length=matrix_desc_words[b+7U];
        matrix_desc[i].lane_offset=matrix_desc_words[b+8U];
        matrix_desc[i].lane_length=matrix_desc_words[b+9U];
        matrix_desc[i].reserved0=matrix_desc_words[b+10U];
        matrix_desc[i].reserved1=matrix_desc_words[b+11U];
        matrix_desc[i].reserved2=matrix_desc_words[b+12U];
        matrix_desc[i].reserved3=matrix_desc_words[b+13U];
        matrix_desc[i].reserved4=matrix_desc_words[b+14U];
        matrix_desc[i].reserved5=matrix_desc_words[b+15U];
    }
#ifndef __SYNTHESIS__
    pb_ddr_window_csim(task_kind,task_a_matrix,task_l_matrix,task_u_matrix,task_a_rows,task_a_cols,
        task_shared_dim,task_pivot_eps,dependency_count,successor_ptr,successor_idx,task_count,edge_count,
        remaining_dep,task_state,ready_queue,matrix_desc,matrix_count,matrix_capacity,
        ptr_pool,ptr_pool_capacity,pack_ptr_pool,pack_ptr_pool_capacity,lane0_pool,
        lane1_pool,lane2_pool,lane3_pool,lane_pool_capacity,issue_order,issue_pe,completion_order,completion_pe,completion_kind,
        completion_cycles,issued_count,completed_count,committed_count,max_inflight,max_window_occupancy,
        ready_queue_peak,window_refills,total_work_cycles,total_read_bytes,total_write_bytes,protocol_errors,status);
    return;
#endif
 #ifdef PB_DDR_RTL_SAFE
    pb_ddr_window_sequential(task_kind,task_a_matrix,task_l_matrix,task_u_matrix,task_a_rows,task_a_cols,
        task_shared_dim,task_pivot_eps,dependency_count,successor_ptr,successor_idx,task_count,edge_count,
        remaining_dep,task_state,ready_queue,matrix_desc,matrix_count,matrix_capacity,ptr_pool,ptr_pool_capacity,
        pack_ptr_pool,pack_ptr_pool_capacity,lane0_pool,lane1_pool,lane2_pool,lane3_pool,lane_pool_capacity,
        issue_order,issue_pe,completion_order,completion_pe,completion_kind,completion_cycles,issued_count,
        completed_count,committed_count,max_inflight,max_window_occupancy,ready_queue_peak,window_refills,
        total_work_cycles,total_read_bytes,total_write_bytes,protocol_errors,status);
    return;
 #else
    hls::stream<pb_global_worker_cmd> q0("ddr_q0"),q1("ddr_q1"),q2("ddr_q2"),q3("ddr_q3"),q4("ddr_q4"),q5("ddr_q5"),q6("ddr_q6"),q7("ddr_q7"),exec("ddr_exec");
    hls::stream<pb_hybrid_worker_done> done("ddr_done");
#pragma HLS STREAM variable=q0 depth=PB_DDR_FIFO_DEPTH
#pragma HLS STREAM variable=q1 depth=PB_DDR_FIFO_DEPTH
#pragma HLS STREAM variable=q2 depth=PB_DDR_FIFO_DEPTH
#pragma HLS STREAM variable=q3 depth=PB_DDR_FIFO_DEPTH
#pragma HLS STREAM variable=q4 depth=PB_DDR_FIFO_DEPTH
#pragma HLS STREAM variable=q5 depth=PB_DDR_FIFO_DEPTH
#pragma HLS STREAM variable=q6 depth=PB_DDR_FIFO_DEPTH
#pragma HLS STREAM variable=q7 depth=PB_DDR_FIFO_DEPTH
#pragma HLS STREAM variable=exec depth=PB_DDR_FIFO_DEPTH
#pragma HLS STREAM variable=done depth=PB_DDR_FIFO_DEPTH
#pragma HLS DATAFLOW
    pb_ddr_window_scheduler(task_kind,task_a_matrix,task_l_matrix,task_u_matrix,task_a_rows,task_a_cols,
        task_shared_dim,task_pivot_eps,dependency_count,successor_ptr,successor_idx,task_count,edge_count,
        remaining_dep,task_state,ready_queue,q0,q1,q2,q3,q4,q5,q6,q7,done,issue_order,issue_pe,
        completion_order,completion_pe,completion_kind,completion_cycles,issued_count,completed_count,
        max_inflight,max_window_occupancy,ready_queue_peak,window_refills,total_work_cycles,protocol_errors,status);
    pb_ddr_arbiter(q0,q1,q2,q3,q4,q5,q6,q7,exec);
    pb_ddr_staged_worker(exec,done,matrix_desc,matrix_count,matrix_capacity,
        ptr_pool,ptr_pool_capacity,pack_ptr_pool,pack_ptr_pool_capacity,
        lane0_pool,lane1_pool,lane2_pool,lane3_pool,lane_pool_capacity,
        committed_count,total_read_bytes,total_write_bytes);
 #endif
}

#include "hybrid_coherent_dependency_scheduler.h"
#include "hybrid_event_fifo_scheduler.h"

#define PB_COH_PES 8U
#define PB_COH_LU_PES 4U
#define PB_COH_SSSSM_BASE 4U
#define PB_COH_FIFO_DEPTH 8U
#define PB_COH_NO_TASK 0xffffffffU
#ifndef PB_COH_MAX_CYCLES
#define PB_COH_MAX_CYCLES 1000000000U
#endif

enum pb_coh_state {
    PB_COH_BLOCKED=0U, PB_COH_READY=1U,
    PB_COH_INFLIGHT=2U, PB_COH_COMPLETE=3U
};

static bool pb_coh_valid_kind(pb_hls_u32 kind)
{
    return kind<=PB_LU_SHARED_SSSSM;
}

static pb_hls_u64 pb_coh_work(const pb_global_worker_cmd &cmd)
{
    const pb_hls_u64 m=cmd.a_rows,n=cmd.a_cols,k=cmd.shared_dim;
    if(cmd.kind==PB_LU_SHARED_GETRF)return m*m*m+1U;
    if(cmd.kind==PB_LU_SHARED_GESSM||cmd.kind==PB_LU_SHARED_TSTRF)
        return m*n*k+1U;
    return 2U*m*n*k+1U;
}

static void pb_coh_send(pb_hls_u32 pe,const pb_global_worker_cmd &cmd,
    hls::stream<pb_global_worker_cmd> &q0,
    hls::stream<pb_global_worker_cmd> &q1,
    hls::stream<pb_global_worker_cmd> &q2,
    hls::stream<pb_global_worker_cmd> &q3,
    hls::stream<pb_global_worker_cmd> &q4,
    hls::stream<pb_global_worker_cmd> &q5,
    hls::stream<pb_global_worker_cmd> &q6,
    hls::stream<pb_global_worker_cmd> &q7)
{
    if(pe==0U)q0.write(cmd);else if(pe==1U)q1.write(cmd);
    else if(pe==2U)q2.write(cmd);else if(pe==3U)q3.write(cmd);
    else if(pe==4U)q4.write(cmd);else if(pe==5U)q5.write(cmd);
    else if(pe==6U)q6.write(cmd);else q7.write(cmd);
}

static void pb_coh_send_stops(
    hls::stream<pb_global_worker_cmd> &q0,
    hls::stream<pb_global_worker_cmd> &q1,
    hls::stream<pb_global_worker_cmd> &q2,
    hls::stream<pb_global_worker_cmd> &q3,
    hls::stream<pb_global_worker_cmd> &q4,
    hls::stream<pb_global_worker_cmd> &q5,
    hls::stream<pb_global_worker_cmd> &q6,
    hls::stream<pb_global_worker_cmd> &q7)
{
    pb_global_worker_cmd stop={};stop.task_id=PB_COH_NO_TASK;
    for(pb_hls_u32 pe=0U;pe<PB_COH_PES;++pe){
#pragma HLS UNROLL
        stop.pe_id=pe;pb_coh_send(pe,stop,q0,q1,q2,q3,q4,q5,q6,q7);
    }
}

static void pb_coh_scheduler(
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
    hls::stream<pb_global_worker_cmd> &q4,
    hls::stream<pb_global_worker_cmd> &q5,
    hls::stream<pb_global_worker_cmd> &q6,
    hls::stream<pb_global_worker_cmd> &q7,
    hls::stream<pb_hybrid_worker_done> &done,
    pb_hls_u32 issue_order[PB_GLOBAL_MAX_TASKS],
    pb_hls_u32 issue_pe[PB_GLOBAL_MAX_TASKS],
    pb_hls_u32 complete_order[PB_GLOBAL_MAX_TASKS],
    pb_hls_u32 complete_pe[PB_GLOBAL_MAX_TASKS],
    pb_hls_u32 complete_kind[PB_GLOBAL_MAX_TASKS],
    pb_hls_u64 complete_cycles[PB_GLOBAL_MAX_TASKS],
    pb_hls_u32 &issued,pb_hls_u32 &completed,pb_hls_u32 &max_inflight,
    pb_hls_u32 &reissued,pb_hls_u64 &work,pb_hls_u32 &errors,
    pb_hls_u32 &status)
{
#pragma HLS INLINE off
    pb_global_worker_cmd cmd[PB_GLOBAL_MAX_TASKS];
    pb_hls_u32 state[PB_GLOBAL_MAX_TASKS],remaining[PB_GLOBAL_MAX_TASKS];
    pb_hls_u32 pe_task[PB_COH_PES],pe_busy[PB_COH_PES];
#pragma HLS ARRAY_PARTITION variable=pe_task complete
#pragma HLS ARRAY_PARTITION variable=pe_busy complete
    issued=completed=max_inflight=reissued=errors=0U;work=0U;
    status=PB_HY_FIFO_OK;
    const bool bad_size=task_count==0U||task_count>PB_GLOBAL_MAX_TASKS||
                        succ_ptr[task_count]>PB_GLOBAL_MAX_EDGES;
    if(bad_size){status=PB_HY_FIFO_BAD_SIZE;pb_coh_send_stops(q0,q1,q2,q3,q4,q5,q6,q7);return;}
    for(pb_hls_u32 i=0U;i<PB_GLOBAL_MAX_TASKS;++i){
#pragma HLS PIPELINE II=1
        cmd[i]={};cmd[i].task_id=i;cmd[i].kind=kind[i];
        cmd[i].a_matrix=aid[i];cmd[i].l_matrix=lid[i];cmd[i].u_matrix=uid[i];
        cmd[i].a_rows=rows[i];cmd[i].a_cols=cols[i];
        cmd[i].shared_dim=shared[i];cmd[i].pivot_eps=eps[i];
        remaining[i]=dep[i];state[i]=remaining[i]==0U?PB_COH_READY:PB_COH_BLOCKED;
        if(i<task_count&&!pb_coh_valid_kind(kind[i])){++errors;status=PB_HY_FIFO_PROTOCOL;}
    }
    for(pb_hls_u32 p=0U;p<PB_COH_PES;++p){
#pragma HLS UNROLL
        pe_task[p]=PB_COH_NO_TASK;pe_busy[p]=0U;
    }
    if(status!=PB_HY_FIFO_OK){pb_coh_send_stops(q0,q1,q2,q3,q4,q5,q6,q7);return;}
    bool stop_sent=false,stop_seen=false;
    for(pb_hls_u64 cycle=0U;cycle<PB_COH_MAX_CYCLES;++cycle){
        for(pb_hls_u32 d=0U;d<PB_COH_PES+1U;++d){
            pb_hybrid_worker_done x;
            if(!done.read_nb(x))break;
            if(x.task_id==PB_COH_NO_TASK){stop_seen=true;continue;}
            const bool malformed=x.task_id>=task_count||x.pe_id>=PB_COH_PES||
                (x.pe_id<PB_COH_PES&&pe_task[x.pe_id]!=x.task_id)||
                (x.task_id<task_count&&state[x.task_id]!=PB_COH_INFLIGHT)||
                (x.task_id<task_count&&x.kind!=cmd[x.task_id].kind)||
                x.status!=PB_HLS_OK;
            if(malformed){++errors;status=PB_HY_FIFO_PROTOCOL;continue;}
            const pb_hls_u32 t=x.task_id;
            state[t]=PB_COH_COMPLETE;pe_task[x.pe_id]=PB_COH_NO_TASK;
            pe_busy[x.pe_id]=0U;
            complete_order[completed]=t;complete_pe[completed]=x.pe_id;
            complete_kind[completed]=x.kind;complete_cycles[completed]=x.cycles;
            work+=x.cycles;++completed;
            const pb_hls_u32 b=succ_ptr[t],e=succ_ptr[t+1U];
            if(e<b||e>succ_ptr[task_count]){++errors;status=PB_HY_FIFO_BAD_GRAPH;continue;}
            for(pb_hls_u32 j=b;j<e;++j){
#pragma HLS PIPELINE II=1
                const pb_hls_u32 s=succ_idx[j];
                if(s>=task_count||remaining[s]==0U){++errors;status=PB_HY_FIFO_BAD_GRAPH;}
                else{--remaining[s];if(remaining[s]==0U)state[s]=PB_COH_READY;}
            }
        }
        for(pb_hls_u32 t=0U;t<task_count;++t){
#pragma HLS PIPELINE II=1
            if(state[t]!=PB_COH_READY)continue;
            const pb_hls_u32 base=cmd[t].kind==PB_LU_SHARED_SSSSM?PB_COH_SSSSM_BASE:0U;
            const pb_hls_u32 limit=cmd[t].kind==PB_LU_SHARED_SSSSM?PB_COH_PES:PB_COH_LU_PES;
            pb_hls_u32 chosen=PB_COH_NO_TASK;
            for(pb_hls_u32 p=base;p<limit;++p){
#pragma HLS UNROLL
                if(chosen==PB_COH_NO_TASK&&!pe_busy[p])chosen=p;
            }
            if(chosen==PB_COH_NO_TASK)continue;
            cmd[t].pe_id=chosen;state[t]=PB_COH_INFLIGHT;
            pe_task[chosen]=t;pe_busy[chosen]=1U;
            pb_coh_send(chosen,cmd[t],q0,q1,q2,q3,q4,q5,q6,q7);
            issue_order[issued]=t;issue_pe[issued]=chosen;++issued;
            if(issued>PB_COH_PES&&completed<issued)++reissued;
        }
        const pb_hls_u32 inflight=issued-completed;
        if(inflight>max_inflight)max_inflight=inflight;
        if(!stop_sent&&issued==task_count){
            pb_coh_send_stops(q0,q1,q2,q3,q4,q5,q6,q7);stop_sent=true;
        }
        if(completed==task_count&&stop_seen)break;
    }
    if(!stop_sent)pb_coh_send_stops(q0,q1,q2,q3,q4,q5,q6,q7);
    if((completed!=task_count||!stop_seen)&&status==PB_HY_FIFO_OK){
        status=PB_HY_FIFO_DEADLOCK;++errors;
    }
}

static void pb_coh_arbiter(
    hls::stream<pb_global_worker_cmd> &q0,
    hls::stream<pb_global_worker_cmd> &q1,
    hls::stream<pb_global_worker_cmd> &q2,
    hls::stream<pb_global_worker_cmd> &q3,
    hls::stream<pb_global_worker_cmd> &q4,
    hls::stream<pb_global_worker_cmd> &q5,
    hls::stream<pb_global_worker_cmd> &q6,
    hls::stream<pb_global_worker_cmd> &q7,
    hls::stream<pb_global_worker_cmd> &out)
{
#pragma HLS INLINE off
    bool ended[PB_COH_PES]={false,false,false,false,false,false,false,false};
    pb_hls_u32 ends=0U;
    for(pb_hls_u64 guard=0U;guard<PB_COH_MAX_CYCLES&&ends<PB_COH_PES;++guard){
#pragma HLS PIPELINE II=1
        pb_global_worker_cmd c;bool got=false;
        if(!ended[0]&&q0.read_nb(c))got=true;
        else if(!ended[1]&&q1.read_nb(c))got=true;
        else if(!ended[2]&&q2.read_nb(c))got=true;
        else if(!ended[3]&&q3.read_nb(c))got=true;
        else if(!ended[4]&&q4.read_nb(c))got=true;
        else if(!ended[5]&&q5.read_nb(c))got=true;
        else if(!ended[6]&&q6.read_nb(c))got=true;
        else if(!ended[7]&&q7.read_nb(c))got=true;
        if(!got)continue;
        if(c.task_id==PB_COH_NO_TASK){
            const pb_hls_u32 pe=c.pe_id;
            if(pe<PB_COH_PES&&!ended[pe]){ended[pe]=true;++ends;}
        }else out.write(c);
    }
    pb_global_worker_cmd stop={};stop.task_id=PB_COH_NO_TASK;out.write(stop);
}

static void pb_coh_staged_worker(
    hls::stream<pb_global_worker_cmd> &in,
    hls::stream<pb_hybrid_worker_done> &out,
    const pb_global_matrix_desc desc[PB_GLOBAL_MAX_MATRICES],
    pb_hls_u32 matrix_count,
    const pb_hls_u32 ptr_pool[PB_GLOBAL_PTR_POOL_CAP],
    const pb_hls_u32 pack_pool[PB_GLOBAL_PACK_POOL_CAP],
    pb_hls_lword lane0[PB_GLOBAL_LANE_POOL_CAP],
    pb_hls_lword lane1[PB_GLOBAL_LANE_POOL_CAP],
    pb_hls_lword lane2[PB_GLOBAL_LANE_POOL_CAP],
    pb_hls_lword lane3[PB_GLOBAL_LANE_POOL_CAP],
    pb_hls_u32 &committed,pb_hls_u64 &read_bytes,pb_hls_u64 &write_bytes)
{
#pragma HLS INLINE off
    pb_hls_u32 a_ptr[PB_STAGED_PTR_CAP],a_pack[PB_STAGED_PTR_CAP];
    pb_hls_u32 l_ptr[PB_STAGED_PTR_CAP],l_pack[PB_STAGED_PTR_CAP];
    pb_hls_u32 u_ptr[PB_STAGED_PTR_CAP],u_pack[PB_STAGED_PTR_CAP];
    pb_hls_lword a0[PB_STAGED_LANE_CAP],a1[PB_STAGED_LANE_CAP];
    pb_hls_lword a2[PB_STAGED_LANE_CAP],a3[PB_STAGED_LANE_CAP];
    pb_hls_lword l0[PB_STAGED_LANE_CAP],l1[PB_STAGED_LANE_CAP];
    pb_hls_lword l2[PB_STAGED_LANE_CAP],l3[PB_STAGED_LANE_CAP];
    pb_hls_lword u0[PB_STAGED_LANE_CAP],u1[PB_STAGED_LANE_CAP];
    pb_hls_lword u2[PB_STAGED_LANE_CAP],u3[PB_STAGED_LANE_CAP];
    committed=0U;read_bytes=0U;write_bytes=0U;
    for(pb_hls_u64 guard=0U;guard<PB_COH_MAX_CYCLES;++guard){
        pb_global_worker_cmd cmd;
        if(!in.read_nb(cmd))continue;
        if(cmd.task_id==PB_COH_NO_TASK){
            pb_hybrid_worker_done stop={};stop.task_id=PB_COH_NO_TASK;
            out.write(stop);return;
        }
        pb_hls_u64 task_read=0U,task_write=0U;pb_hls_u32 kernel_status=PB_HLS_OK;
        pb_coherent_staged_dispatch_flat(cmd,desc,matrix_count,ptr_pool,pack_pool,
            lane0,lane1,lane2,lane3,a_ptr,a_pack,a0,a1,a2,a3,
            l_ptr,l_pack,l0,l1,l2,l3,u_ptr,u_pack,u0,u1,u2,u3,
            task_read,task_write,kernel_status);
        read_bytes+=task_read;write_bytes+=task_write;
        /* Strict ordering contract: dispatch returns only after the canonical
         * writeback loops finish.  The commit counter and done event are
         * therefore both downstream of the AXI write phase. */
        if(kernel_status==PB_HLS_OK)++committed;
        pb_hybrid_worker_done done={};done.task_id=cmd.task_id;
        done.pe_id=cmd.pe_id;done.kind=cmd.kind;done.status=kernel_status;
        done.cycles=kernel_status==PB_HLS_OK?pb_coh_work(cmd):0U;
        out.write(done);
    }
}

/* CSim reference for the cyclic DATAFLOW graph.  Arithmetic and commit are
 * identical to RTL; completions are intentionally consumed one scheduler
 * iteration later so dependency release remains event-driven. */
static void pb_coh_csim(
    const pb_hls_u32 kind[PB_GLOBAL_MAX_TASKS],const pb_hls_u32 aid[PB_GLOBAL_MAX_TASKS],
    const pb_hls_u32 lid[PB_GLOBAL_MAX_TASKS],const pb_hls_u32 uid[PB_GLOBAL_MAX_TASKS],
    const pb_hls_u32 rows[PB_GLOBAL_MAX_TASKS],const pb_hls_u32 cols[PB_GLOBAL_MAX_TASKS],
    const pb_hls_u32 shared[PB_GLOBAL_MAX_TASKS],const pb_hls_f32 eps[PB_GLOBAL_MAX_TASKS],
    const pb_hls_u32 dep[PB_GLOBAL_MAX_TASKS],const pb_hls_u32 succ_ptr[PB_GLOBAL_MAX_TASKS+1U],
    const pb_hls_u32 succ_idx[PB_GLOBAL_MAX_EDGES],pb_hls_u32 task_count,
    const pb_global_matrix_desc desc[PB_GLOBAL_MAX_MATRICES],pb_hls_u32 matrix_count,
    const pb_hls_u32 ptr_pool[PB_GLOBAL_PTR_POOL_CAP],const pb_hls_u32 pack_pool[PB_GLOBAL_PACK_POOL_CAP],
    pb_hls_lword lane0[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword lane1[PB_GLOBAL_LANE_POOL_CAP],
    pb_hls_lword lane2[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword lane3[PB_GLOBAL_LANE_POOL_CAP],
    pb_hls_u32 issue_order[PB_GLOBAL_MAX_TASKS],pb_hls_u32 issue_pe[PB_GLOBAL_MAX_TASKS],
    pb_hls_u32 complete_order[PB_GLOBAL_MAX_TASKS],pb_hls_u32 complete_pe[PB_GLOBAL_MAX_TASKS],
    pb_hls_u32 complete_kind[PB_GLOBAL_MAX_TASKS],pb_hls_u64 complete_cycles[PB_GLOBAL_MAX_TASKS],
    pb_hls_u32 &issued,pb_hls_u32 &completed,pb_hls_u32 &committed,pb_hls_u32 &max_inflight,
    pb_hls_u32 &reissued,pb_hls_u64 &work,pb_hls_u64 &read_bytes,pb_hls_u64 &write_bytes,
    pb_hls_u32 &errors,pb_hls_u32 &status)
{
    pb_hls_u32 state[PB_GLOBAL_MAX_TASKS]={},rem[PB_GLOBAL_MAX_TASKS]={};
    pb_hls_u32 pe_task[PB_COH_PES];
    pb_hybrid_worker_done pending[PB_COH_PES];bool valid[PB_COH_PES]={};
    issued=completed=committed=max_inflight=reissued=errors=0U;
    work=read_bytes=write_bytes=0U;status=PB_HY_FIFO_OK;
    if(task_count==0U||task_count>PB_GLOBAL_MAX_TASKS||
       succ_ptr[task_count]>PB_GLOBAL_MAX_EDGES){status=PB_HY_FIFO_BAD_SIZE;return;}
    for(pb_hls_u32 i=0U;i<task_count;++i){rem[i]=dep[i];state[i]=rem[i]?PB_COH_BLOCKED:PB_COH_READY;}
    for(pb_hls_u32 p=0U;p<PB_COH_PES;++p)pe_task[p]=PB_COH_NO_TASK;
    static pb_staged_slot slot;
    for(pb_hls_u32 cycle=0U;cycle<PB_COH_MAX_CYCLES&&completed<task_count;++cycle){
        for(pb_hls_u32 p=0U;p<PB_COH_PES;++p){
            if(!valid[p])continue;const pb_hybrid_worker_done x=pending[p];valid[p]=false;
            if(x.status!=PB_HLS_OK||x.task_id>=task_count||pe_task[p]!=x.task_id){++errors;status=PB_HY_FIFO_PROTOCOL;return;}
            const pb_hls_u32 t=x.task_id;state[t]=PB_COH_COMPLETE;pe_task[p]=PB_COH_NO_TASK;
            complete_order[completed]=t;complete_pe[completed]=p;complete_kind[completed]=x.kind;
            complete_cycles[completed]=x.cycles;work+=x.cycles;++completed;
            for(pb_hls_u32 e=succ_ptr[t];e<succ_ptr[t+1U];++e){const pb_hls_u32 s=succ_idx[e];if(s>=task_count||rem[s]==0U){++errors;status=PB_HY_FIFO_BAD_GRAPH;return;}--rem[s];if(rem[s]==0U)state[s]=PB_COH_READY;}
        }
        for(pb_hls_u32 t=0U;t<task_count;++t){
            if(state[t]!=PB_COH_READY)continue;const pb_hls_u32 base=kind[t]==PB_LU_SHARED_SSSSM?4U:0U;
            const pb_hls_u32 limit=kind[t]==PB_LU_SHARED_SSSSM?8U:4U;pb_hls_u32 pe=PB_COH_NO_TASK;
            for(pb_hls_u32 p=base;p<limit;++p)if(pe==PB_COH_NO_TASK&&pe_task[p]==PB_COH_NO_TASK)pe=p;
            if(pe==PB_COH_NO_TASK)continue;pb_global_worker_cmd c={};c.task_id=t;c.kind=kind[t];c.pe_id=pe;
            c.a_matrix=aid[t];c.l_matrix=lid[t];c.u_matrix=uid[t];c.a_rows=rows[t];c.a_cols=cols[t];c.shared_dim=shared[t];c.pivot_eps=eps[t];
            pb_hls_u64 rb=0U,wb=0U;pb_hls_u32 ks=PB_HLS_OK;
            pb_coherent_staged_dispatch(c,desc,matrix_count,ptr_pool,pack_pool,lane0,lane1,lane2,lane3,slot,rb,wb,ks);
            read_bytes+=rb;write_bytes+=wb;if(ks==PB_HLS_OK)++committed;
            pending[pe]={};pending[pe].task_id=t;pending[pe].pe_id=pe;pending[pe].kind=kind[t];pending[pe].status=ks;pending[pe].cycles=ks==PB_HLS_OK?pb_coh_work(c):0U;valid[pe]=true;
            state[t]=PB_COH_INFLIGHT;pe_task[pe]=t;issue_order[issued]=t;issue_pe[issued]=pe;++issued;
            if(issued>PB_COH_PES&&completed<issued)++reissued;
        }
        const pb_hls_u32 inflight=issued-completed;if(inflight>max_inflight)max_inflight=inflight;
    }
    if(completed!=task_count){status=PB_HY_FIFO_DEADLOCK;++errors;}
}

extern "C" void pb_hybrid_coherent_dependency_pool_stream_flat(
    const pb_hls_u32 task_kind[PB_GLOBAL_MAX_TASKS],const pb_hls_u32 task_a_matrix[PB_GLOBAL_MAX_TASKS],
    const pb_hls_u32 task_l_matrix[PB_GLOBAL_MAX_TASKS],const pb_hls_u32 task_u_matrix[PB_GLOBAL_MAX_TASKS],
    const pb_hls_u32 task_a_rows[PB_GLOBAL_MAX_TASKS],const pb_hls_u32 task_a_cols[PB_GLOBAL_MAX_TASKS],
    const pb_hls_u32 task_shared_dim[PB_GLOBAL_MAX_TASKS],const pb_hls_f32 task_pivot_eps[PB_GLOBAL_MAX_TASKS],
    const pb_hls_u32 dependency_count[PB_GLOBAL_MAX_TASKS],const pb_hls_u32 successor_ptr[PB_GLOBAL_MAX_TASKS+1U],
    const pb_hls_u32 successor_idx[PB_GLOBAL_MAX_EDGES],pb_hls_u32 task_count,
    const pb_global_matrix_desc matrix_desc[PB_GLOBAL_MAX_MATRICES],pb_hls_u32 matrix_count,
    const pb_hls_u32 ptr_pool[PB_GLOBAL_PTR_POOL_CAP],const pb_hls_u32 pack_ptr_pool[PB_GLOBAL_PACK_POOL_CAP],
    pb_hls_lword lane0_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword lane1_pool[PB_GLOBAL_LANE_POOL_CAP],
    pb_hls_lword lane2_pool[PB_GLOBAL_LANE_POOL_CAP],pb_hls_lword lane3_pool[PB_GLOBAL_LANE_POOL_CAP],
    pb_hls_u32 issue_order[PB_GLOBAL_MAX_TASKS],pb_hls_u32 issue_pe[PB_GLOBAL_MAX_TASKS],
    pb_hls_u32 completion_order[PB_GLOBAL_MAX_TASKS],pb_hls_u32 completion_pe[PB_GLOBAL_MAX_TASKS],
    pb_hls_u32 completion_kind[PB_GLOBAL_MAX_TASKS],pb_hls_u64 completion_cycles[PB_GLOBAL_MAX_TASKS],
    pb_hls_u32 &issued_count,pb_hls_u32 &completed_count,pb_hls_u32 &committed_count,
    pb_hls_u32 &max_inflight,pb_hls_u32 &reissued_while_active,pb_hls_u64 &total_work_cycles,
    pb_hls_u64 &total_read_bytes,pb_hls_u64 &total_write_bytes,pb_hls_u32 &protocol_errors,
    pb_hls_u32 &status)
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
#pragma HLS INTERFACE m_axi port=ptr_pool offset=slave bundle=gmem_meta
#pragma HLS INTERFACE m_axi port=pack_ptr_pool offset=slave bundle=gmem_meta
#pragma HLS INTERFACE m_axi port=lane0_pool offset=slave bundle=gmem_lane0
#pragma HLS INTERFACE m_axi port=lane1_pool offset=slave bundle=gmem_lane1
#pragma HLS INTERFACE m_axi port=lane2_pool offset=slave bundle=gmem_lane2
#pragma HLS INTERFACE m_axi port=lane3_pool offset=slave bundle=gmem_lane3
#pragma HLS INTERFACE m_axi port=issue_order offset=slave bundle=gmem_event
#pragma HLS INTERFACE m_axi port=issue_pe offset=slave bundle=gmem_event
#pragma HLS INTERFACE m_axi port=completion_order offset=slave bundle=gmem_event
#pragma HLS INTERFACE m_axi port=completion_pe offset=slave bundle=gmem_event
#pragma HLS INTERFACE m_axi port=completion_kind offset=slave bundle=gmem_event
#pragma HLS INTERFACE m_axi port=completion_cycles offset=slave bundle=gmem_event
#pragma HLS INTERFACE s_axilite port=return bundle=control
#ifndef __SYNTHESIS__
    pb_coh_csim(task_kind,task_a_matrix,task_l_matrix,task_u_matrix,
        task_a_rows,task_a_cols,task_shared_dim,task_pivot_eps,
        dependency_count,successor_ptr,successor_idx,task_count,
        matrix_desc,matrix_count,ptr_pool,pack_ptr_pool,lane0_pool,lane1_pool,
        lane2_pool,lane3_pool,issue_order,issue_pe,completion_order,
        completion_pe,completion_kind,completion_cycles,issued_count,
        completed_count,committed_count,max_inflight,reissued_while_active,
        total_work_cycles,total_read_bytes,total_write_bytes,protocol_errors,status);
    return;
#endif
    hls::stream<pb_global_worker_cmd> q0("coh_q0"),q1("coh_q1"),q2("coh_q2"),q3("coh_q3");
    hls::stream<pb_global_worker_cmd> q4("coh_q4"),q5("coh_q5"),q6("coh_q6"),q7("coh_q7");
    hls::stream<pb_global_worker_cmd> exec("coh_exec");
    hls::stream<pb_hybrid_worker_done> done("coh_done");
#pragma HLS STREAM variable=q0 depth=PB_COH_FIFO_DEPTH
#pragma HLS STREAM variable=q1 depth=PB_COH_FIFO_DEPTH
#pragma HLS STREAM variable=q2 depth=PB_COH_FIFO_DEPTH
#pragma HLS STREAM variable=q3 depth=PB_COH_FIFO_DEPTH
#pragma HLS STREAM variable=q4 depth=PB_COH_FIFO_DEPTH
#pragma HLS STREAM variable=q5 depth=PB_COH_FIFO_DEPTH
#pragma HLS STREAM variable=q6 depth=PB_COH_FIFO_DEPTH
#pragma HLS STREAM variable=q7 depth=PB_COH_FIFO_DEPTH
#pragma HLS STREAM variable=exec depth=PB_COH_FIFO_DEPTH
#pragma HLS STREAM variable=done depth=PB_COH_FIFO_DEPTH
#pragma HLS DATAFLOW
    pb_coh_scheduler(task_kind,task_a_matrix,task_l_matrix,task_u_matrix,
        task_a_rows,task_a_cols,task_shared_dim,task_pivot_eps,
        dependency_count,successor_ptr,successor_idx,task_count,
        q0,q1,q2,q3,q4,q5,q6,q7,done,issue_order,issue_pe,completion_order,
        completion_pe,completion_kind,completion_cycles,issued_count,
        completed_count,max_inflight,reissued_while_active,total_work_cycles,
        protocol_errors,status);
    pb_coh_arbiter(q0,q1,q2,q3,q4,q5,q6,q7,exec);
    pb_coh_staged_worker(exec,done,matrix_desc,matrix_count,ptr_pool,
        pack_ptr_pool,lane0_pool,lane1_pool,lane2_pool,lane3_pool,
        committed_count,total_read_bytes,total_write_bytes);
}

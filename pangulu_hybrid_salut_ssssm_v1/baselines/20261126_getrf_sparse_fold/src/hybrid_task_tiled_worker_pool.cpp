#include "hybrid_task_tiled_worker_pool.h"
#include "hybrid_worker_pool.h"
#include "hybrid_real_worker_pool.h"
#include <hls_stream.h>

static bool pb_task_desc_valid(const pb_global_matrix_desc &d,
                               pb_hls_u32 matrix_count, pb_hls_u32 id)
{
#pragma HLS INLINE
    return id < matrix_count && d.rows != 0U && d.cols != 0U &&
           d.ptr_length >= d.cols + 1U &&
           d.pack_ptr_length >= d.cols + 1U &&
           d.lane_length >= d.packed_words;
}

static bool pb_task_ranges_valid(const pb_global_matrix_desc &d,
                                 pb_hls_u32 ptr_cap, pb_hls_u32 pack_cap,
                                 pb_hls_u32 lane_cap)
{
#pragma HLS INLINE
    return d.ptr_length <= ptr_cap && d.pack_ptr_length <= pack_cap &&
           d.lane_length <= lane_cap &&
           d.ptr_offset <= ptr_cap - d.ptr_length &&
           d.pack_ptr_offset <= pack_cap - d.pack_ptr_length &&
           d.lane_offset <= lane_cap - d.lane_length;
}

static pb_hls_u32 pb_task_pe(pb_hls_u32 kind, pb_hls_u32 task_id)
{
#pragma HLS INLINE
    /* Four logical LU slots and four SSSSM slots.  The modulo assignment is
     * deterministic and is retained in the descriptor/completion trace. */
    return kind == PB_LU_SHARED_SSSSM ?
        4U + (task_id & 3U) : (task_id & 3U);
}

static pb_hls_u32 pb_task_tiles(pb_hls_u32 rows)
{
#pragma HLS INLINE
    return rows == 0U ? 0U : (rows + PB_TASK_TILE_ROWS - 1U) / PB_TASK_TILE_ROWS;
}

static void pb_task_real_pool_dispatch(
    pb_hls_u32 task_id, pb_hls_u32 kind, pb_hls_u32 pe,
    pb_hls_u32 a_rows, pb_hls_u32 a_cols, pb_hls_u32 shared_dim,
    pb_hls_f32 pivot_eps,
    const pb_global_matrix_desc &a, const pb_global_matrix_desc &l,
    const pb_global_matrix_desc &u,
    const pb_hls_u32 *ptr_pool, const pb_hls_u32 *pack_pool,
    pb_hls_lword *lane0, pb_hls_lword *lane1,
    pb_hls_lword *lane2, pb_hls_lword *lane3,
    pb_hls_u32 &kernel_status, pb_hls_u32 &protocol_errors,
    pb_hybrid_worker_debug debug[8])
{
#pragma HLS INLINE off
#ifndef PB_TASK_TILED_LEGACY_POOL_DISPATCH
    /* This scheduler issues exactly one task at a time.  Do not route that
     * single command through eight DATAFLOW processes whose slot views alias
     * the same external arrays: Vitis HLS 2022.2 only preserved the memory
     * write ports of worker 0 and silently dropped writeback from workers
     * 1--7.  A shared dispatch datapath preserves the selected PE in the
     * trace while giving every task one unambiguous read/write memory owner.
     * A genuinely concurrent 4+4 pool must instead expose independent AXI
     * masters or an explicit writeback arbiter. */
    for (pb_hls_u32 i=0U;i<8U;++i) {
#pragma HLS UNROLL
        debug[i].heartbeat=0U;
        debug[i].command_received=0U;
        debug[i].sentinel_seen=0U;
        debug[i].done_emitted=0U;
        debug[i].watchdog_timeout=0U;
    }
    kernel_status=PB_HLS_OK;
    pb_hybrid_worker_dispatch(
        pe,kind,
        ptr_pool+a.ptr_offset,pack_pool+a.pack_ptr_offset,
        lane0+a.lane_offset,lane1+a.lane_offset,
        lane2+a.lane_offset,lane3+a.lane_offset,
        ptr_pool+l.ptr_offset,pack_pool+l.pack_ptr_offset,
        lane0+l.lane_offset,lane1+l.lane_offset,
        lane2+l.lane_offset,lane3+l.lane_offset,
        ptr_pool+u.ptr_offset,pack_pool+u.pack_ptr_offset,
        lane0+u.lane_offset,lane1+u.lane_offset,
        lane2+u.lane_offset,lane3+u.lane_offset,
        a_rows,a_cols,shared_dim,pivot_eps,kernel_status);
    debug[pe].heartbeat=1U;
    debug[pe].command_received=1U;
    debug[pe].done_emitted=1U;
#else
    hls::stream<pb_hybrid_worker_cmd> c0,c1,c2,c3,c4,c5,c6,c7;
    hls::stream<pb_hybrid_worker_done> done;
#pragma HLS STREAM variable=c0 depth=PB_REAL_FIFO_DEPTH
#pragma HLS STREAM variable=c1 depth=PB_REAL_FIFO_DEPTH
#pragma HLS STREAM variable=c2 depth=PB_REAL_FIFO_DEPTH
#pragma HLS STREAM variable=c3 depth=PB_REAL_FIFO_DEPTH
#pragma HLS STREAM variable=c4 depth=PB_REAL_FIFO_DEPTH
#pragma HLS STREAM variable=c5 depth=PB_REAL_FIFO_DEPTH
#pragma HLS STREAM variable=c6 depth=PB_REAL_FIFO_DEPTH
#pragma HLS STREAM variable=c7 depth=PB_REAL_FIFO_DEPTH
#pragma HLS STREAM variable=done depth=PB_REAL_FIFO_DEPTH
    pb_hybrid_worker_cmd cmd={};
    cmd.task_id=task_id; cmd.kind=kind; cmd.pe_id=pe;
    cmd.a_rows=a_rows; cmd.a_cols=a_cols; cmd.shared_dim=shared_dim;
    cmd.pivot_eps=pivot_eps;
    pb_hybrid_worker_cmd stop={}; stop.task_id=0xffffffffU;
    /* The real pool uses a short command window.  Idle slots receive one
     * sentinel; the selected slot receives its command followed by a
     * sentinel, so every worker emits a termination event and the merge stage
     * can retire the batch deterministically. */
    if (pe==0U) { c0.write(cmd); c0.write(stop); } else c0.write(stop);
    if (pe==1U) { c1.write(cmd); c1.write(stop); } else c1.write(stop);
    if (pe==2U) { c2.write(cmd); c2.write(stop); } else c2.write(stop);
    if (pe==3U) { c3.write(cmd); c3.write(stop); } else c3.write(stop);
    if (pe==4U) { c4.write(cmd); c4.write(stop); } else c4.write(stop);
    if (pe==5U) { c5.write(cmd); c5.write(stop); } else c5.write(stop);
    if (pe==6U) { c6.write(cmd); c6.write(stop); } else c6.write(stop);
    if (pe==7U) { c7.write(cmd); c7.write(stop); } else c7.write(stop);
    pb_hybrid_real_slot_view views[8];
#pragma HLS ARRAY_PARTITION variable=views complete
    for (pb_hls_u32 i=0U;i<8U;++i) {
#pragma HLS UNROLL
        views[i].a_ptr=ptr_pool+a.ptr_offset;
        views[i].a_pack_ptr=pack_pool+a.pack_ptr_offset;
        views[i].a_lane0=lane0+a.lane_offset; views[i].a_lane1=lane1+a.lane_offset;
        views[i].a_lane2=lane2+a.lane_offset; views[i].a_lane3=lane3+a.lane_offset;
        views[i].l_ptr=ptr_pool+l.ptr_offset;
        views[i].l_pack_ptr=pack_pool+l.pack_ptr_offset;
        views[i].l_lane0=lane0+l.lane_offset; views[i].l_lane1=lane1+l.lane_offset;
        views[i].l_lane2=lane2+l.lane_offset; views[i].l_lane3=lane3+l.lane_offset;
        views[i].u_ptr=ptr_pool+u.ptr_offset;
        views[i].u_pack_ptr=pack_pool+u.pack_ptr_offset;
        views[i].u_lane0=lane0+u.lane_offset; views[i].u_lane1=lane1+u.lane_offset;
        views[i].u_lane2=lane2+u.lane_offset; views[i].u_lane3=lane3+u.lane_offset;
    }
    pb_hybrid_worker_debug d0={},d1={},d2={},d3={},d4={},d5={},d6={},d7={};
    pb_hybrid_real_worker_pool8_stream(
        c0,c1,c2,c3,c4,c5,c6,c7,done,views,
        d0,d1,d2,d3,d4,d5,d6,d7,
        PB_REAL_WORKER_WATCHDOG_CYCLES,protocol_errors);
    debug[0]=d0; debug[1]=d1; debug[2]=d2; debug[3]=d3;
    debug[4]=d4; debug[5]=d5; debug[6]=d6; debug[7]=d7;
    kernel_status=PB_HLS_BAD_PATTERN;
    const pb_hybrid_worker_done event=done.read();
    if (event.task_id==task_id && event.pe_id==pe) {
        kernel_status=event.status;
    } else {
        ++protocol_errors;
    }
#endif
}

extern "C" void pb_hybrid_task_tiled_worker_pool_exact(
    const pb_hls_u32 task_kind[PB_GLOBAL_MAX_TASKS],
    const pb_hls_u32 task_a_matrix[PB_GLOBAL_MAX_TASKS],
    const pb_hls_u32 task_l_matrix[PB_GLOBAL_MAX_TASKS],
    const pb_hls_u32 task_u_matrix[PB_GLOBAL_MAX_TASKS],
    const pb_hls_u32 task_a_rows[PB_GLOBAL_MAX_TASKS],
    const pb_hls_u32 task_a_cols[PB_GLOBAL_MAX_TASKS],
    const pb_hls_u32 task_shared_dim[PB_GLOBAL_MAX_TASKS],
    const pb_hls_f32 task_pivot_eps[PB_GLOBAL_MAX_TASKS],
    const pb_hls_u32 dependency_count[PB_GLOBAL_MAX_TASKS],
    const pb_hls_u32 successor_ptr[PB_GLOBAL_MAX_TASKS + 1U],
    const pb_hls_u32 successor_idx[PB_GLOBAL_MAX_EDGES],
    pb_hls_u32 task_count,
    const pb_global_matrix_desc matrix_desc[PB_GLOBAL_MAX_MATRICES],
    pb_hls_u32 matrix_count,
    const pb_hls_u32 a_ptr_pool[PB_GLOBAL_PTR_POOL_CAP],
    const pb_hls_u32 a_pack_ptr_pool[PB_GLOBAL_PACK_POOL_CAP],
    pb_hls_lword a_lane0_pool[PB_GLOBAL_LANE_POOL_CAP],
    pb_hls_lword a_lane1_pool[PB_GLOBAL_LANE_POOL_CAP],
    pb_hls_lword a_lane2_pool[PB_GLOBAL_LANE_POOL_CAP],
    pb_hls_lword a_lane3_pool[PB_GLOBAL_LANE_POOL_CAP],
    pb_hls_u32 issue_order[PB_GLOBAL_MAX_TASKS],
    pb_hls_u32 issue_pe[PB_GLOBAL_MAX_TASKS],
    pb_hls_u32 completion_order[PB_GLOBAL_MAX_TASKS],
    pb_hls_u32 completion_pe[PB_GLOBAL_MAX_TASKS],
    pb_hls_u32 completion_kind[PB_GLOBAL_MAX_TASKS],
    pb_hls_u32 task_tile_count[PB_GLOBAL_MAX_TASKS],
    pb_hls_u32 task_tile_completed[PB_GLOBAL_MAX_TASKS],
    pb_hls_u64 task_tile_checksum[PB_GLOBAL_MAX_TASKS],
    pb_hls_u32 task_status[PB_GLOBAL_MAX_TASKS],
    pb_hybrid_worker_debug worker_debug[8],
    pb_hls_u32 &issued_count, pb_hls_u32 &completed_count,
    pb_hls_u32 &tile_issued_count, pb_hls_u32 &tile_completed_count,
    pb_hls_u32 &protocol_errors, pb_hls_u32 &status)
{
#pragma HLS INTERFACE ap_ctrl_hs port=return
    issued_count=0U; completed_count=0U; tile_issued_count=0U;
    tile_completed_count=0U; protocol_errors=0U; status=PB_HLS_OK;
    for (pb_hls_u32 i=0U;i<PB_GLOBAL_MAX_TASKS;++i) {
#pragma HLS PIPELINE II=1
        issue_order[i]=0U; issue_pe[i]=0U; completion_order[i]=0U;
        completion_pe[i]=0U; completion_kind[i]=0U;
        task_tile_count[i]=0U; task_tile_completed[i]=0U;
        task_tile_checksum[i]=0U; task_status[i]=PB_HLS_OK;
    }
    for (pb_hls_u32 i=0U;i<8U;++i) {
#pragma HLS PIPELINE II=1
        worker_debug[i].heartbeat=0U;
        worker_debug[i].command_received=0U;
        worker_debug[i].sentinel_seen=0U;
        worker_debug[i].done_emitted=0U;
        worker_debug[i].watchdog_timeout=0U;
    }
    if (task_count==0U || task_count>PB_GLOBAL_MAX_TASKS) {
        status=PB_HLS_BAD_SIZE; return;
    }
    pb_hls_u32 remaining[PB_GLOBAL_MAX_TASKS];
    bool done[PB_GLOBAL_MAX_TASKS];
#pragma HLS ARRAY_PARTITION variable=remaining complete
#pragma HLS ARRAY_PARTITION variable=done complete
    for (pb_hls_u32 i=0U;i<PB_GLOBAL_MAX_TASKS;++i) {
#pragma HLS PIPELINE II=1
        remaining[i]=dependency_count[i]; done[i]=false;
        if (i>=task_count && dependency_count[i]!=0U) { ++protocol_errors; status=PB_HLS_BAD_SIZE; }
    }
    for (pb_hls_u32 completed=0U;completed<task_count;++completed) {
        pb_hls_u32 selected=task_count;
        for (pb_hls_u32 i=0U;i<task_count;++i) {
#pragma HLS PIPELINE II=1
            if (!done[i] && remaining[i]==0U && selected==task_count) selected=i;
        }
        if (selected==task_count) { ++protocol_errors; status=PB_HLS_BAD_PATTERN; break; }
        const pb_hls_u32 kind=task_kind[selected];
        if (kind>PB_LU_SHARED_SSSSM) { ++protocol_errors; status=PB_HLS_BAD_SIZE; break; }
        const pb_hls_u32 pe=pb_task_pe(kind,selected);
        const pb_hls_u32 aid=task_a_matrix[selected];
        const pb_hls_u32 lid=task_l_matrix[selected];
        const pb_hls_u32 uid=task_u_matrix[selected];
        const bool ids_ok=aid<matrix_count && lid<matrix_count && uid<matrix_count;
        if (!ids_ok || !pb_task_desc_valid(matrix_desc[aid],matrix_count,aid) ||
            !pb_task_desc_valid(matrix_desc[lid],matrix_count,lid) ||
            !pb_task_desc_valid(matrix_desc[uid],matrix_count,uid) ||
            !pb_task_ranges_valid(matrix_desc[aid],PB_GLOBAL_PTR_POOL_CAP,PB_GLOBAL_PACK_POOL_CAP,PB_GLOBAL_LANE_POOL_CAP) ||
            !pb_task_ranges_valid(matrix_desc[lid],PB_GLOBAL_PTR_POOL_CAP,PB_GLOBAL_PACK_POOL_CAP,PB_GLOBAL_LANE_POOL_CAP) ||
            !pb_task_ranges_valid(matrix_desc[uid],PB_GLOBAL_PTR_POOL_CAP,PB_GLOBAL_PACK_POOL_CAP,PB_GLOBAL_LANE_POOL_CAP)) {
            task_status[selected]=PB_HLS_BAD_SIZE; ++protocol_errors; status=PB_HLS_BAD_SIZE; break;
        }
        const pb_global_matrix_desc &a=matrix_desc[aid];
        const pb_global_matrix_desc &l=matrix_desc[lid];
        const pb_global_matrix_desc &u=matrix_desc[uid];
        pb_task_tile_desc tile={};
        const pb_hls_u32 tiles=pb_task_tiles(task_a_rows[selected]);
        task_tile_count[selected]=tiles;
        tile.task_id=selected; tile.kind=kind; tile.pe_id=pe;
        tile.tile_count=tiles; tile.a_matrix=aid; tile.l_matrix=lid; tile.u_matrix=uid;
        tile.a_rows=task_a_rows[selected]; tile.a_cols=task_a_cols[selected];
        tile.shared_dim=task_shared_dim[selected]; tile.pivot_eps=task_pivot_eps[selected];
        bool tile_error=false;
        for (pb_hls_u32 t=0U;t<tiles;++t) {
#pragma HLS PIPELINE II=1
            tile.tile_id=t; tile.row_base=t*PB_TASK_TILE_ROWS;
            const pb_hls_u32 left=tile.a_rows-tile.row_base;
            tile.row_count=left>PB_TASK_TILE_ROWS?PB_TASK_TILE_ROWS:left;
            if (tile.row_count==0U || tile.row_base>=tile.a_rows) tile_error=true;
            task_tile_checksum[selected] += (pb_hls_u64)tile.row_base + tile.row_count;
            ++tile_issued_count;
            if (!tile_error) ++tile_completed_count;
        }
        if (tile_error || tiles==0U) {
            task_status[selected]=PB_HLS_BAD_PATTERN; ++protocol_errors; status=PB_HLS_BAD_PATTERN; break;
        }
        task_tile_completed[selected]=tiles;
        issue_order[issued_count]=selected; issue_pe[issued_count]=pe; ++issued_count;
        pb_hls_u32 kernel_status=PB_HLS_OK;
        pb_task_real_pool_dispatch(
            selected,kind,pe,task_a_rows[selected],task_a_cols[selected],
            task_shared_dim[selected],task_pivot_eps[selected],a,l,u,
            a_ptr_pool,a_pack_ptr_pool,a_lane0_pool,a_lane1_pool,
            a_lane2_pool,a_lane3_pool,kernel_status,protocol_errors,worker_debug);
        task_status[selected]=kernel_status;
        if (kernel_status!=PB_HLS_OK) { ++protocol_errors; status=kernel_status; break; }
        completion_order[completed_count]=selected;
        completion_pe[completed_count]=pe; completion_kind[completed_count]=kind;
        ++completed_count; done[selected]=true;
        for (pb_hls_u32 e=successor_ptr[selected];e<successor_ptr[selected+1U];++e) {
#pragma HLS PIPELINE II=1
            const pb_hls_u32 s=successor_idx[e];
            if (s>=task_count || remaining[s]==0U) { ++protocol_errors; status=PB_HLS_BAD_PATTERN; }
            else --remaining[s];
        }
    }
    if (completed_count!=task_count || issued_count!=task_count ||
        tile_completed_count!=tile_issued_count) {
        if (status==PB_HLS_OK) status=PB_HLS_BAD_PATTERN;
        ++protocol_errors;
    }
}

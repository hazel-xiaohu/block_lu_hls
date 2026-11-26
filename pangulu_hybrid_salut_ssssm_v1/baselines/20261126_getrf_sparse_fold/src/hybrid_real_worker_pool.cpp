#include "hybrid_real_worker_pool.h"
#include "hybrid_worker_pool.h"

static pb_hls_u64 pb_pool_work_cycles(const pb_hybrid_worker_cmd &cmd)
{
    const pb_hls_u64 m = cmd.a_rows;
    const pb_hls_u64 n = cmd.a_cols;
    const pb_hls_u64 k = cmd.shared_dim;
    if (cmd.kind == PB_LU_SHARED_GETRF) return m * m * m + 1U;
    if (cmd.kind == PB_LU_SHARED_GESSM || cmd.kind == PB_LU_SHARED_TSTRF)
        return m * n * k + 1U;
    return m * n * k * 2U + 1U;
}

static void pb_pool_done_error(const pb_hybrid_worker_cmd &cmd,
                               pb_hls_u32 error,
                               hls::stream<pb_hybrid_worker_done> &done_fifo)
{
    pb_hybrid_worker_done done;
    done.task_id = cmd.task_id;
    done.pe_id = cmd.pe_id;
    done.kind = cmd.kind;
    done.status = error;
    done.cycles = 0U;
    done_fifo.write(done);
}

static void pb_pool_lu_one(
    hls::stream<pb_hybrid_worker_cmd> &cmd_fifo,
    hls::stream<pb_hybrid_worker_done> &done_fifo,
    const pb_hybrid_real_slot_view &v,
    pb_hls_u32 expected_pe,
    pb_hls_u32 &accepted, pb_hls_u32 &status, pb_hls_u64 &cycles)
{
#pragma HLS INLINE off
    accepted = 0U;
    status = PB_HLS_OK;
    cycles = 0U;
    const pb_hybrid_worker_cmd cmd = cmd_fifo.read();
    if (cmd.pe_id != expected_pe || cmd.pe_id >= 4U ||
        cmd.kind > PB_LU_SHARED_TSTRF) {
        status = PB_HLS_BAD_SIZE;
        pb_pool_done_error(cmd,status,done_fifo);
        return;
    }
    pb_hls_u32 kernel_status = PB_HLS_OK;
    pb_hybrid_worker_dispatch(
        cmd.pe_id,cmd.kind,
        v.a_ptr,v.a_pack_ptr,v.a_lane0,v.a_lane1,v.a_lane2,v.a_lane3,
        v.l_ptr,v.l_pack_ptr,v.l_lane0,v.l_lane1,v.l_lane2,v.l_lane3,
        v.u_ptr,v.u_pack_ptr,v.u_lane0,v.u_lane1,v.u_lane2,v.u_lane3,
        cmd.a_rows,cmd.a_cols,cmd.shared_dim,cmd.pivot_eps,kernel_status);
    accepted = 1U;
    status = kernel_status;
    cycles = pb_pool_work_cycles(cmd);
    pb_hybrid_worker_done done;
    done.task_id = cmd.task_id;
    done.pe_id = cmd.pe_id;
    done.kind = cmd.kind;
    done.status = kernel_status;
    done.cycles = cycles;
    done_fifo.write(done);
}

static void pb_pool_ssssm_one(
    hls::stream<pb_hybrid_worker_cmd> &cmd_fifo,
    hls::stream<pb_hybrid_worker_done> &done_fifo,
    const pb_hybrid_real_slot_view &v,
    pb_hls_u32 expected_pe,
    pb_hls_u32 &accepted, pb_hls_u32 &status, pb_hls_u64 &cycles)
{
#pragma HLS INLINE off
    accepted = 0U;
    status = PB_HLS_OK;
    cycles = 0U;
    const pb_hybrid_worker_cmd cmd = cmd_fifo.read();
    if (cmd.pe_id != expected_pe || cmd.pe_id < 4U || cmd.pe_id >= 8U ||
        cmd.kind != PB_LU_SHARED_SSSSM) {
        status = PB_HLS_BAD_SIZE;
        pb_pool_done_error(cmd,status,done_fifo);
        return;
    }
    pb_hls_u32 kernel_status = PB_HLS_OK;
    pb_hybrid_worker_dispatch(
        cmd.pe_id,cmd.kind,
        v.a_ptr,v.a_pack_ptr,v.a_lane0,v.a_lane1,v.a_lane2,v.a_lane3,
        v.l_ptr,v.l_pack_ptr,v.l_lane0,v.l_lane1,v.l_lane2,v.l_lane3,
        v.u_ptr,v.u_pack_ptr,v.u_lane0,v.u_lane1,v.u_lane2,v.u_lane3,
        cmd.a_rows,cmd.a_cols,cmd.shared_dim,cmd.pivot_eps,kernel_status);
    accepted = 1U;
    status = kernel_status;
    cycles = pb_pool_work_cycles(cmd);
    pb_hybrid_worker_done done;
    done.task_id = cmd.task_id;
    done.pe_id = cmd.pe_id;
    done.kind = cmd.kind;
    done.status = kernel_status;
    done.cycles = cycles;
    done_fifo.write(done);
}

void pb_hybrid_real_worker_pool8_once(
    hls::stream<pb_hybrid_worker_cmd> &lu0_cmd,
    hls::stream<pb_hybrid_worker_cmd> &lu1_cmd,
    hls::stream<pb_hybrid_worker_cmd> &lu2_cmd,
    hls::stream<pb_hybrid_worker_cmd> &lu3_cmd,
    hls::stream<pb_hybrid_worker_cmd> &ss0_cmd,
    hls::stream<pb_hybrid_worker_cmd> &ss1_cmd,
    hls::stream<pb_hybrid_worker_cmd> &ss2_cmd,
    hls::stream<pb_hybrid_worker_cmd> &ss3_cmd,
    hls::stream<pb_hybrid_worker_done> &done_fifo,
    const pb_hybrid_real_slot_view views[8],
    pb_hls_u32 accepted[8], pb_hls_u32 worker_status[8],
    pb_hls_u64 worker_cycles[8], pb_hls_u32 &done_count,
    pb_hls_u32 &status)
{
#pragma HLS DATAFLOW
    pb_pool_lu_one(lu0_cmd,done_fifo,views[0],0U,accepted[0],worker_status[0],worker_cycles[0]);
    pb_pool_lu_one(lu1_cmd,done_fifo,views[1],1U,accepted[1],worker_status[1],worker_cycles[1]);
    pb_pool_lu_one(lu2_cmd,done_fifo,views[2],2U,accepted[2],worker_status[2],worker_cycles[2]);
    pb_pool_lu_one(lu3_cmd,done_fifo,views[3],3U,accepted[3],worker_status[3],worker_cycles[3]);
    pb_pool_ssssm_one(ss0_cmd,done_fifo,views[4],4U,accepted[4],worker_status[4],worker_cycles[4]);
    pb_pool_ssssm_one(ss1_cmd,done_fifo,views[5],5U,accepted[5],worker_status[5],worker_cycles[5]);
    pb_pool_ssssm_one(ss2_cmd,done_fifo,views[6],6U,accepted[6],worker_status[6],worker_cycles[6]);
    pb_pool_ssssm_one(ss3_cmd,done_fifo,views[7],7U,accepted[7],worker_status[7],worker_cycles[7]);
    done_count = 8U;
    status = PB_HLS_OK;
    for (pb_hls_u32 i=0U;i<8U;++i) {
        if (worker_status[i] != PB_HLS_OK || accepted[i] != 1U)
            status = PB_HLS_BAD_PATTERN;
    }
}

static void pb_pool_worker_loop(
    hls::stream<pb_hybrid_worker_cmd> &cmd_fifo,
    hls::stream<pb_hybrid_worker_done> &done_fifo,
    const pb_hybrid_real_slot_view &v,
    pb_hls_u32 expected_pe, bool ssss,
    pb_hybrid_worker_debug &dbg,
    pb_hls_u32 max_commands)
{
#pragma HLS INLINE off
    const pb_hls_u32 stop_id = 0xffffffffU;
    /* max_commands is a hardware polling budget, not a command count.  The
     * scheduler may issue a command several cycles after reset; a blocking
     * read would make C/RTL DATAFLOW vector generation fail on an empty FIFO.
     * Poll until a sentinel is observed. */
    for (pb_hls_u32 iter = 0U; iter < max_commands; ++iter) {
#pragma HLS PIPELINE II=1
        ++dbg.heartbeat;
        pb_hybrid_worker_cmd cmd;
        if (!cmd_fifo.read_nb(cmd)) continue;
        ++dbg.command_received;
        if (cmd.task_id == stop_id) {
            pb_hybrid_worker_done stop_done = {};
            stop_done.task_id = stop_id;
            stop_done.pe_id = expected_pe;
            done_fifo.write(stop_done);
            ++dbg.sentinel_seen;
            ++dbg.done_emitted;
            return;
        }
        const bool kind_ok = ssss ?
            (cmd.kind == PB_LU_SHARED_SSSSM) :
            (cmd.kind <= PB_LU_SHARED_TSTRF);
        if (cmd.pe_id != expected_pe ||
            (ssss ? (cmd.pe_id < 4U || cmd.pe_id >= 8U) :
                    (cmd.pe_id >= 4U)) || !kind_ok) {
            pb_pool_done_error(cmd,PB_HLS_BAD_SIZE,done_fifo);
            continue;
        }
        pb_hls_u32 kernel_status = PB_HLS_OK;
        pb_hybrid_worker_dispatch(
            cmd.pe_id,cmd.kind,
            v.a_ptr,v.a_pack_ptr,v.a_lane0,v.a_lane1,v.a_lane2,v.a_lane3,
            v.l_ptr,v.l_pack_ptr,v.l_lane0,v.l_lane1,v.l_lane2,v.l_lane3,
            v.u_ptr,v.u_pack_ptr,v.u_lane0,v.u_lane1,v.u_lane2,v.u_lane3,
            cmd.a_rows,cmd.a_cols,cmd.shared_dim,cmd.pivot_eps,kernel_status);
        pb_hybrid_worker_done done;
        done.task_id = cmd.task_id;
        done.pe_id = cmd.pe_id;
        done.kind = cmd.kind;
        done.status = kernel_status;
        done.cycles = pb_pool_work_cycles(cmd);
        done_fifo.write(done);
        ++dbg.done_emitted;
    }

    /* A finite watchdog prevents the merge stage from waiting forever if a
     * non-blocking read never observes its command/sentinel.  Emit an error
     * token before the stop token so the scheduler can retire this batch and
     * report a protocol timeout instead of hanging indefinitely. */
    ++dbg.watchdog_timeout;
    pb_hybrid_worker_done timeout_done = {};
    timeout_done.task_id = 0xfffffffeU;
    timeout_done.pe_id = expected_pe;
    timeout_done.status = PB_HLS_TIMEOUT;
    done_fifo.write(timeout_done);
    ++dbg.done_emitted;
    pb_hybrid_worker_done timeout_stop = {};
    timeout_stop.task_id = stop_id;
    timeout_stop.pe_id = expected_pe;
    timeout_stop.status = PB_HLS_TIMEOUT;
    done_fifo.write(timeout_stop);
    ++dbg.done_emitted;
}

static void pb_pool_merge_done(
    hls::stream<pb_hybrid_worker_done> &d0,
    hls::stream<pb_hybrid_worker_done> &d1,
    hls::stream<pb_hybrid_worker_done> &d2,
    hls::stream<pb_hybrid_worker_done> &d3,
    hls::stream<pb_hybrid_worker_done> &d4,
    hls::stream<pb_hybrid_worker_done> &d5,
    hls::stream<pb_hybrid_worker_done> &d6,
    hls::stream<pb_hybrid_worker_done> &d7,
    hls::stream<pb_hybrid_worker_done> &out,
    pb_hls_u32 &protocol_errors)
{
#pragma HLS INLINE off
    pb_hls_u32 ended[8] = {0U,0U,0U,0U,0U,0U,0U,0U};
    pb_hls_u32 ended_count = 0U;
    while (ended_count < 8U) {
        pb_hybrid_worker_done d;
        if (!ended[0] && d0.read_nb(d)) {
            if (d.task_id==0xffffffffU) { ended[0]=1U; ++ended_count; if (d.status!=PB_HLS_OK) ++protocol_errors; }
            else out.write(d);
        }
        if (!ended[1] && d1.read_nb(d)) {
            if (d.task_id==0xffffffffU) { ended[1]=1U; ++ended_count; if (d.status!=PB_HLS_OK) ++protocol_errors; }
            else out.write(d);
        }
        if (!ended[2] && d2.read_nb(d)) {
            if (d.task_id==0xffffffffU) { ended[2]=1U; ++ended_count; if (d.status!=PB_HLS_OK) ++protocol_errors; }
            else out.write(d);
        }
        if (!ended[3] && d3.read_nb(d)) {
            if (d.task_id==0xffffffffU) { ended[3]=1U; ++ended_count; if (d.status!=PB_HLS_OK) ++protocol_errors; }
            else out.write(d);
        }
        if (!ended[4] && d4.read_nb(d)) {
            if (d.task_id==0xffffffffU) { ended[4]=1U; ++ended_count; if (d.status!=PB_HLS_OK) ++protocol_errors; }
            else out.write(d);
        }
        if (!ended[5] && d5.read_nb(d)) {
            if (d.task_id==0xffffffffU) { ended[5]=1U; ++ended_count; if (d.status!=PB_HLS_OK) ++protocol_errors; }
            else out.write(d);
        }
        if (!ended[6] && d6.read_nb(d)) {
            if (d.task_id==0xffffffffU) { ended[6]=1U; ++ended_count; if (d.status!=PB_HLS_OK) ++protocol_errors; }
            else out.write(d);
        }
        if (!ended[7] && d7.read_nb(d)) {
            if (d.task_id==0xffffffffU) { ended[7]=1U; ++ended_count; if (d.status!=PB_HLS_OK) ++protocol_errors; }
            else out.write(d);
        }
    }
}

void pb_hybrid_real_worker_pool8_stream(
    hls::stream<pb_hybrid_worker_cmd> &lu0_cmd,
    hls::stream<pb_hybrid_worker_cmd> &lu1_cmd,
    hls::stream<pb_hybrid_worker_cmd> &lu2_cmd,
    hls::stream<pb_hybrid_worker_cmd> &lu3_cmd,
    hls::stream<pb_hybrid_worker_cmd> &ss0_cmd,
    hls::stream<pb_hybrid_worker_cmd> &ss1_cmd,
    hls::stream<pb_hybrid_worker_cmd> &ss2_cmd,
    hls::stream<pb_hybrid_worker_cmd> &ss3_cmd,
    hls::stream<pb_hybrid_worker_done> &done_fifo,
    const pb_hybrid_real_slot_view views[8],
    pb_hybrid_worker_debug &debug0,
    pb_hybrid_worker_debug &debug1,
    pb_hybrid_worker_debug &debug2,
    pb_hybrid_worker_debug &debug3,
    pb_hybrid_worker_debug &debug4,
    pb_hybrid_worker_debug &debug5,
    pb_hybrid_worker_debug &debug6,
    pb_hybrid_worker_debug &debug7,
    pb_hls_u32 max_commands,
    pb_hls_u32 &protocol_errors)
{
#pragma HLS DATAFLOW
    hls::stream<pb_hybrid_worker_done> d0("pool_d0"),d1("pool_d1");
    hls::stream<pb_hybrid_worker_done> d2("pool_d2"),d3("pool_d3");
    hls::stream<pb_hybrid_worker_done> d4("pool_d4"),d5("pool_d5");
    hls::stream<pb_hybrid_worker_done> d6("pool_d6"),d7("pool_d7");
#pragma HLS STREAM variable=d0 depth=PB_REAL_FIFO_DEPTH
#pragma HLS STREAM variable=d1 depth=PB_REAL_FIFO_DEPTH
#pragma HLS STREAM variable=d2 depth=PB_REAL_FIFO_DEPTH
#pragma HLS STREAM variable=d3 depth=PB_REAL_FIFO_DEPTH
#pragma HLS STREAM variable=d4 depth=PB_REAL_FIFO_DEPTH
#pragma HLS STREAM variable=d5 depth=PB_REAL_FIFO_DEPTH
#pragma HLS STREAM variable=d6 depth=PB_REAL_FIFO_DEPTH
#pragma HLS STREAM variable=d7 depth=PB_REAL_FIFO_DEPTH
    pb_pool_worker_loop(lu0_cmd,d0,views[0],0U,false,debug0,max_commands);
    pb_pool_worker_loop(lu1_cmd,d1,views[1],1U,false,debug1,max_commands);
    pb_pool_worker_loop(lu2_cmd,d2,views[2],2U,false,debug2,max_commands);
    pb_pool_worker_loop(lu3_cmd,d3,views[3],3U,false,debug3,max_commands);
    pb_pool_worker_loop(ss0_cmd,d4,views[4],4U,true,debug4,max_commands);
    pb_pool_worker_loop(ss1_cmd,d5,views[5],5U,true,debug5,max_commands);
    pb_pool_worker_loop(ss2_cmd,d6,views[6],6U,true,debug6,max_commands);
    pb_pool_worker_loop(ss3_cmd,d7,views[7],7U,true,debug7,max_commands);
    pb_pool_merge_done(d0,d1,d2,d3,d4,d5,d6,d7,done_fifo,protocol_errors);
}

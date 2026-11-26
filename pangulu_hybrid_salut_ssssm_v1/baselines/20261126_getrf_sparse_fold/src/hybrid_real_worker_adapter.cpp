#include "hybrid_real_worker_adapter.h"
#include "hybrid_worker_pool.h"

#define PB_REAL_STR_I(X) #X
#define PB_REAL_STR(X) PB_REAL_STR_I(X)
#define PB_REAL_META(P,B) _Pragma(PB_REAL_STR(HLS INTERFACE m_axi port=P offset=slave bundle=B depth=4097))
#define PB_REAL_LANE(P,B) _Pragma(PB_REAL_STR(HLS INTERFACE m_axi port=P offset=slave bundle=B depth=65536))
#define PB_REAL_AXIS(P) _Pragma(PB_REAL_STR(HLS INTERFACE axis port=P))
#define PB_REAL_S(P) _Pragma(PB_REAL_STR(HLS INTERFACE s_axilite port=P bundle=control))

static pb_hls_u64 pb_real_work_cycles(const pb_hybrid_worker_cmd &cmd)
{
    /* A stable hardware-work counter is returned with the completion event.
     * It counts the arithmetic envelope represented by this command; the
     * PS driver can replace it with the free-running PL counter when the
     * adapter is integrated with the physical AXI worker status registers. */
    const pb_hls_u64 m = cmd.a_rows;
    const pb_hls_u64 n = cmd.a_cols;
    const pb_hls_u64 k = cmd.shared_dim;
    if (cmd.kind == PB_LU_SHARED_GETRF) return m * m * m + 1U;
    if (cmd.kind == PB_LU_SHARED_GESSM) return m * n * k + 1U;
    if (cmd.kind == PB_LU_SHARED_TSTRF) return m * n * k + 1U;
    return m * n * k * 2U + 1U;
}

static void pb_real_emit_error_done(
    const pb_hybrid_worker_cmd &cmd,
    pb_hls_u32 error_status,
    hls::stream<pb_hybrid_worker_done> &done_fifo)
{
#pragma HLS INLINE
    pb_hybrid_worker_done done;
    done.task_id = cmd.task_id;
    done.pe_id = cmd.pe_id;
    done.kind = cmd.kind;
    done.status = error_status;
    done.cycles = 0U;
    done_fifo.write(done);
}

static void pb_real_lu_worker(
    hls::stream<pb_hybrid_worker_cmd> &cmd_fifo,
    hls::stream<pb_hybrid_worker_done> &done_fifo,
    const pb_hls_u32 *a_ptr, const pb_hls_u32 *a_pack_ptr,
    pb_hls_lword *a_lane0, pb_hls_lword *a_lane1,
    pb_hls_lword *a_lane2, pb_hls_lword *a_lane3,
    const pb_hls_u32 *l_ptr, const pb_hls_u32 *l_pack_ptr,
    pb_hls_lword *l_lane0, pb_hls_lword *l_lane1,
    pb_hls_lword *l_lane2, pb_hls_lword *l_lane3,
    const pb_hls_u32 *u_ptr, const pb_hls_u32 *u_pack_ptr,
    pb_hls_lword *u_lane0, pb_hls_lword *u_lane1,
    pb_hls_lword *u_lane2, pb_hls_lword *u_lane3,
    pb_hls_u32 &accepted, pb_hls_u32 &status, pb_hls_u64 &cycles)
{
#pragma HLS INLINE off
    accepted = 0U;
    status = PB_HLS_OK;
    cycles = 0U;
    /* This is a one-command transaction.  Blocking read is intentional:
     * unlike the old latency-token worker, the adapter must not sample an
     * AXIS empty flag before the command handshake has happened in RTL. */
    const pb_hybrid_worker_cmd cmd = cmd_fifo.read();
    if (cmd.pe_id >= 4U || cmd.kind > PB_LU_SHARED_TSTRF) {
        status = PB_HLS_BAD_SIZE;
        pb_real_emit_error_done(cmd,status,done_fifo);
        return;
    }
    pb_hls_u32 kernel_status = PB_HLS_OK;
    pb_hybrid_worker_dispatch(
        cmd.pe_id, cmd.kind,
        a_ptr, a_pack_ptr, a_lane0, a_lane1, a_lane2, a_lane3,
        l_ptr, l_pack_ptr, l_lane0, l_lane1, l_lane2, l_lane3,
        u_ptr, u_pack_ptr, u_lane0, u_lane1, u_lane2, u_lane3,
        cmd.a_rows, cmd.a_cols, cmd.shared_dim, cmd.pivot_eps,
        kernel_status);
    status = kernel_status;
    accepted = 1U;
    cycles = pb_real_work_cycles(cmd);
    pb_hybrid_worker_done done;
    done.task_id = cmd.task_id;
    done.pe_id = cmd.pe_id;
    done.kind = cmd.kind;
    done.status = kernel_status;
    done.cycles = cycles;
    done_fifo.write(done);
}

static void pb_real_ssssm_worker(
    hls::stream<pb_hybrid_worker_cmd> &cmd_fifo,
    hls::stream<pb_hybrid_worker_done> &done_fifo,
    const pb_hls_u32 *a_ptr, const pb_hls_u32 *a_pack_ptr,
    pb_hls_lword *a_lane0, pb_hls_lword *a_lane1,
    pb_hls_lword *a_lane2, pb_hls_lword *a_lane3,
    const pb_hls_u32 *l_ptr, const pb_hls_u32 *l_pack_ptr,
    pb_hls_lword *l_lane0, pb_hls_lword *l_lane1,
    pb_hls_lword *l_lane2, pb_hls_lword *l_lane3,
    const pb_hls_u32 *u_ptr, const pb_hls_u32 *u_pack_ptr,
    pb_hls_lword *u_lane0, pb_hls_lword *u_lane1,
    pb_hls_lword *u_lane2, pb_hls_lword *u_lane3,
    pb_hls_u32 &accepted, pb_hls_u32 &status, pb_hls_u64 &cycles)
{
#pragma HLS INLINE off
    accepted = 0U;
    status = PB_HLS_OK;
    cycles = 0U;
    const pb_hybrid_worker_cmd cmd = cmd_fifo.read();
    if (cmd.pe_id < 4U || cmd.pe_id >= 8U ||
        cmd.kind != PB_LU_SHARED_SSSSM) {
        status = PB_HLS_BAD_SIZE;
        pb_real_emit_error_done(cmd,status,done_fifo);
        return;
    }
    pb_hls_u32 kernel_status = PB_HLS_OK;
    pb_hybrid_worker_dispatch(
        cmd.pe_id, cmd.kind,
        a_ptr, a_pack_ptr, a_lane0, a_lane1, a_lane2, a_lane3,
        l_ptr, l_pack_ptr,
        l_lane0,l_lane1,l_lane2,l_lane3,
        u_ptr, u_pack_ptr,
        u_lane0,u_lane1,u_lane2,u_lane3,
        cmd.a_rows, cmd.a_cols, cmd.shared_dim, cmd.pivot_eps,
        kernel_status);
    status = kernel_status;
    accepted = 1U;
    cycles = pb_real_work_cycles(cmd);
    pb_hybrid_worker_done done;
    done.task_id = cmd.task_id;
    done.pe_id = cmd.pe_id;
    done.kind = cmd.kind;
    done.status = kernel_status;
    done.cycles = cycles;
    done_fifo.write(done);
}

static void pb_real_done_merge(
    hls::stream<pb_hybrid_worker_done> &lu_done,
    hls::stream<pb_hybrid_worker_done> &ssssm_done,
    hls::stream<pb_hybrid_worker_done> &done_fifo,
    pb_hls_u32 &done_count)
{
#pragma HLS INLINE off
    /* Both worker branches are mandatory for this adapter transaction.  A
     * blocking read preserves the real command/done protocol under RTL
     * scheduling; probing empty() here could silently drop a completion. */
    done_fifo.write(lu_done.read());
    done_fifo.write(ssssm_done.read());
    done_count = 2U;
}

extern "C" void pb_hybrid_real_worker_adapter2(
    hls::stream<pb_hybrid_worker_cmd> &lu_cmd_fifo,
    hls::stream<pb_hybrid_worker_cmd> &ssssm_cmd_fifo,
    hls::stream<pb_hybrid_worker_done> &done_fifo,
    const pb_hls_u32 *lu_a_ptr, const pb_hls_u32 *lu_a_pack_ptr,
    pb_hls_lword *lu_a_lane0, pb_hls_lword *lu_a_lane1,
    pb_hls_lword *lu_a_lane2, pb_hls_lword *lu_a_lane3,
    const pb_hls_u32 *lu_l_ptr, const pb_hls_u32 *lu_l_pack_ptr,
    pb_hls_lword *lu_l_lane0, pb_hls_lword *lu_l_lane1,
    pb_hls_lword *lu_l_lane2, pb_hls_lword *lu_l_lane3,
    const pb_hls_u32 *lu_u_ptr, const pb_hls_u32 *lu_u_pack_ptr,
    pb_hls_lword *lu_u_lane0, pb_hls_lword *lu_u_lane1,
    pb_hls_lword *lu_u_lane2, pb_hls_lword *lu_u_lane3,
    const pb_hls_u32 *ss_a_ptr, const pb_hls_u32 *ss_a_pack_ptr,
    pb_hls_lword *ss_a_lane0, pb_hls_lword *ss_a_lane1,
    pb_hls_lword *ss_a_lane2, pb_hls_lword *ss_a_lane3,
    const pb_hls_u32 *ss_l_ptr, const pb_hls_u32 *ss_l_pack_ptr,
    pb_hls_lword *ss_l_lane0, pb_hls_lword *ss_l_lane1,
    pb_hls_lword *ss_l_lane2, pb_hls_lword *ss_l_lane3,
    const pb_hls_u32 *ss_u_ptr, const pb_hls_u32 *ss_u_pack_ptr,
    pb_hls_lword *ss_u_lane0, pb_hls_lword *ss_u_lane1,
    pb_hls_lword *ss_u_lane2, pb_hls_lword *ss_u_lane3,
    pb_hls_u32 &lu_accepted, pb_hls_u32 &ssssm_accepted,
    pb_hls_u32 &done_count, pb_hls_u32 &lu_status,
    pb_hls_u32 &ssssm_status, pb_hls_u64 &lu_cycles,
    pb_hls_u64 &ssssm_cycles, pb_hls_u32 &status)
{
    PB_REAL_META(lu_a_ptr,real_lu_a_meta) PB_REAL_META(lu_a_pack_ptr,real_lu_a_meta)
    PB_REAL_LANE(lu_a_lane0,real_lu_a0) PB_REAL_LANE(lu_a_lane1,real_lu_a1)
    PB_REAL_LANE(lu_a_lane2,real_lu_a2) PB_REAL_LANE(lu_a_lane3,real_lu_a3)
    PB_REAL_META(lu_l_ptr,real_lu_l_meta) PB_REAL_META(lu_l_pack_ptr,real_lu_l_meta)
    PB_REAL_LANE(lu_l_lane0,real_lu_l0) PB_REAL_LANE(lu_l_lane1,real_lu_l1)
    PB_REAL_LANE(lu_l_lane2,real_lu_l2) PB_REAL_LANE(lu_l_lane3,real_lu_l3)
    PB_REAL_META(lu_u_ptr,real_lu_u_meta) PB_REAL_META(lu_u_pack_ptr,real_lu_u_meta)
    PB_REAL_LANE(lu_u_lane0,real_lu_u0) PB_REAL_LANE(lu_u_lane1,real_lu_u1)
    PB_REAL_LANE(lu_u_lane2,real_lu_u2) PB_REAL_LANE(lu_u_lane3,real_lu_u3)
    PB_REAL_META(ss_a_ptr,real_ss_a_meta) PB_REAL_META(ss_a_pack_ptr,real_ss_a_meta)
    PB_REAL_LANE(ss_a_lane0,real_ss_a0) PB_REAL_LANE(ss_a_lane1,real_ss_a1)
    PB_REAL_LANE(ss_a_lane2,real_ss_a2) PB_REAL_LANE(ss_a_lane3,real_ss_a3)
    PB_REAL_META(ss_l_ptr,real_ss_l_meta) PB_REAL_META(ss_l_pack_ptr,real_ss_l_meta)
    PB_REAL_LANE(ss_l_lane0,real_ss_l0) PB_REAL_LANE(ss_l_lane1,real_ss_l1)
    PB_REAL_LANE(ss_l_lane2,real_ss_l2) PB_REAL_LANE(ss_l_lane3,real_ss_l3)
    PB_REAL_META(ss_u_ptr,real_ss_u_meta) PB_REAL_META(ss_u_pack_ptr,real_ss_u_meta)
    PB_REAL_LANE(ss_u_lane0,real_ss_u0) PB_REAL_LANE(ss_u_lane1,real_ss_u1)
    PB_REAL_LANE(ss_u_lane2,real_ss_u2) PB_REAL_LANE(ss_u_lane3,real_ss_u3)
    PB_REAL_AXIS(lu_cmd_fifo) PB_REAL_AXIS(ssssm_cmd_fifo) PB_REAL_AXIS(done_fifo)
    PB_REAL_S(lu_a_ptr) PB_REAL_S(lu_a_pack_ptr)
    PB_REAL_S(lu_a_lane0) PB_REAL_S(lu_a_lane1) PB_REAL_S(lu_a_lane2) PB_REAL_S(lu_a_lane3)
    PB_REAL_S(lu_l_ptr) PB_REAL_S(lu_l_pack_ptr)
    PB_REAL_S(lu_l_lane0) PB_REAL_S(lu_l_lane1) PB_REAL_S(lu_l_lane2) PB_REAL_S(lu_l_lane3)
    PB_REAL_S(lu_u_ptr) PB_REAL_S(lu_u_pack_ptr)
    PB_REAL_S(lu_u_lane0) PB_REAL_S(lu_u_lane1) PB_REAL_S(lu_u_lane2) PB_REAL_S(lu_u_lane3)
    PB_REAL_S(ss_a_ptr) PB_REAL_S(ss_a_pack_ptr)
    PB_REAL_S(ss_a_lane0) PB_REAL_S(ss_a_lane1) PB_REAL_S(ss_a_lane2) PB_REAL_S(ss_a_lane3)
    PB_REAL_S(ss_l_ptr) PB_REAL_S(ss_l_pack_ptr)
    PB_REAL_S(ss_l_lane0) PB_REAL_S(ss_l_lane1) PB_REAL_S(ss_l_lane2) PB_REAL_S(ss_l_lane3)
    PB_REAL_S(ss_u_ptr) PB_REAL_S(ss_u_pack_ptr)
    PB_REAL_S(ss_u_lane0) PB_REAL_S(ss_u_lane1) PB_REAL_S(ss_u_lane2) PB_REAL_S(ss_u_lane3)
    PB_REAL_S(lu_accepted) PB_REAL_S(ssssm_accepted) PB_REAL_S(done_count)
    PB_REAL_S(lu_status) PB_REAL_S(ssssm_status) PB_REAL_S(lu_cycles)
    PB_REAL_S(ssssm_cycles) PB_REAL_S(status) PB_REAL_S(return)

    hls::stream<pb_hybrid_worker_done> lu_done("lu_done");
    hls::stream<pb_hybrid_worker_done> ssss_done("ssss_done");
    pb_hls_u32 local_lu_status = PB_HLS_OK;
    pb_hls_u32 local_ssssm_status = PB_HLS_OK;
#pragma HLS STREAM variable=lu_done depth=2
#pragma HLS STREAM variable=ssss_done depth=2
#pragma HLS DATAFLOW
    pb_real_lu_worker(lu_cmd_fifo, lu_done,
        lu_a_ptr,lu_a_pack_ptr,lu_a_lane0,lu_a_lane1,lu_a_lane2,lu_a_lane3,
        lu_l_ptr,lu_l_pack_ptr,lu_l_lane0,lu_l_lane1,lu_l_lane2,lu_l_lane3,
        lu_u_ptr,lu_u_pack_ptr,lu_u_lane0,lu_u_lane1,lu_u_lane2,lu_u_lane3,
        lu_accepted,local_lu_status,lu_cycles);
    pb_real_ssssm_worker(ssssm_cmd_fifo, ssss_done,
        ss_a_ptr,ss_a_pack_ptr,ss_a_lane0,ss_a_lane1,ss_a_lane2,ss_a_lane3,
        ss_l_ptr,ss_l_pack_ptr,ss_l_lane0,ss_l_lane1,ss_l_lane2,ss_l_lane3,
        ss_u_ptr,ss_u_pack_ptr,ss_u_lane0,ss_u_lane1,ss_u_lane2,ss_u_lane3,
        ssssm_accepted,local_ssssm_status,ssssm_cycles);
    pb_real_done_merge(lu_done,ssss_done,done_fifo,done_count);
    lu_status = local_lu_status;
    ssssm_status = local_ssssm_status;
    status = (local_lu_status == PB_HLS_OK && local_ssssm_status == PB_HLS_OK) ?
             PB_HLS_OK : PB_HLS_BAD_PATTERN;
}

#undef PB_REAL_S
#undef PB_REAL_AXIS
#undef PB_REAL_LANE
#undef PB_REAL_META
#undef PB_REAL_STR
#undef PB_REAL_STR_I

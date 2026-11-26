#include "hybrid_representative_task_probe.h"
#include "hybrid_worker_pool.h"

#define PB_REP_STR_I(X) #X
#define PB_REP_STR(X) PB_REP_STR_I(X)
#define PB_REP_META(P,B) _Pragma(PB_REP_STR(HLS INTERFACE m_axi port=P offset=slave bundle=B depth=4097))
#define PB_REP_LANE(P,B) _Pragma(PB_REP_STR(HLS INTERFACE m_axi port=P offset=slave bundle=B depth=65536))
#define PB_REP_S(P) _Pragma(PB_REP_STR(HLS INTERFACE s_axilite port=P bundle=control))

extern "C" void pb_hybrid_representative_task_probe(
    pb_hls_u32 kind,
    const pb_hls_u32 *a_ptr, const pb_hls_u32 *a_pack_ptr,
    pb_hls_lword *a_lane0, pb_hls_lword *a_lane1,
    pb_hls_lword *a_lane2, pb_hls_lword *a_lane3,
    const pb_hls_u32 *l_ptr, const pb_hls_u32 *l_pack_ptr,
    pb_hls_lword *l_lane0, pb_hls_lword *l_lane1,
    pb_hls_lword *l_lane2, pb_hls_lword *l_lane3,
    const pb_hls_u32 *u_ptr, const pb_hls_u32 *u_pack_ptr,
    pb_hls_lword *u_lane0, pb_hls_lword *u_lane1,
    pb_hls_lword *u_lane2, pb_hls_lword *u_lane3,
    pb_hls_u32 a_rows, pb_hls_u32 a_cols, pb_hls_u32 shared_dim,
    pb_hls_f32 pivot_eps, pb_hls_u64 &work_cycles,
    pb_hls_u32 &status)
{
    PB_REP_META(a_ptr,rep_a_meta) PB_REP_META(a_pack_ptr,rep_a_meta)
    PB_REP_LANE(a_lane0,rep_a0) PB_REP_LANE(a_lane1,rep_a1)
    PB_REP_LANE(a_lane2,rep_a2) PB_REP_LANE(a_lane3,rep_a3)
    PB_REP_META(l_ptr,rep_l_meta) PB_REP_META(l_pack_ptr,rep_l_meta)
    PB_REP_LANE(l_lane0,rep_l0) PB_REP_LANE(l_lane1,rep_l1)
    PB_REP_LANE(l_lane2,rep_l2) PB_REP_LANE(l_lane3,rep_l3)
    PB_REP_META(u_ptr,rep_u_meta) PB_REP_META(u_pack_ptr,rep_u_meta)
    PB_REP_LANE(u_lane0,rep_u0) PB_REP_LANE(u_lane1,rep_u1)
    PB_REP_LANE(u_lane2,rep_u2) PB_REP_LANE(u_lane3,rep_u3)
    PB_REP_S(kind) PB_REP_S(a_ptr) PB_REP_S(a_pack_ptr)
    PB_REP_S(a_lane0) PB_REP_S(a_lane1) PB_REP_S(a_lane2) PB_REP_S(a_lane3)
    PB_REP_S(l_ptr) PB_REP_S(l_pack_ptr)
    PB_REP_S(l_lane0) PB_REP_S(l_lane1) PB_REP_S(l_lane2) PB_REP_S(l_lane3)
    PB_REP_S(u_ptr) PB_REP_S(u_pack_ptr)
    PB_REP_S(u_lane0) PB_REP_S(u_lane1) PB_REP_S(u_lane2) PB_REP_S(u_lane3)
    PB_REP_S(a_rows) PB_REP_S(a_cols) PB_REP_S(shared_dim)
    PB_REP_S(pivot_eps) PB_REP_S(work_cycles) PB_REP_S(status) PB_REP_S(return)

    const pb_hls_u32 pe_id = kind == PB_LU_SHARED_SSSSM ? 4U : 0U;
    pb_hybrid_worker_dispatch(
        pe_id,kind,
        a_ptr,a_pack_ptr,a_lane0,a_lane1,a_lane2,a_lane3,
        l_ptr,l_pack_ptr,l_lane0,l_lane1,l_lane2,l_lane3,
        u_ptr,u_pack_ptr,u_lane0,u_lane1,u_lane2,u_lane3,
        a_rows,a_cols,shared_dim,pivot_eps,status);
    const pb_hls_u64 m=a_rows,n=a_cols,k=shared_dim;
    if (kind==PB_LU_SHARED_GETRF) work_cycles=m*m*m+1U;
    else if (kind==PB_LU_SHARED_GESSM || kind==PB_LU_SHARED_TSTRF)
        work_cycles=m*n*k+1U;
    else work_cycles=2U*m*n*k+1U;
}

#undef PB_REP_S
#undef PB_REP_LANE
#undef PB_REP_META
#undef PB_REP_STR
#undef PB_REP_STR_I

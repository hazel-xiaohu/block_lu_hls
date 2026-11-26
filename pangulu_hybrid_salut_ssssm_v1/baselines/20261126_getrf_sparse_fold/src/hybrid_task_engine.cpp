#include "hybrid_task_engine.h"

#define PB_HY_STR_I(X) #X
#define PB_HY_STR(X) PB_HY_STR_I(X)

#ifndef PB_HYBRID_LANE_DEPTH
#define PB_HYBRID_LANE_DEPTH 65536
#endif

/* Stage-1 numeric shadow. Modes 0--2 share the verified LU datapath. Mode 3
 * uses the four-producer stream/merge SSSSM implementation. The interface is
 * deliberately frozen before task queues and replicated PEs are introduced. */
extern "C" void pb_hybrid_task_engine(
    pb_hls_u32 mode,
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
    pb_hls_f32 pivot_eps, pb_hls_u32 &status)
{
#define PB_HY_M(P,B,D) _Pragma(PB_HY_STR(HLS INTERFACE m_axi port=P offset=slave bundle=B depth=D))
#define PB_HY_S(P) _Pragma(PB_HY_STR(HLS INTERFACE s_axilite port=P bundle=control))
    PB_HY_M(a_ptr,hy_a_meta,4097)
    PB_HY_M(a_pack_ptr,hy_a_meta,4097)
    PB_HY_M(a_lane0,hy_a_l0,PB_HYBRID_LANE_DEPTH)
    PB_HY_M(a_lane1,hy_a_l1,PB_HYBRID_LANE_DEPTH)
    PB_HY_M(a_lane2,hy_a_l2,PB_HYBRID_LANE_DEPTH)
    PB_HY_M(a_lane3,hy_a_l3,PB_HYBRID_LANE_DEPTH)
    PB_HY_M(l_ptr,hy_l_meta,4097)
    PB_HY_M(l_pack_ptr,hy_l_meta,4097)
    PB_HY_M(l_lane0,hy_l_l0,PB_HYBRID_LANE_DEPTH)
    PB_HY_M(l_lane1,hy_l_l1,PB_HYBRID_LANE_DEPTH)
    PB_HY_M(l_lane2,hy_l_l2,PB_HYBRID_LANE_DEPTH)
    PB_HY_M(l_lane3,hy_l_l3,PB_HYBRID_LANE_DEPTH)
    PB_HY_M(u_ptr,hy_u_meta,4097)
    PB_HY_M(u_pack_ptr,hy_u_meta,4097)
    PB_HY_M(u_lane0,hy_u_l0,PB_HYBRID_LANE_DEPTH)
    PB_HY_M(u_lane1,hy_u_l1,PB_HYBRID_LANE_DEPTH)
    PB_HY_M(u_lane2,hy_u_l2,PB_HYBRID_LANE_DEPTH)
    PB_HY_M(u_lane3,hy_u_l3,PB_HYBRID_LANE_DEPTH)
    PB_HY_S(mode)
    PB_HY_S(a_ptr) PB_HY_S(a_pack_ptr)
    PB_HY_S(a_lane0) PB_HY_S(a_lane1) PB_HY_S(a_lane2) PB_HY_S(a_lane3)
    PB_HY_S(l_ptr) PB_HY_S(l_pack_ptr)
    PB_HY_S(l_lane0) PB_HY_S(l_lane1) PB_HY_S(l_lane2) PB_HY_S(l_lane3)
    PB_HY_S(u_ptr) PB_HY_S(u_pack_ptr)
    PB_HY_S(u_lane0) PB_HY_S(u_lane1) PB_HY_S(u_lane2) PB_HY_S(u_lane3)
    PB_HY_S(a_rows) PB_HY_S(a_cols) PB_HY_S(shared_dim)
    PB_HY_S(pivot_eps) PB_HY_S(status) PB_HY_S(return)

    if (mode == PB_LU_SHARED_SSSSM) {
        pb_ssssm_csc_tv_factor4_streammerge4_shadow(
            a_ptr, a_pack_ptr, a_lane0, a_lane1, a_lane2, a_lane3,
            l_ptr, l_pack_ptr, l_lane0, l_lane1, l_lane2, l_lane3,
            u_ptr, u_pack_ptr, u_lane0, u_lane1, u_lane2, u_lane3,
            a_rows, a_cols, shared_dim, status);
    } else {
        pb_lu_factor4_shared_engine_v2(
            mode,
            a_ptr, a_pack_ptr, a_lane0, a_lane1, a_lane2, a_lane3,
            l_ptr, l_pack_ptr, l_lane0, l_lane1, l_lane2, l_lane3,
            u_ptr, u_pack_ptr, u_lane0, u_lane1, u_lane2, u_lane3,
            a_rows, a_cols, shared_dim, pivot_eps, status);
    }
#undef PB_HY_S
#undef PB_HY_M
}


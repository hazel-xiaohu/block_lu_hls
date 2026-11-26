#include "pb_csc_kernels.h"

#define PB_BL_STR_I(X) #X
#define PB_BL_STR(X) PB_BL_STR_I(X)

#ifndef PB_COSIM_LANE_DEPTH
#define PB_COSIM_LANE_DEPTH 8192
#endif

/* Keep this integration-only top small enough for actual-matrix RTL runs.
 * processed_circuit_1 needs at most 6479 packed words per lane for 2x2 and
 * 3210 for 4x4.  The isolated 1x1 whole-matrix regression needs more than
 * 8192 packed words per lane, so 16384 is the smallest common validation
 * depth that covers 1x1, 2x2 and 4x4 while remaining below the deployment
 * ABI's conservative 65536-word depth. */
extern "C" void pb_block_lu_factor4_cosim_engine(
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
#define PB_BL_M(P,B,D) _Pragma(PB_BL_STR(HLS INTERFACE m_axi port=P offset=slave bundle=B depth=D))
#define PB_BL_S(P) _Pragma(PB_BL_STR(HLS INTERFACE s_axilite port=P bundle=control))
    PB_BL_M(a_ptr,bl_a_meta,4097)
    PB_BL_M(a_pack_ptr,bl_a_meta,4097)
    PB_BL_M(a_lane0,bl_a_l0,PB_COSIM_LANE_DEPTH)
    PB_BL_M(a_lane1,bl_a_l1,PB_COSIM_LANE_DEPTH)
    PB_BL_M(a_lane2,bl_a_l2,PB_COSIM_LANE_DEPTH)
    PB_BL_M(a_lane3,bl_a_l3,PB_COSIM_LANE_DEPTH)
    PB_BL_M(l_ptr,bl_l_meta,4097)
    PB_BL_M(l_pack_ptr,bl_l_meta,4097)
    PB_BL_M(l_lane0,bl_l_l0,PB_COSIM_LANE_DEPTH)
    PB_BL_M(l_lane1,bl_l_l1,PB_COSIM_LANE_DEPTH)
    PB_BL_M(l_lane2,bl_l_l2,PB_COSIM_LANE_DEPTH)
    PB_BL_M(l_lane3,bl_l_l3,PB_COSIM_LANE_DEPTH)
    PB_BL_M(u_ptr,bl_u_meta,4097)
    PB_BL_M(u_pack_ptr,bl_u_meta,4097)
    PB_BL_M(u_lane0,bl_u_l0,PB_COSIM_LANE_DEPTH)
    PB_BL_M(u_lane1,bl_u_l1,PB_COSIM_LANE_DEPTH)
    PB_BL_M(u_lane2,bl_u_l2,PB_COSIM_LANE_DEPTH)
    PB_BL_M(u_lane3,bl_u_l3,PB_COSIM_LANE_DEPTH)
    PB_BL_S(mode)
    PB_BL_S(a_ptr) PB_BL_S(a_pack_ptr)
    PB_BL_S(a_lane0) PB_BL_S(a_lane1) PB_BL_S(a_lane2) PB_BL_S(a_lane3)
    PB_BL_S(l_ptr) PB_BL_S(l_pack_ptr)
    PB_BL_S(l_lane0) PB_BL_S(l_lane1) PB_BL_S(l_lane2) PB_BL_S(l_lane3)
    PB_BL_S(u_ptr) PB_BL_S(u_pack_ptr)
    PB_BL_S(u_lane0) PB_BL_S(u_lane1) PB_BL_S(u_lane2) PB_BL_S(u_lane3)
    PB_BL_S(a_rows) PB_BL_S(a_cols) PB_BL_S(shared_dim)
    PB_BL_S(pivot_eps) PB_BL_S(status) PB_BL_S(return)

    if (mode == PB_LU_SHARED_SSSSM) {
#ifdef PB_COSIM_SSSSM_PACKED_ALL
        /* Direct sparse marker/update path.  Keep the stream-merge shadow as
         * the default so historical results remain reproducible; dedicated
         * co-sim experiments opt into this path at compile time. */
        pb_ssssm_csc_tv_factor4_packed_all(
            a_ptr, a_pack_ptr, a_lane0, a_lane1, a_lane2, a_lane3,
            l_ptr, l_pack_ptr, l_lane0, l_lane1, l_lane2, l_lane3,
            u_ptr, u_pack_ptr, u_lane0, u_lane1, u_lane2, u_lane3,
            a_rows, a_cols, shared_dim, status);
#else
        pb_ssssm_csc_tv_factor4_streammerge_shadow(
            a_ptr, a_pack_ptr, a_lane0, a_lane1, a_lane2, a_lane3,
            l_ptr, l_pack_ptr, l_lane0, l_lane1, l_lane2, l_lane3,
            u_ptr, u_pack_ptr, u_lane0, u_lane1, u_lane2, u_lane3,
            a_rows, a_cols, shared_dim, status);
#endif
    } else {
        pb_lu_factor4_shared_engine_v2(
            mode,
            a_ptr, a_pack_ptr, a_lane0, a_lane1, a_lane2, a_lane3,
            l_ptr, l_pack_ptr, l_lane0, l_lane1, l_lane2, l_lane3,
            u_ptr, u_pack_ptr, u_lane0, u_lane1, u_lane2, u_lane3,
            a_rows, a_cols, shared_dim, pivot_eps, status);
    }
#undef PB_BL_S
#undef PB_BL_M
}

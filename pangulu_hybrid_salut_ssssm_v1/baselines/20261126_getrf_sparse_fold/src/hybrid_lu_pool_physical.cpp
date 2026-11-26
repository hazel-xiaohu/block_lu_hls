#include "hybrid_lu_pool_physical.h"

static void pb_lu_physical_slot(const pb_hybrid_lu_slot_args &s,
                                pb_hls_u32 &status)
{
#pragma HLS INLINE off
    pb_lu_factor4_shared_engine_v2(
        s.mode,s.a_ptr,s.a_pack_ptr,s.a_lane0,s.a_lane1,s.a_lane2,s.a_lane3,
        s.l_ptr,s.l_pack_ptr,s.l_lane0,s.l_lane1,s.l_lane2,s.l_lane3,
        s.u_ptr,s.u_pack_ptr,s.u_lane0,s.u_lane1,s.u_lane2,s.u_lane3,
        s.a_rows,s.a_cols,s.shared_dim,s.pivot_eps,status);
}

extern "C" void pb_lu_factor4_physical_slot_direct_shadow(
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
#define PB_DIRECT_STR_I(X) #X
#define PB_DIRECT_STR(X) PB_DIRECT_STR_I(X)
#define PB_DIRECT_M(P,B,D) _Pragma(PB_DIRECT_STR(HLS INTERFACE m_axi port=P offset=slave bundle=B depth=D))
#define PB_DIRECT_S(P) _Pragma(PB_DIRECT_STR(HLS INTERFACE s_axilite port=P bundle=control))
    PB_DIRECT_M(a_ptr,d_a_meta,4097) PB_DIRECT_M(a_pack_ptr,d_a_meta,4097)
    PB_DIRECT_M(a_lane0,d_a_l0,65536) PB_DIRECT_M(a_lane1,d_a_l1,65536)
    PB_DIRECT_M(a_lane2,d_a_l2,65536) PB_DIRECT_M(a_lane3,d_a_l3,65536)
    PB_DIRECT_M(l_ptr,d_l_meta,4097) PB_DIRECT_M(l_pack_ptr,d_l_meta,4097)
    PB_DIRECT_M(l_lane0,d_l_l0,65536) PB_DIRECT_M(l_lane1,d_l_l1,65536)
    PB_DIRECT_M(l_lane2,d_l_l2,65536) PB_DIRECT_M(l_lane3,d_l_l3,65536)
    PB_DIRECT_M(u_ptr,d_u_meta,4097) PB_DIRECT_M(u_pack_ptr,d_u_meta,4097)
    PB_DIRECT_M(u_lane0,d_u_l0,65536) PB_DIRECT_M(u_lane1,d_u_l1,65536)
    PB_DIRECT_M(u_lane2,d_u_l2,65536) PB_DIRECT_M(u_lane3,d_u_l3,65536)
    PB_DIRECT_S(mode) PB_DIRECT_S(a_ptr) PB_DIRECT_S(a_pack_ptr)
    PB_DIRECT_S(a_lane0) PB_DIRECT_S(a_lane1) PB_DIRECT_S(a_lane2) PB_DIRECT_S(a_lane3)
    PB_DIRECT_S(l_ptr) PB_DIRECT_S(l_pack_ptr)
    PB_DIRECT_S(l_lane0) PB_DIRECT_S(l_lane1) PB_DIRECT_S(l_lane2) PB_DIRECT_S(l_lane3)
    PB_DIRECT_S(u_ptr) PB_DIRECT_S(u_pack_ptr)
    PB_DIRECT_S(u_lane0) PB_DIRECT_S(u_lane1) PB_DIRECT_S(u_lane2) PB_DIRECT_S(u_lane3)
    PB_DIRECT_S(a_rows) PB_DIRECT_S(a_cols) PB_DIRECT_S(shared_dim)
    PB_DIRECT_S(pivot_eps) PB_DIRECT_S(status) PB_DIRECT_S(return)
    pb_lu_factor4_shared_engine_v2(
        mode,a_ptr,a_pack_ptr,a_lane0,a_lane1,a_lane2,a_lane3,
        l_ptr,l_pack_ptr,l_lane0,l_lane1,l_lane2,l_lane3,
        u_ptr,u_pack_ptr,u_lane0,u_lane1,u_lane2,u_lane3,
        a_rows,a_cols,shared_dim,pivot_eps,status);
#undef PB_DIRECT_S
#undef PB_DIRECT_M
#undef PB_DIRECT_STR
#undef PB_DIRECT_STR_I
}

extern "C" void pb_lu_factor4_physical_pool4_shadow(
    pb_hls_u32 mode0,
    const pb_hls_u32 *a0_ptr, const pb_hls_u32 *a0_pack_ptr,
    pb_hls_lword *a0_lane0, pb_hls_lword *a0_lane1,
    pb_hls_lword *a0_lane2, pb_hls_lword *a0_lane3,
    const pb_hls_u32 *l0_ptr, const pb_hls_u32 *l0_pack_ptr,
    pb_hls_lword *l0_lane0, pb_hls_lword *l0_lane1,
    pb_hls_lword *l0_lane2, pb_hls_lword *l0_lane3,
    const pb_hls_u32 *u0_ptr, const pb_hls_u32 *u0_pack_ptr,
    pb_hls_lword *u0_lane0, pb_hls_lword *u0_lane1,
    pb_hls_lword *u0_lane2, pb_hls_lword *u0_lane3,
    pb_hls_u32 a0_rows, pb_hls_u32 a0_cols, pb_hls_u32 shared0,
    pb_hls_f32 eps0,
    pb_hls_u32 mode1,
    const pb_hls_u32 *a1_ptr, const pb_hls_u32 *a1_pack_ptr,
    pb_hls_lword *a1_lane0, pb_hls_lword *a1_lane1,
    pb_hls_lword *a1_lane2, pb_hls_lword *a1_lane3,
    const pb_hls_u32 *l1_ptr, const pb_hls_u32 *l1_pack_ptr,
    pb_hls_lword *l1_lane0, pb_hls_lword *l1_lane1,
    pb_hls_lword *l1_lane2, pb_hls_lword *l1_lane3,
    const pb_hls_u32 *u1_ptr, const pb_hls_u32 *u1_pack_ptr,
    pb_hls_lword *u1_lane0, pb_hls_lword *u1_lane1,
    pb_hls_lword *u1_lane2, pb_hls_lword *u1_lane3,
    pb_hls_u32 a1_rows, pb_hls_u32 a1_cols, pb_hls_u32 shared1,
    pb_hls_f32 eps1,
    pb_hls_u32 mode2,
    const pb_hls_u32 *a2_ptr, const pb_hls_u32 *a2_pack_ptr,
    pb_hls_lword *a2_lane0, pb_hls_lword *a2_lane1,
    pb_hls_lword *a2_lane2, pb_hls_lword *a2_lane3,
    const pb_hls_u32 *l2_ptr, const pb_hls_u32 *l2_pack_ptr,
    pb_hls_lword *l2_lane0, pb_hls_lword *l2_lane1,
    pb_hls_lword *l2_lane2, pb_hls_lword *l2_lane3,
    const pb_hls_u32 *u2_ptr, const pb_hls_u32 *u2_pack_ptr,
    pb_hls_lword *u2_lane0, pb_hls_lword *u2_lane1,
    pb_hls_lword *u2_lane2, pb_hls_lword *u2_lane3,
    pb_hls_u32 a2_rows, pb_hls_u32 a2_cols, pb_hls_u32 shared2,
    pb_hls_f32 eps2,
    pb_hls_u32 mode3,
    const pb_hls_u32 *a3_ptr, const pb_hls_u32 *a3_pack_ptr,
    pb_hls_lword *a3_lane0, pb_hls_lword *a3_lane1,
    pb_hls_lword *a3_lane2, pb_hls_lword *a3_lane3,
    const pb_hls_u32 *l3_ptr, const pb_hls_u32 *l3_pack_ptr,
    pb_hls_lword *l3_lane0, pb_hls_lword *l3_lane1,
    pb_hls_lword *l3_lane2, pb_hls_lword *l3_lane3,
    const pb_hls_u32 *u3_ptr, const pb_hls_u32 *u3_pack_ptr,
    pb_hls_lword *u3_lane0, pb_hls_lword *u3_lane1,
    pb_hls_lword *u3_lane2, pb_hls_lword *u3_lane3,
    pb_hls_u32 a3_rows, pb_hls_u32 a3_cols, pb_hls_u32 shared3,
    pb_hls_f32 eps3,
    pb_hls_u32 &status0, pb_hls_u32 &status1,
    pb_hls_u32 &status2, pb_hls_u32 &status3)
{
#define PB_POOL_STR_I(X) #X
#define PB_POOL_STR(X) PB_POOL_STR_I(X)
#define PB_POOL_M(P,B,D) _Pragma(PB_POOL_STR(HLS INTERFACE m_axi port=P offset=slave bundle=B depth=D))
#define PB_POOL_S(P) _Pragma(PB_POOL_STR(HLS INTERFACE s_axilite port=P bundle=control))
#define PB_POOL_SCALARS(I) \
    PB_POOL_S(mode##I) PB_POOL_S(a##I##_ptr) PB_POOL_S(a##I##_pack_ptr) \
    PB_POOL_S(a##I##_lane0) PB_POOL_S(a##I##_lane1) PB_POOL_S(a##I##_lane2) PB_POOL_S(a##I##_lane3) \
    PB_POOL_S(l##I##_ptr) PB_POOL_S(l##I##_pack_ptr) \
    PB_POOL_S(l##I##_lane0) PB_POOL_S(l##I##_lane1) PB_POOL_S(l##I##_lane2) PB_POOL_S(l##I##_lane3) \
    PB_POOL_S(u##I##_ptr) PB_POOL_S(u##I##_pack_ptr) \
    PB_POOL_S(u##I##_lane0) PB_POOL_S(u##I##_lane1) PB_POOL_S(u##I##_lane2) PB_POOL_S(u##I##_lane3) \
    PB_POOL_S(a##I##_rows) PB_POOL_S(a##I##_cols) PB_POOL_S(shared##I) PB_POOL_S(eps##I)
    /* Metadata and four value lanes use worker-local AXI bundles. */
    PB_POOL_M(a0_ptr,p0_a_meta,4097) PB_POOL_M(a0_pack_ptr,p0_a_meta,4097)
    PB_POOL_M(a0_lane0,p0_a_l0,65536) PB_POOL_M(a0_lane1,p0_a_l1,65536)
    PB_POOL_M(a0_lane2,p0_a_l2,65536) PB_POOL_M(a0_lane3,p0_a_l3,65536)
    PB_POOL_M(l0_ptr,p0_l_meta,4097) PB_POOL_M(l0_pack_ptr,p0_l_meta,4097)
    PB_POOL_M(l0_lane0,p0_l_l0,65536) PB_POOL_M(l0_lane1,p0_l_l1,65536)
    PB_POOL_M(l0_lane2,p0_l_l2,65536) PB_POOL_M(l0_lane3,p0_l_l3,65536)
    PB_POOL_M(u0_ptr,p0_u_meta,4097) PB_POOL_M(u0_pack_ptr,p0_u_meta,4097)
    PB_POOL_M(u0_lane0,p0_u_l0,65536) PB_POOL_M(u0_lane1,p0_u_l1,65536)
    PB_POOL_M(u0_lane2,p0_u_l2,65536) PB_POOL_M(u0_lane3,p0_u_l3,65536)
    PB_POOL_M(a1_ptr,p1_a_meta,4097) PB_POOL_M(a1_pack_ptr,p1_a_meta,4097)
    PB_POOL_M(a1_lane0,p1_a_l0,65536) PB_POOL_M(a1_lane1,p1_a_l1,65536)
    PB_POOL_M(a1_lane2,p1_a_l2,65536) PB_POOL_M(a1_lane3,p1_a_l3,65536)
    PB_POOL_M(l1_ptr,p1_l_meta,4097) PB_POOL_M(l1_pack_ptr,p1_l_meta,4097)
    PB_POOL_M(l1_lane0,p1_l_l0,65536) PB_POOL_M(l1_lane1,p1_l_l1,65536)
    PB_POOL_M(l1_lane2,p1_l_l2,65536) PB_POOL_M(l1_lane3,p1_l_l3,65536)
    PB_POOL_M(u1_ptr,p1_u_meta,4097) PB_POOL_M(u1_pack_ptr,p1_u_meta,4097)
    PB_POOL_M(u1_lane0,p1_u_l0,65536) PB_POOL_M(u1_lane1,p1_u_l1,65536)
    PB_POOL_M(u1_lane2,p1_u_l2,65536) PB_POOL_M(u1_lane3,p1_u_l3,65536)
    PB_POOL_M(a2_ptr,p2_a_meta,4097) PB_POOL_M(a2_pack_ptr,p2_a_meta,4097)
    PB_POOL_M(a2_lane0,p2_a_l0,65536) PB_POOL_M(a2_lane1,p2_a_l1,65536)
    PB_POOL_M(a2_lane2,p2_a_l2,65536) PB_POOL_M(a2_lane3,p2_a_l3,65536)
    PB_POOL_M(l2_ptr,p2_l_meta,4097) PB_POOL_M(l2_pack_ptr,p2_l_meta,4097)
    PB_POOL_M(l2_lane0,p2_l_l0,65536) PB_POOL_M(l2_lane1,p2_l_l1,65536)
    PB_POOL_M(l2_lane2,p2_l_l2,65536) PB_POOL_M(l2_lane3,p2_l_l3,65536)
    PB_POOL_M(u2_ptr,p2_u_meta,4097) PB_POOL_M(u2_pack_ptr,p2_u_meta,4097)
    PB_POOL_M(u2_lane0,p2_u_l0,65536) PB_POOL_M(u2_lane1,p2_u_l1,65536)
    PB_POOL_M(u2_lane2,p2_u_l2,65536) PB_POOL_M(u2_lane3,p2_u_l3,65536)
    PB_POOL_M(a3_ptr,p3_a_meta,4097) PB_POOL_M(a3_pack_ptr,p3_a_meta,4097)
    PB_POOL_M(a3_lane0,p3_a_l0,65536) PB_POOL_M(a3_lane1,p3_a_l1,65536)
    PB_POOL_M(a3_lane2,p3_a_l2,65536) PB_POOL_M(a3_lane3,p3_a_l3,65536)
    PB_POOL_M(l3_ptr,p3_l_meta,4097) PB_POOL_M(l3_pack_ptr,p3_l_meta,4097)
    PB_POOL_M(l3_lane0,p3_l_l0,65536) PB_POOL_M(l3_lane1,p3_l_l1,65536)
    PB_POOL_M(l3_lane2,p3_l_l2,65536) PB_POOL_M(l3_lane3,p3_l_l3,65536)
    PB_POOL_M(u3_ptr,p3_u_meta,4097) PB_POOL_M(u3_pack_ptr,p3_u_meta,4097)
    PB_POOL_M(u3_lane0,p3_u_l0,65536) PB_POOL_M(u3_lane1,p3_u_l1,65536)
    PB_POOL_M(u3_lane2,p3_u_l2,65536) PB_POOL_M(u3_lane3,p3_u_l3,65536)
    PB_POOL_SCALARS(0) PB_POOL_SCALARS(1) PB_POOL_SCALARS(2) PB_POOL_SCALARS(3)
    PB_POOL_S(status0) PB_POOL_S(status1) PB_POOL_S(status2) PB_POOL_S(status3) PB_POOL_S(return)
#undef PB_POOL_SCALARS
#undef PB_POOL_S
#undef PB_POOL_M
#undef PB_POOL_STR
#undef PB_POOL_STR_I
    pb_hls_u32 slot_status0 = PB_HLS_OK;
    pb_hls_u32 slot_status1 = PB_HLS_OK;
    pb_hls_u32 slot_status2 = PB_HLS_OK;
    pb_hls_u32 slot_status3 = PB_HLS_OK;
/* The first physical-shell gate deliberately keeps the calls in a
 * deterministic control sequence.  This isolates ABI/worker correctness;
 * DATAFLOW overlap is enabled only after this shell passes RTL co-simulation. */
    pb_hybrid_lu_slot_args slot0 = {mode0,a0_ptr,a0_pack_ptr,a0_lane0,a0_lane1,a0_lane2,a0_lane3,l0_ptr,l0_pack_ptr,l0_lane0,l0_lane1,l0_lane2,l0_lane3,u0_ptr,u0_pack_ptr,u0_lane0,u0_lane1,u0_lane2,u0_lane3,a0_rows,a0_cols,shared0,eps0};
    pb_hybrid_lu_slot_args slot1 = {mode1,a1_ptr,a1_pack_ptr,a1_lane0,a1_lane1,a1_lane2,a1_lane3,l1_ptr,l1_pack_ptr,l1_lane0,l1_lane1,l1_lane2,l1_lane3,u1_ptr,u1_pack_ptr,u1_lane0,u1_lane1,u1_lane2,u1_lane3,a1_rows,a1_cols,shared1,eps1};
    pb_hybrid_lu_slot_args slot2 = {mode2,a2_ptr,a2_pack_ptr,a2_lane0,a2_lane1,a2_lane2,a2_lane3,l2_ptr,l2_pack_ptr,l2_lane0,l2_lane1,l2_lane2,l2_lane3,u2_ptr,u2_pack_ptr,u2_lane0,u2_lane1,u2_lane2,u2_lane3,a2_rows,a2_cols,shared2,eps2};
    pb_hybrid_lu_slot_args slot3 = {mode3,a3_ptr,a3_pack_ptr,a3_lane0,a3_lane1,a3_lane2,a3_lane3,l3_ptr,l3_pack_ptr,l3_lane0,l3_lane1,l3_lane2,l3_lane3,u3_ptr,u3_pack_ptr,u3_lane0,u3_lane1,u3_lane2,u3_lane3,a3_rows,a3_cols,shared3,eps3};
#ifdef PB_STAGE4_PARALLEL
#pragma HLS DATAFLOW
    pb_lu_physical_slot(slot0,slot_status0);
    pb_lu_physical_slot(slot1,slot_status1);
    pb_lu_physical_slot(slot2,slot_status2);
    pb_lu_physical_slot(slot3,slot_status3);
#else
    pb_lu_physical_slot(slot0,slot_status0);
#ifdef PB_STAGE4_SINGLE_SLOT
    slot_status1 = PB_HLS_OK;
    slot_status2 = PB_HLS_OK;
    slot_status3 = PB_HLS_OK;
#else
    pb_lu_physical_slot(slot1,slot_status1);
    pb_lu_physical_slot(slot2,slot_status2);
    pb_lu_physical_slot(slot3,slot_status3);
#endif
#endif
    status0 = slot_status0;
    status1 = slot_status1;
    status2 = slot_status2;
    status3 = slot_status3;
}

#ifndef PB_HYBRID_TARGET_SERVER4X4_IP_H
#define PB_HYBRID_TARGET_SERVER4X4_IP_H

#include "hybrid_pool4x4_tiled.h"

extern "C" void pb_p4x4_target_server_ip(
    const pb_hls_u32 target_row[PB_P4X4_TARGET_CAP],
    const pb_hls_f32 target_value[PB_P4X4_TARGET_CAP],
    pb_hls_f32 output_value[PB_P4X4_TARGET_CAP],
    hls::stream<pb_p4x4_target_request> &r0,hls::stream<pb_p4x4_target_request> &r1,
    hls::stream<pb_p4x4_target_request> &r2,hls::stream<pb_p4x4_target_request> &r3,
    hls::stream<pb_p4x4_target_request> &r4,hls::stream<pb_p4x4_target_request> &r5,
    hls::stream<pb_p4x4_target_request> &r6,hls::stream<pb_p4x4_target_request> &r7,
    hls::stream<pb_p4x4_target_item> &t0,hls::stream<pb_p4x4_target_item> &t1,
    hls::stream<pb_p4x4_target_item> &t2,hls::stream<pb_p4x4_target_item> &t3,
    hls::stream<pb_p4x4_target_item> &t4,hls::stream<pb_p4x4_target_item> &t5,
    hls::stream<pb_p4x4_target_item> &t6,hls::stream<pb_p4x4_target_item> &t7,
    hls::stream<pb_p4x4_output_item> &o0,hls::stream<pb_p4x4_output_item> &o1,
    hls::stream<pb_p4x4_output_item> &o2,hls::stream<pb_p4x4_output_item> &o3,
    hls::stream<pb_p4x4_output_item> &o4,hls::stream<pb_p4x4_output_item> &o5,
    hls::stream<pb_p4x4_output_item> &o6,hls::stream<pb_p4x4_output_item> &o7,
    hls::stream<pb_p4x4_commit_ack> &c0,hls::stream<pb_p4x4_commit_ack> &c1,
    hls::stream<pb_p4x4_commit_ack> &c2,hls::stream<pb_p4x4_commit_ack> &c3,
    hls::stream<pb_p4x4_commit_ack> &c4,hls::stream<pb_p4x4_commit_ack> &c5,
    hls::stream<pb_p4x4_commit_ack> &c6,hls::stream<pb_p4x4_commit_ack> &c7,
    hls::stream<pb_p4x4_panel_invalidate> &i0,
    hls::stream<pb_p4x4_panel_invalidate> &i1,
    hls::stream<pb_p4x4_panel_invalidate> &i2,
    hls::stream<pb_p4x4_panel_invalidate> &i3,
    hls::stream<pb_p4x4_panel_invalidate_ack> &a0,
    hls::stream<pb_p4x4_panel_invalidate_ack> &a1,
    hls::stream<pb_p4x4_panel_invalidate_ack> &a2,
    hls::stream<pb_p4x4_panel_invalidate_ack> &a3,
    pb_hls_u32 worker_status[PB_P4X4_WORKERS],pb_hls_u32 &status);

#endif

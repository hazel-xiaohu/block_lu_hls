#ifndef PB_HYBRID_WORKER4X4_IP_H
#define PB_HYBRID_WORKER4X4_IP_H

#include "hybrid_pool4x4_tiled.h"

extern "C" void pb_p4x4_worker_ip(
    pb_hls_u32 client,
    hls::stream<pb_p4x4_tiled_cmd> &command_fifo,
    hls::stream<pb_p4x4_target_request> &target_request_fifo,
    hls::stream<pb_p4x4_target_item> &target_fifo,
    hls::stream<pb_p4x4_panel_request> &panel_request_fifo,
    hls::stream<pb_p4x4_panel_word> &panel_fifo,
    hls::stream<pb_p4x4_output_item> &output_fifo,
    hls::stream<pb_p4x4_commit_ack> &commit_ack_fifo);

#endif

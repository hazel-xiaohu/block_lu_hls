#include "hybrid_pool4x4_tiled.h"
#include <hls_stream.h>

static void pb_p4x4_write_cmd(pb_hls_u32 client,const pb_p4x4_tiled_cmd &cmd,
    hls::stream<pb_p4x4_tiled_cmd> &c0,hls::stream<pb_p4x4_tiled_cmd> &c1,
    hls::stream<pb_p4x4_tiled_cmd> &c2,hls::stream<pb_p4x4_tiled_cmd> &c3,
    hls::stream<pb_p4x4_tiled_cmd> &c4,hls::stream<pb_p4x4_tiled_cmd> &c5,
    hls::stream<pb_p4x4_tiled_cmd> &c6,hls::stream<pb_p4x4_tiled_cmd> &c7)
{
#pragma HLS INLINE
    switch(client) {
    case 0U:c0.write(cmd);break; case 1U:c1.write(cmd);break;
    case 2U:c2.write(cmd);break; case 3U:c3.write(cmd);break;
    case 4U:c4.write(cmd);break; case 5U:c5.write(cmd);break;
    case 6U:c6.write(cmd);break; default:c7.write(cmd);break;
    }
}

static void pb_p4x4_write_target(pb_hls_u32 client,const pb_p4x4_target_item &item,
    hls::stream<pb_p4x4_target_item> &t0,hls::stream<pb_p4x4_target_item> &t1,
    hls::stream<pb_p4x4_target_item> &t2,hls::stream<pb_p4x4_target_item> &t3,
    hls::stream<pb_p4x4_target_item> &t4,hls::stream<pb_p4x4_target_item> &t5,
    hls::stream<pb_p4x4_target_item> &t6,hls::stream<pb_p4x4_target_item> &t7)
{
#pragma HLS INLINE
    switch(client) {
    case 0U:t0.write(item);break; case 1U:t1.write(item);break;
    case 2U:t2.write(item);break; case 3U:t3.write(item);break;
    case 4U:t4.write(item);break; case 5U:t5.write(item);break;
    case 6U:t6.write(item);break; default:t7.write(item);break;
    }
}

static bool pb_p4x4_read_output(pb_hls_u32 client,pb_p4x4_output_item &item,
    hls::stream<pb_p4x4_output_item> &o0,hls::stream<pb_p4x4_output_item> &o1,
    hls::stream<pb_p4x4_output_item> &o2,hls::stream<pb_p4x4_output_item> &o3,
    hls::stream<pb_p4x4_output_item> &o4,hls::stream<pb_p4x4_output_item> &o5,
    hls::stream<pb_p4x4_output_item> &o6,hls::stream<pb_p4x4_output_item> &o7)
{
#pragma HLS INLINE
    switch(client) {
    case 0U:return o0.read_nb(item); case 1U:return o1.read_nb(item);
    case 2U:return o2.read_nb(item); case 3U:return o3.read_nb(item);
    case 4U:return o4.read_nb(item); case 5U:return o5.read_nb(item);
    case 6U:return o6.read_nb(item); default:return o7.read_nb(item);
    }
}

static pb_hls_u32 pb_p4x4_row(pb_hls_lword word)
{
#pragma HLS INLINE
    return (pb_hls_u32)(word & 0xffffffffULL);
}

static pb_hls_f32 pb_p4x4_value(pb_hls_lword word)
{
#pragma HLS INLINE
    union { pb_hls_u32 u; pb_hls_f32 f; } bits;
    bits.u=(pb_hls_u32)(word>>32U);
    return bits.f;
}

static pb_hls_f32 pb_p4x4_mul0(pb_hls_f32 a,pb_hls_f32 b)
{
#pragma HLS INLINE off
    pb_hls_f32 result=a*b;
#pragma HLS BIND_OP variable=result op=fmul impl=fulldsp
    return result;
}
static pb_hls_f32 pb_p4x4_mul1(pb_hls_f32 a,pb_hls_f32 b)
{
#pragma HLS INLINE off
    pb_hls_f32 result=a*b;
#pragma HLS BIND_OP variable=result op=fmul impl=fulldsp
    return result;
}
static pb_hls_f32 pb_p4x4_mul2(pb_hls_f32 a,pb_hls_f32 b)
{
#pragma HLS INLINE off
    pb_hls_f32 result=a*b;
#pragma HLS BIND_OP variable=result op=fmul impl=fulldsp
    return result;
}
static pb_hls_f32 pb_p4x4_mul3(pb_hls_f32 a,pb_hls_f32 b)
{
#pragma HLS INLINE off
    pb_hls_f32 result=a*b;
#pragma HLS BIND_OP variable=result op=fmul impl=fulldsp
    return result;
}

static void pb_p4x4_feed_commands(
    const pb_p4x4_tiled_cmd commands[PB_P4X4_WORKERS],
    hls::stream<pb_p4x4_tiled_cmd> &c0,
    hls::stream<pb_p4x4_tiled_cmd> &c1,
    hls::stream<pb_p4x4_tiled_cmd> &c2,
    hls::stream<pb_p4x4_tiled_cmd> &c3,
    hls::stream<pb_p4x4_tiled_cmd> &c4,
    hls::stream<pb_p4x4_tiled_cmd> &c5,
    hls::stream<pb_p4x4_tiled_cmd> &c6,
    hls::stream<pb_p4x4_tiled_cmd> &c7)
{
#pragma HLS INLINE off
    for (pb_hls_u32 client=0U;client<PB_P4X4_WORKERS;++client) {
        const pb_p4x4_tiled_cmd cmd=commands[client];
        pb_p4x4_write_cmd(client,cmd,c0,c1,c2,c3,c4,c5,c6,c7);
    }
}

static void pb_p4x4_tiled_worker(
    pb_hls_u32 client,
    hls::stream<pb_p4x4_tiled_cmd> &command_fifo,
    hls::stream<pb_p4x4_target_request> &target_request_fifo,
    hls::stream<pb_p4x4_target_item> &target_fifo,
    hls::stream<pb_p4x4_panel_request> &request_fifo,
    hls::stream<pb_p4x4_panel_word> &panel_fifo,
    hls::stream<pb_p4x4_output_item> &output_fifo,
    hls::stream<pb_p4x4_commit_ack> &commit_ack_fifo)
{
#pragma HLS INLINE off
#ifdef PB_P4X4_SHARED_TILED_PINGPONG
    /* Resource-validation form of the final worker-local storage contract.
     *
     * The old shadow kept one base array plus four lane-private deltas in
     * BRAM.  That is five complete value memories per worker and leaves no
     * second bank with which to overlap the next A tile load.  In this form
     * the four deltas are placed in URAM.  The base stays separate so the
     * floating-point addition order remains bit-for-bit identical to the
     * baseline shadow.  Two physically independent banks are retained so a
     * rolling worker can fill one A tile while the other is consumed.
     *
     * The bank selector is runtime data (the target column parity), which
     * prevents HLS from deleting either bank.  This shadow still processes
     * one tile per command; it validates the numerical representation and
     * the intended URAM footprint before the rolling command adapter is
     * changed. */
    pb_hls_f32 base_ping[PB_P4X4_TILE_ROWS];
    pb_hls_f32 base_pong[PB_P4X4_TILE_ROWS];
    pb_hls_f32 acc0_ping[PB_P4X4_TILE_ROWS];
    pb_hls_f32 acc1_ping[PB_P4X4_TILE_ROWS];
    pb_hls_f32 acc2_ping[PB_P4X4_TILE_ROWS];
    pb_hls_f32 acc3_ping[PB_P4X4_TILE_ROWS];
    pb_hls_f32 acc0_pong[PB_P4X4_TILE_ROWS];
    pb_hls_f32 acc1_pong[PB_P4X4_TILE_ROWS];
    pb_hls_f32 acc2_pong[PB_P4X4_TILE_ROWS];
    pb_hls_f32 acc3_pong[PB_P4X4_TILE_ROWS];
#pragma HLS BIND_STORAGE variable=base_ping type=RAM_2P impl=BRAM
#pragma HLS BIND_STORAGE variable=base_pong type=RAM_2P impl=BRAM
#pragma HLS BIND_STORAGE variable=acc0_ping type=RAM_2P impl=URAM latency=2
#pragma HLS BIND_STORAGE variable=acc1_ping type=RAM_2P impl=URAM latency=2
#pragma HLS BIND_STORAGE variable=acc2_ping type=RAM_2P impl=URAM latency=2
#pragma HLS BIND_STORAGE variable=acc3_ping type=RAM_2P impl=URAM latency=2
#pragma HLS BIND_STORAGE variable=acc0_pong type=RAM_2P impl=URAM latency=2
#pragma HLS BIND_STORAGE variable=acc1_pong type=RAM_2P impl=URAM latency=2
#pragma HLS BIND_STORAGE variable=acc2_pong type=RAM_2P impl=URAM latency=2
#pragma HLS BIND_STORAGE variable=acc3_pong type=RAM_2P impl=URAM latency=2
#else
    pb_hls_f32 base[PB_P4X4_TILE_ROWS];
#ifndef PB_P4X4_PROTOCOL_ONLY
    pb_hls_f32 delta0[PB_P4X4_TILE_ROWS];
    pb_hls_f32 delta1[PB_P4X4_TILE_ROWS];
    pb_hls_f32 delta2[PB_P4X4_TILE_ROWS];
    pb_hls_f32 delta3[PB_P4X4_TILE_ROWS];
#endif
#pragma HLS BIND_STORAGE variable=base type=RAM_2P impl=BRAM
#ifndef PB_P4X4_PROTOCOL_ONLY
#pragma HLS BIND_STORAGE variable=delta0 type=RAM_2P impl=BRAM
#pragma HLS BIND_STORAGE variable=delta1 type=RAM_2P impl=BRAM
#pragma HLS BIND_STORAGE variable=delta2 type=RAM_2P impl=BRAM
#pragma HLS BIND_STORAGE variable=delta3 type=RAM_2P impl=BRAM
#endif
#endif
    pb_hls_u32 mark0[PB_P4X4_TILE_ROWS];
#ifndef PB_P4X4_PROTOCOL_ONLY
    pb_hls_u32 mark1[PB_P4X4_TILE_ROWS];
    pb_hls_u32 mark2[PB_P4X4_TILE_ROWS];
    pb_hls_u32 mark3[PB_P4X4_TILE_ROWS];
#endif
    pb_hls_u32 out_row[PB_P4X4_TILE_ROWS];
    pb_hls_u32 out_index[PB_P4X4_TILE_ROWS];
#pragma HLS BIND_STORAGE variable=mark0 type=RAM_2P impl=BRAM
#ifndef PB_P4X4_PROTOCOL_ONLY
#pragma HLS BIND_STORAGE variable=mark1 type=RAM_2P impl=BRAM
#pragma HLS BIND_STORAGE variable=mark2 type=RAM_2P impl=BRAM
#pragma HLS BIND_STORAGE variable=mark3 type=RAM_2P impl=BRAM
#endif
#pragma HLS BIND_STORAGE variable=out_row type=RAM_2P impl=BRAM
#pragma HLS BIND_STORAGE variable=out_index type=RAM_2P impl=BRAM

    const pb_p4x4_tiled_cmd cmd=command_fifo.read();
#ifdef PB_P4X4_SHARED_TILED_PINGPONG
    const bool pong=(cmd.column&1U)!=0U;
#endif
    pb_hls_u32 local_status=PB_HLS_OK;
    const pb_hls_u32 expected_role=(client<PB_P4X4_LU_WORKERS)?PB_P4X4_ROLE_LU:PB_P4X4_ROLE_SSSSM;
    if (cmd.role!=expected_role || cmd.row_count==0U ||
        cmd.row_count>PB_P4X4_TILE_ROWS || cmd.target_count==0U ||
        cmd.target_count>PB_P4X4_TILE_ROWS ||
        cmd.target_offset>PB_P4X4_TARGET_CAP-cmd.target_count)
        local_status=PB_HLS_BAD_SIZE;

    pb_p4x4_target_request target_request={};
    target_request.client=client;target_request.matrix_id=cmd.matrix_id;
    target_request.column=cmd.column;target_request.word_base=cmd.word_base;
    target_request.word_count=cmd.word_count;
    target_request.target_offset=cmd.target_offset;
    target_request.target_count=cmd.target_count;
    target_request_fifo.write(target_request);

    for (pb_hls_u32 i=0U;i<PB_P4X4_TILE_ROWS;++i) {
#pragma HLS PIPELINE II=1
#ifdef PB_P4X4_SHARED_TILED_PINGPONG
        base_ping[i]=0.0f;
        base_pong[i]=0.0f;
        acc0_ping[i]=0.0f;
        acc1_ping[i]=0.0f;
        acc2_ping[i]=0.0f;
        acc3_ping[i]=0.0f;
        acc0_pong[i]=0.0f;
        acc1_pong[i]=0.0f;
        acc2_pong[i]=0.0f;
        acc3_pong[i]=0.0f;
#else
        base[i]=0.0f;
#ifndef PB_P4X4_PROTOCOL_ONLY
        delta0[i]=0.0f;
        delta1[i]=0.0f;
        delta2[i]=0.0f;
        delta3[i]=0.0f;
#endif
#endif
        mark0[i]=0U;
#ifndef PB_P4X4_PROTOCOL_ONLY
        mark1[i]=0U;
        mark2[i]=0U;
        mark3[i]=0U;
#endif
    }
    for (pb_hls_u32 i=0U;i<cmd.target_count;++i) {
#pragma HLS PIPELINE II=1
        const pb_p4x4_target_item item=target_fifo.read();
        out_row[i]=item.row;
        out_index[i]=item.index;
        if (item.row<cmd.row_base || item.row>=cmd.row_base+cmd.row_count) {
            local_status=PB_HLS_BAD_PATTERN;
        } else {
            const pb_hls_u32 local=item.row-cmd.row_base;
            if (mark0[local]) local_status=PB_HLS_BAD_PATTERN;
#ifdef PB_P4X4_SHARED_TILED_PINGPONG
            if (pong) base_pong[local]=item.value;
            else base_ping[local]=item.value;
#else
            base[local]=item.value;
#endif
            mark0[local]=1U;
#ifndef PB_P4X4_PROTOCOL_ONLY
            mark1[local]=1U;
            mark2[local]=1U;
            mark3[local]=1U;
#endif
        }
    }

    pb_p4x4_panel_request request={};
    request.client=client;
    request.matrix_id=cmd.matrix_id;
    request.column=cmd.column;
    request.lane_offset=cmd.lane_offset;
    request.word_base=cmd.word_base;
    request.word_count=cmd.word_count;
    request.entry_count=cmd.entry_count;
    request_fifo.write(request);

    for (pb_hls_u32 w=0U;w<cmd.word_count;++w) {
#pragma HLS PIPELINE II=1
        const pb_p4x4_panel_word item=panel_fifo.read();
        if (item.status!=PB_P4X4_CACHE_OK || item.index!=w)
            local_status=PB_HLS_BAD_PATTERN;
#ifndef PB_P4X4_PROTOCOL_ONLY
        const pb_hls_u32 packed=w*4U;
        const pb_hls_lword words[4]={item.lane0,item.lane1,item.lane2,item.lane3};
#pragma HLS ARRAY_PARTITION variable=words complete
        const pb_hls_u32 row0=pb_p4x4_row(words[0]);
        const pb_hls_u32 row1=pb_p4x4_row(words[1]);
        const pb_hls_u32 row2=pb_p4x4_row(words[2]);
        const pb_hls_u32 row3=pb_p4x4_row(words[3]);
        const bool a0=packed<cmd.entry_count && row0>=cmd.row_base && row0<cmd.row_base+cmd.row_count;
        const bool a1=packed+1U<cmd.entry_count && row1>=cmd.row_base && row1<cmd.row_base+cmd.row_count;
        const bool a2=packed+2U<cmd.entry_count && row2>=cmd.row_base && row2<cmd.row_base+cmd.row_count;
        const bool a3=packed+3U<cmd.entry_count && row3>=cmd.row_base && row3<cmd.row_base+cmd.row_count;
        const pb_hls_u32 i0=row0-cmd.row_base;
        const pb_hls_u32 i1=row1-cmd.row_base;
        const pb_hls_u32 i2=row2-cmd.row_base;
        const pb_hls_u32 i3=row3-cmd.row_base;
#ifdef PB_P4X4_SHARED_TILED_PINGPONG
#pragma HLS DEPENDENCE variable=acc0_ping inter false
#pragma HLS DEPENDENCE variable=acc1_ping inter false
#pragma HLS DEPENDENCE variable=acc2_ping inter false
#pragma HLS DEPENDENCE variable=acc3_ping inter false
#pragma HLS DEPENDENCE variable=acc0_pong inter false
#pragma HLS DEPENDENCE variable=acc1_pong inter false
#pragma HLS DEPENDENCE variable=acc2_pong inter false
#pragma HLS DEPENDENCE variable=acc3_pong inter false
        const pb_hls_f32 product0=pb_p4x4_mul0(pb_p4x4_value(words[0]),cmd.alpha);
        const pb_hls_f32 product1=pb_p4x4_mul1(pb_p4x4_value(words[1]),cmd.alpha);
        const pb_hls_f32 product2=pb_p4x4_mul2(pb_p4x4_value(words[2]),cmd.alpha);
        const pb_hls_f32 product3=pb_p4x4_mul3(pb_p4x4_value(words[3]),cmd.alpha);
        if (pong) {
            if (a0 && mark0[i0]) acc0_pong[i0]+=product0;
            if (a1 && mark1[i1]) acc1_pong[i1]+=product1;
            if (a2 && mark2[i2]) acc2_pong[i2]+=product2;
            if (a3 && mark3[i3]) acc3_pong[i3]+=product3;
        } else {
            if (a0 && mark0[i0]) acc0_ping[i0]+=product0;
            if (a1 && mark1[i1]) acc1_ping[i1]+=product1;
            if (a2 && mark2[i2]) acc2_ping[i2]+=product2;
            if (a3 && mark3[i3]) acc3_ping[i3]+=product3;
        }
#else
#pragma HLS DEPENDENCE variable=delta0 inter false
#pragma HLS DEPENDENCE variable=delta1 inter false
#pragma HLS DEPENDENCE variable=delta2 inter false
#pragma HLS DEPENDENCE variable=delta3 inter false
        if (a0 && mark0[i0]) delta0[i0]+=pb_p4x4_mul0(pb_p4x4_value(words[0]),cmd.alpha);
        if (a1 && mark1[i1]) delta1[i1]+=pb_p4x4_mul1(pb_p4x4_value(words[1]),cmd.alpha);
        if (a2 && mark2[i2]) delta2[i2]+=pb_p4x4_mul2(pb_p4x4_value(words[2]),cmd.alpha);
        if (a3 && mark3[i3]) delta3[i3]+=pb_p4x4_mul3(pb_p4x4_value(words[3]),cmd.alpha);
#endif
#endif
    }
    pb_p4x4_panel_request stop={};
    stop.client=client;
    stop.stop=1U;
    request_fifo.write(stop);

    for (pb_hls_u32 i=0U;i<cmd.target_count;++i) {
#pragma HLS PIPELINE II=1
        pb_p4x4_output_item out;
        const pb_hls_u32 local=out_row[i]-cmd.row_base;
#ifdef PB_P4X4_PROTOCOL_ONLY
        const pb_hls_u32 safe_local=local<PB_P4X4_TILE_ROWS?local:0U;
#ifdef PB_P4X4_SHARED_TILED_PINGPONG
        out.value=pong?base_pong[safe_local]:base_ping[safe_local];
#else
        out.value=base[safe_local];
#endif
#else
#ifdef PB_P4X4_SHARED_TILED_PINGPONG
        /* Select the active memory bank before the floating-point reduction.
         * Selecting the complete expression made HLS instantiate one adder
         * tree for ping and another for pong (192 rather than 128 DSPs at
         * the top).  These scalar muxes retain one common reduction tree. */
        const pb_hls_u32 safe_local=local<PB_P4X4_TILE_ROWS?local:0U;
        const pb_hls_f32 base_selected=pong?base_pong[safe_local]:base_ping[safe_local];
        const pb_hls_f32 acc0_selected=pong?acc0_pong[safe_local]:acc0_ping[safe_local];
        const pb_hls_f32 acc1_selected=pong?acc1_pong[safe_local]:acc1_ping[safe_local];
        const pb_hls_f32 acc2_selected=pong?acc2_pong[safe_local]:acc2_ping[safe_local];
        const pb_hls_f32 acc3_selected=pong?acc3_pong[safe_local]:acc3_ping[safe_local];
        out.value=(local<PB_P4X4_TILE_ROWS)?
            base_selected+acc0_selected+acc1_selected+acc2_selected+acc3_selected:0.0f;
#else
        out.value=(local<PB_P4X4_TILE_ROWS)?
            base[local]+delta0[local]+delta1[local]+delta2[local]+delta3[local]:0.0f;
#endif
#endif
        out.index=out_index[i];
        out.status=local_status;
        out.last=(i+1U==cmd.target_count)?1U:0U;
        output_fifo.write(out);
    }
    const pb_p4x4_commit_ack commit_ack=commit_ack_fifo.read();
    (void)commit_ack;
}

static bool pb_p4x4_read_target_request(pb_hls_u32 client,
    pb_p4x4_target_request &request,
    hls::stream<pb_p4x4_target_request> &r0,hls::stream<pb_p4x4_target_request> &r1,
    hls::stream<pb_p4x4_target_request> &r2,hls::stream<pb_p4x4_target_request> &r3,
    hls::stream<pb_p4x4_target_request> &r4,hls::stream<pb_p4x4_target_request> &r5,
    hls::stream<pb_p4x4_target_request> &r6,hls::stream<pb_p4x4_target_request> &r7)
{
#pragma HLS INLINE
    switch(client) {
    case 0U:return r0.read_nb(request);case 1U:return r1.read_nb(request);
    case 2U:return r2.read_nb(request);case 3U:return r3.read_nb(request);
    case 4U:return r4.read_nb(request);case 5U:return r5.read_nb(request);
    case 6U:return r6.read_nb(request);default:return r7.read_nb(request);
    }
}

static void pb_p4x4_write_commit_ack(pb_hls_u32 client,
    const pb_p4x4_commit_ack &ack,
    hls::stream<pb_p4x4_commit_ack> &a0,hls::stream<pb_p4x4_commit_ack> &a1,
    hls::stream<pb_p4x4_commit_ack> &a2,hls::stream<pb_p4x4_commit_ack> &a3,
    hls::stream<pb_p4x4_commit_ack> &a4,hls::stream<pb_p4x4_commit_ack> &a5,
    hls::stream<pb_p4x4_commit_ack> &a6,hls::stream<pb_p4x4_commit_ack> &a7)
{
#pragma HLS INLINE
    switch(client) {
    case 0U:a0.write(ack);break;case 1U:a1.write(ack);break;
    case 2U:a2.write(ack);break;case 3U:a3.write(ack);break;
    case 4U:a4.write(ack);break;case 5U:a5.write(ack);break;
    case 6U:a6.write(ack);break;default:a7.write(ack);break;
    }
}

static bool pb_p4x4_read_invalidate_ack(pb_hls_u32 bank,
    pb_p4x4_panel_invalidate_ack &ack,
    hls::stream<pb_p4x4_panel_invalidate_ack> &a0,
    hls::stream<pb_p4x4_panel_invalidate_ack> &a1,
    hls::stream<pb_p4x4_panel_invalidate_ack> &a2,
    hls::stream<pb_p4x4_panel_invalidate_ack> &a3)
{
#pragma HLS INLINE
    if(bank==0U)return a0.read_nb(ack);if(bank==1U)return a1.read_nb(ack);
    if(bank==2U)return a2.read_nb(ack);return a3.read_nb(ack);
}

static void pb_p4x4_write_invalidate(pb_hls_u32 bank,
    const pb_p4x4_panel_invalidate &invalidation,
    hls::stream<pb_p4x4_panel_invalidate> &i0,
    hls::stream<pb_p4x4_panel_invalidate> &i1,
    hls::stream<pb_p4x4_panel_invalidate> &i2,
    hls::stream<pb_p4x4_panel_invalidate> &i3)
{
#pragma HLS INLINE
    if(bank==0U)i0.write(invalidation);else if(bank==1U)i1.write(invalidation);
    else if(bank==2U)i2.write(invalidation);else i3.write(invalidation);
}

/* Sole owner of canonical A target reads and commits.  A commit is not
 * acknowledged to its worker until the address-hashed panel bank confirms
 * that any overlapping cached line has been invalidated. */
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
    pb_hls_u32 worker_status[PB_P4X4_WORKERS],pb_hls_u32 &status)
{
#pragma HLS INLINE off
#ifdef PB_TARGET_SERVER_IP_TOP
#pragma HLS INTERFACE m_axi port=target_row offset=slave bundle=target_row_in
#pragma HLS INTERFACE m_axi port=target_value offset=slave bundle=target_value_in
#pragma HLS INTERFACE m_axi port=output_value offset=slave bundle=target_out
#pragma HLS INTERFACE m_axi port=worker_status offset=slave bundle=event
#pragma HLS INTERFACE axis port=r0
#pragma HLS INTERFACE axis port=r1
#pragma HLS INTERFACE axis port=r2
#pragma HLS INTERFACE axis port=r3
#pragma HLS INTERFACE axis port=r4
#pragma HLS INTERFACE axis port=r5
#pragma HLS INTERFACE axis port=r6
#pragma HLS INTERFACE axis port=r7
#pragma HLS INTERFACE axis port=t0
#pragma HLS INTERFACE axis port=t1
#pragma HLS INTERFACE axis port=t2
#pragma HLS INTERFACE axis port=t3
#pragma HLS INTERFACE axis port=t4
#pragma HLS INTERFACE axis port=t5
#pragma HLS INTERFACE axis port=t6
#pragma HLS INTERFACE axis port=t7
#pragma HLS INTERFACE axis port=o0
#pragma HLS INTERFACE axis port=o1
#pragma HLS INTERFACE axis port=o2
#pragma HLS INTERFACE axis port=o3
#pragma HLS INTERFACE axis port=o4
#pragma HLS INTERFACE axis port=o5
#pragma HLS INTERFACE axis port=o6
#pragma HLS INTERFACE axis port=o7
#pragma HLS INTERFACE axis port=c0
#pragma HLS INTERFACE axis port=c1
#pragma HLS INTERFACE axis port=c2
#pragma HLS INTERFACE axis port=c3
#pragma HLS INTERFACE axis port=c4
#pragma HLS INTERFACE axis port=c5
#pragma HLS INTERFACE axis port=c6
#pragma HLS INTERFACE axis port=c7
#pragma HLS INTERFACE axis port=i0
#pragma HLS INTERFACE axis port=i1
#pragma HLS INTERFACE axis port=i2
#pragma HLS INTERFACE axis port=i3
#pragma HLS INTERFACE axis port=a0
#pragma HLS INTERFACE axis port=a1
#pragma HLS INTERFACE axis port=a2
#pragma HLS INTERFACE axis port=a3
#pragma HLS INTERFACE s_axilite port=status bundle=control
#pragma HLS INTERFACE s_axilite port=return bundle=control
#endif
    pb_p4x4_target_request metadata[PB_P4X4_WORKERS];
    bool read_done[PB_P4X4_WORKERS]={};
    bool commit_seen[PB_P4X4_WORKERS]={};
    bool invalidate_ack_seen[PB_P4X4_WORKERS]={};
    bool retired[PB_P4X4_WORKERS]={};
    pb_hls_u32 invalidate_ack_status[PB_P4X4_WORKERS]={};
#pragma HLS ARRAY_PARTITION variable=metadata complete
#pragma HLS ARRAY_PARTITION variable=read_done complete
#pragma HLS ARRAY_PARTITION variable=commit_seen complete
#pragma HLS ARRAY_PARTITION variable=invalidate_ack_seen complete
#pragma HLS ARRAY_PARTITION variable=retired complete
#pragma HLS ARRAY_PARTITION variable=invalidate_ack_status complete
    status=PB_HLS_OK;
    /* Stage one target tile per worker.  The server, not the worker, owns the
     * AXI arrays; worker-local storage receives a streamed tile only. */
    pb_hls_u32 staged=0U,rr=0U;
    while(staged<PB_P4X4_WORKERS) {
        pb_p4x4_target_request request={};bool got=false;pb_hls_u32 client=0U;
        for(pb_hls_u32 probe=0U;probe<PB_P4X4_WORKERS;++probe) {
            const pb_hls_u32 candidate=(rr+probe)&7U;
            if(!read_done[candidate]&&pb_p4x4_read_target_request(candidate,request,
                r0,r1,r2,r3,r4,r5,r6,r7)) {client=candidate;got=true;break;}
        }
        if(!got)continue;rr=(client+1U)&7U;metadata[client]=request;
        const bool valid=request.client==client&&request.target_count>0U&&
            request.target_count<=PB_P4X4_TILE_ROWS&&
            request.target_offset<=PB_P4X4_TARGET_CAP-request.target_count;
        for(pb_hls_u32 k=0U;k<request.target_count;++k) {
#pragma HLS PIPELINE II=1
            pb_p4x4_target_item item={};item.index=request.target_offset+k;
            if(valid){item.row=target_row[item.index];item.value=target_value[item.index];}
            item.last=(k+1U==request.target_count)?1U:0U;
            pb_p4x4_write_target(client,item,t0,t1,t2,t3,t4,t5,t6,t7);
        }
        read_done[client]=true;++staged;
        if(!valid){worker_status[client]=PB_HLS_BAD_SIZE;status=PB_HLS_BAD_SIZE;}
    }

    pb_hls_u32 completed=0U,commit_rr=0U,ack_rr=0U;
    while(completed<PB_P4X4_WORKERS) {
#pragma HLS PIPELINE off
        /* Do not pipeline this control loop.  It contains eight-way stream
         * arbitration plus an AXI commit and forcing II=1 makes Vitis HLS
         * flatten/duplicate the entire control cone.  Individual target
         * payload and worker arithmetic loops remain pipelined. */
        pb_p4x4_panel_invalidate_ack invalidate_ack={};bool got_ack=false;
        for(pb_hls_u32 probe=0U;probe<PB_P4X4_CACHE_BANKS;++probe) {
            const pb_hls_u32 bank=(ack_rr+probe)&3U;
            if(pb_p4x4_read_invalidate_ack(bank,invalidate_ack,a0,a1,a2,a3)) {
                got_ack=true;ack_rr=(bank+1U)&3U;break;
            }
        }
        if(got_ack) {
            if(invalidate_ack.client<PB_P4X4_WORKERS) {
                invalidate_ack_seen[invalidate_ack.client]=true;
                invalidate_ack_status[invalidate_ack.client]=invalidate_ack.status;
            } else status=PB_HLS_BAD_PATTERN;
        }
        /* ACK and commit are logically ordered by the cache responder, but
         * retaining either event removes an unnecessary timing dependency
         * between independent AXIS links.  This also makes the standalone
         * service IP directly testable with pre-seeded stream traffic. */
        bool did_retire=false;
        for(pb_hls_u32 probe=0U;probe<PB_P4X4_WORKERS;++probe) {
            const pb_hls_u32 client=(commit_rr+probe)&7U;
            if(!retired[client]&&commit_seen[client]&&invalidate_ack_seen[client]) {
                pb_p4x4_commit_ack ack={};ack.status=invalidate_ack_status[client];
                pb_p4x4_write_commit_ack(client,ack,c0,c1,c2,c3,c4,c5,c6,c7);
                if(ack.status!=PB_P4X4_CACHE_OK)status=PB_HLS_BAD_PATTERN;
                retired[client]=true;++completed;
                commit_rr=(client+1U)&7U;did_retire=true;break;
            }
        }
        if(did_retire)continue;
        pb_p4x4_output_item item={};bool got=false;pb_hls_u32 client=0U;
        for(pb_hls_u32 probe=0U;probe<PB_P4X4_WORKERS;++probe) {
            const pb_hls_u32 candidate=(commit_rr+probe)&7U;
            if(!commit_seen[candidate]&&pb_p4x4_read_output(candidate,item,
                o0,o1,o2,o3,o4,o5,o6,o7)) {client=candidate;got=true;break;}
        }
        if(!got)continue;commit_rr=(client+1U)&7U;
        output_value[item.index]=item.value;worker_status[client]=item.status;
        if(item.status!=PB_HLS_OK)status=item.status;
        if(item.last) {
            commit_seen[client]=true;
            const pb_p4x4_target_request m=metadata[client];
            pb_p4x4_panel_invalidate inv={};inv.client=client;
            inv.matrix_id=m.matrix_id;inv.column=m.column;
            inv.word_base=m.word_base;inv.word_count=m.word_count;
            const pb_hls_u32 bank=pb_p4x4_panel_bank(m.matrix_id,m.column);
            pb_p4x4_write_invalidate(bank,inv,i0,i1,i2,i3);
        }
    }
    pb_p4x4_panel_invalidate stop={};stop.stop=1U;
    i0.write(stop);i1.write(stop);i2.write(stop);i3.write(stop);
}

static void pb_p4x4_collect(
    hls::stream<pb_p4x4_output_item> &o0,hls::stream<pb_p4x4_output_item> &o1,
    hls::stream<pb_p4x4_output_item> &o2,hls::stream<pb_p4x4_output_item> &o3,
    hls::stream<pb_p4x4_output_item> &o4,hls::stream<pb_p4x4_output_item> &o5,
    hls::stream<pb_p4x4_output_item> &o6,hls::stream<pb_p4x4_output_item> &o7,
    pb_hls_f32 output_value[PB_P4X4_TARGET_CAP],
    pb_hls_u32 worker_status[PB_P4X4_WORKERS],pb_hls_u32 &status)
{
#pragma HLS INLINE off
    pb_hls_u32 done[PB_P4X4_WORKERS]={};
#pragma HLS ARRAY_PARTITION variable=done complete
    pb_hls_u32 completed=0U;
    status=PB_HLS_OK;
    while (completed<PB_P4X4_WORKERS) {
        for (pb_hls_u32 client=0U;client<PB_P4X4_WORKERS;++client) {
#pragma HLS PIPELINE II=1
            if (done[client]) continue;
            pb_p4x4_output_item item;
            if (!pb_p4x4_read_output(client,item,o0,o1,o2,o3,o4,o5,o6,o7)) continue;
            output_value[item.index]=item.value;
            worker_status[client]=item.status;
            if (item.status!=PB_HLS_OK) status=item.status;
            if (item.last) { done[client]=1U; ++completed; }
        }
    }
}

extern "C" void pb_hybrid_pool4x4_tiled_shadow(
    const pb_p4x4_tiled_cmd commands[PB_P4X4_WORKERS],
    const pb_hls_u32 target_row[PB_P4X4_TARGET_CAP],
    const pb_hls_f32 target_value[PB_P4X4_TARGET_CAP],
    pb_hls_f32 output_value[PB_P4X4_TARGET_CAP],
    const pb_hls_lword *panel_lane0,const pb_hls_lword *panel_lane1,
    const pb_hls_lword *panel_lane2,const pb_hls_lword *panel_lane3,
    pb_hls_u32 panel_lane_capacity,pb_hls_u32 worker_status[PB_P4X4_WORKERS],
    pb_hls_u32 &cache_requests,pb_hls_u32 &cache_hits,
    pb_hls_u32 &cache_misses,pb_hls_u32 &cache_errors,pb_hls_u32 &status)
{
#pragma HLS INTERFACE m_axi port=commands offset=slave bundle=cmd
#pragma HLS INTERFACE m_axi port=target_row offset=slave bundle=target_row_in
#pragma HLS INTERFACE m_axi port=target_value offset=slave bundle=target_value_in
#pragma HLS INTERFACE m_axi port=output_value offset=slave bundle=target_out
#pragma HLS INTERFACE m_axi port=panel_lane0 depth=PB_P4X4_PANEL_CAPACITY offset=slave bundle=panel0
#pragma HLS INTERFACE m_axi port=panel_lane1 depth=PB_P4X4_PANEL_CAPACITY offset=slave bundle=panel1
#pragma HLS INTERFACE m_axi port=panel_lane2 depth=PB_P4X4_PANEL_CAPACITY offset=slave bundle=panel2
#pragma HLS INTERFACE m_axi port=panel_lane3 depth=PB_P4X4_PANEL_CAPACITY offset=slave bundle=panel3
#pragma HLS INTERFACE m_axi port=worker_status offset=slave bundle=event
#pragma HLS INTERFACE s_axilite port=panel_lane_capacity bundle=control
#pragma HLS INTERFACE s_axilite port=cache_requests bundle=control
#pragma HLS INTERFACE s_axilite port=cache_hits bundle=control
#pragma HLS INTERFACE s_axilite port=cache_misses bundle=control
#pragma HLS INTERFACE s_axilite port=cache_errors bundle=control
#pragma HLS INTERFACE s_axilite port=status bundle=control
#pragma HLS INTERFACE s_axilite port=return bundle=control
#ifndef __SYNTHESIS__
    /* Vitis HLS C simulation invokes DATAFLOW functions sequentially.  The
     * synthesizable branch below has cyclic request/response streams, so a
     * direct numerical equivalent is used in CSim.  RTL co-simulation still
     * exercises the actual eight processes and cache service. */
    cache_requests=PB_P4X4_WORKERS;
    cache_hits=0U;
    cache_misses=0U;
    cache_errors=0U;
    status=PB_HLS_OK;
    pb_hls_u32 tag_matrix[PB_P4X4_CACHE_SLOTS]={};
    pb_hls_u32 tag_column[PB_P4X4_CACHE_SLOTS]={};
    pb_hls_u32 tag_base[PB_P4X4_CACHE_SLOTS]={};
    pb_hls_u32 tag_count[PB_P4X4_CACHE_SLOTS]={};
    pb_hls_u32 tag_valid[PB_P4X4_CACHE_SLOTS]={};
    pb_hls_u32 replace=0U;
    for (pb_hls_u32 client=0U;client<PB_P4X4_WORKERS;++client) {
        const pb_p4x4_tiled_cmd cmd=commands[client];
        pb_hls_u32 local_status=PB_HLS_OK;
        const pb_hls_u32 expected_role=client<4U?PB_P4X4_ROLE_LU:PB_P4X4_ROLE_SSSSM;
        if (cmd.role!=expected_role || cmd.row_count==0U ||
            cmd.row_count>PB_P4X4_TILE_ROWS || cmd.target_count==0U ||
            cmd.target_count>PB_P4X4_TILE_ROWS ||
            cmd.target_offset>PB_P4X4_TARGET_CAP-cmd.target_count ||
            cmd.word_count==0U || cmd.entry_count==0U ||
            cmd.entry_count>cmd.word_count*4U ||
            cmd.entry_count+3U<cmd.word_count*4U ||
            cmd.lane_offset>panel_lane_capacity ||
            cmd.word_base>panel_lane_capacity-cmd.lane_offset ||
            cmd.word_count>panel_lane_capacity-cmd.lane_offset-cmd.word_base) {
            local_status=PB_HLS_BAD_SIZE;
            ++cache_errors;
        }
        bool hit=false;
        for (pb_hls_u32 s=0U;s<PB_P4X4_CACHE_SLOTS;++s)
            hit=hit||(tag_valid[s]&&tag_matrix[s]==cmd.matrix_id&&
                tag_column[s]==cmd.column&&tag_base[s]==cmd.word_base&&
                tag_count[s]==cmd.word_count);
        if (hit) ++cache_hits;
        else {
            ++cache_misses;
            tag_valid[replace]=1U;
            tag_matrix[replace]=cmd.matrix_id;
            tag_column[replace]=cmd.column;
            tag_base[replace]=cmd.word_base;
            tag_count[replace]=cmd.word_count;
            replace=(replace+1U)%PB_P4X4_CACHE_SLOTS;
        }
        for (pb_hls_u32 i=0U;i<cmd.target_count;++i) {
            const pb_hls_u32 index=cmd.target_offset+i;
            const pb_hls_u32 row=target_row[index];
            pb_hls_f32 value=target_value[index];
            if (row<cmd.row_base || row>=cmd.row_base+cmd.row_count) {
                local_status=PB_HLS_BAD_PATTERN;
            } else {
                for (pb_hls_u32 scalar=0U;scalar<cmd.entry_count;++scalar) {
#ifndef PB_P4X4_PROTOCOL_ONLY
                    const pb_hls_u32 word=cmd.lane_offset+cmd.word_base+(scalar>>2U);
                    pb_hls_lword packed=scalar%4U==0U?panel_lane0[word]:
                        scalar%4U==1U?panel_lane1[word]:
                        scalar%4U==2U?panel_lane2[word]:panel_lane3[word];
                    if (pb_p4x4_row(packed)==row)
                        value+=pb_p4x4_value(packed)*cmd.alpha;
#else
                    (void)scalar;
#endif
                }
            }
            output_value[index]=value;
        }
        worker_status[client]=local_status;
        if (local_status!=PB_HLS_OK) status=local_status;
    }
    return;
#else
#pragma HLS DATAFLOW
    hls::stream<pb_p4x4_tiled_cmd> c0,c1,c2,c3,c4,c5,c6,c7;
    hls::stream<pb_p4x4_target_request> q0,q1,q2,q3,q4,q5,q6,q7;
    hls::stream<pb_p4x4_target_item> t0,t1,t2,t3,t4,t5,t6,t7;
    hls::stream<pb_p4x4_panel_request> r0,r1,r2,r3,r4,r5,r6,r7;
    hls::stream<pb_p4x4_panel_word> p0,p1,p2,p3,p4,p5,p6,p7;
    hls::stream<pb_p4x4_output_item> o0,o1,o2,o3,o4,o5,o6,o7;
    hls::stream<pb_p4x4_commit_ack> k0,k1,k2,k3,k4,k5,k6,k7;
    hls::stream<pb_p4x4_panel_invalidate> i0,i1,i2,i3;
    hls::stream<pb_p4x4_panel_invalidate_ack> a0,a1,a2,a3;
#pragma HLS STREAM variable=c0 depth=2
#pragma HLS STREAM variable=c1 depth=2
#pragma HLS STREAM variable=c2 depth=2
#pragma HLS STREAM variable=c3 depth=2
#pragma HLS STREAM variable=c4 depth=2
#pragma HLS STREAM variable=c5 depth=2
#pragma HLS STREAM variable=c6 depth=2
#pragma HLS STREAM variable=c7 depth=2
#pragma HLS STREAM variable=q0 depth=3
#pragma HLS STREAM variable=q1 depth=3
#pragma HLS STREAM variable=q2 depth=3
#pragma HLS STREAM variable=q3 depth=3
#pragma HLS STREAM variable=q4 depth=3
#pragma HLS STREAM variable=q5 depth=3
#pragma HLS STREAM variable=q6 depth=3
#pragma HLS STREAM variable=q7 depth=3
#pragma HLS STREAM variable=t0 depth=8
#pragma HLS STREAM variable=t1 depth=8
#pragma HLS STREAM variable=t2 depth=8
#pragma HLS STREAM variable=t3 depth=8
#pragma HLS STREAM variable=t4 depth=8
#pragma HLS STREAM variable=t5 depth=8
#pragma HLS STREAM variable=t6 depth=8
#pragma HLS STREAM variable=t7 depth=8
#pragma HLS STREAM variable=r0 depth=2
#pragma HLS STREAM variable=r1 depth=2
#pragma HLS STREAM variable=r2 depth=2
#pragma HLS STREAM variable=r3 depth=2
#pragma HLS STREAM variable=r4 depth=2
#pragma HLS STREAM variable=r5 depth=2
#pragma HLS STREAM variable=r6 depth=2
#pragma HLS STREAM variable=r7 depth=2
#pragma HLS STREAM variable=p0 depth=2
#pragma HLS STREAM variable=p1 depth=2
#pragma HLS STREAM variable=p2 depth=2
#pragma HLS STREAM variable=p3 depth=2
#pragma HLS STREAM variable=p4 depth=2
#pragma HLS STREAM variable=p5 depth=2
#pragma HLS STREAM variable=p6 depth=2
#pragma HLS STREAM variable=p7 depth=2
#pragma HLS BIND_STORAGE variable=p0 type=FIFO impl=SRL
#pragma HLS BIND_STORAGE variable=p1 type=FIFO impl=SRL
#pragma HLS BIND_STORAGE variable=p2 type=FIFO impl=SRL
#pragma HLS BIND_STORAGE variable=p3 type=FIFO impl=SRL
#pragma HLS BIND_STORAGE variable=p4 type=FIFO impl=SRL
#pragma HLS BIND_STORAGE variable=p5 type=FIFO impl=SRL
#pragma HLS BIND_STORAGE variable=p6 type=FIFO impl=SRL
#pragma HLS BIND_STORAGE variable=p7 type=FIFO impl=SRL
#pragma HLS STREAM variable=o0 depth=8
#pragma HLS STREAM variable=o1 depth=8
#pragma HLS STREAM variable=o2 depth=8
#pragma HLS STREAM variable=o3 depth=8
#pragma HLS STREAM variable=o4 depth=8
#pragma HLS STREAM variable=o5 depth=8
#pragma HLS STREAM variable=o6 depth=8
#pragma HLS STREAM variable=o7 depth=8
#pragma HLS STREAM variable=k0 depth=2
#pragma HLS STREAM variable=k1 depth=2
#pragma HLS STREAM variable=k2 depth=2
#pragma HLS STREAM variable=k3 depth=2
#pragma HLS STREAM variable=k4 depth=2
#pragma HLS STREAM variable=k5 depth=2
#pragma HLS STREAM variable=k6 depth=2
#pragma HLS STREAM variable=k7 depth=2
#pragma HLS STREAM variable=i0 depth=4
#pragma HLS STREAM variable=i1 depth=4
#pragma HLS STREAM variable=i2 depth=4
#pragma HLS STREAM variable=i3 depth=4
#pragma HLS STREAM variable=a0 depth=4
#pragma HLS STREAM variable=a1 depth=4
#pragma HLS STREAM variable=a2 depth=4
#pragma HLS STREAM variable=a3 depth=4

    pb_p4x4_feed_commands(commands,c0,c1,c2,c3,c4,c5,c6,c7);
    pb_p4x4_tiled_worker(0U,c0,q0,t0,r0,p0,o0,k0);
    pb_p4x4_tiled_worker(1U,c1,q1,t1,r1,p1,o1,k1);
    pb_p4x4_tiled_worker(2U,c2,q2,t2,r2,p2,o2,k2);
    pb_p4x4_tiled_worker(3U,c3,q3,t3,r3,p3,o3,k3);
    pb_p4x4_tiled_worker(4U,c4,q4,t4,r4,p4,o4,k4);
    pb_p4x4_tiled_worker(5U,c5,q5,t5,r5,p5,o5,k5);
    pb_p4x4_tiled_worker(6U,c6,q6,t6,r6,p6,o6,k6);
    pb_p4x4_tiled_worker(7U,c7,q7,t7,r7,p7,o7,k7);
    pb_p4x4_panel_cache_service(r0,r1,r2,r3,r4,r5,r6,r7,p0,p1,p2,p3,p4,p5,p6,p7,
        i0,i1,i2,i3,a0,a1,a2,a3,
        panel_lane0,panel_lane1,panel_lane2,panel_lane3,panel_lane_capacity,
        cache_requests,cache_hits,cache_misses,cache_errors);
    pb_p4x4_target_server_ip(target_row,target_value,output_value,
        q0,q1,q2,q3,q4,q5,q6,q7,t0,t1,t2,t3,t4,t5,t6,t7,
        o0,o1,o2,o3,o4,o5,o6,o7,k0,k1,k2,k3,k4,k5,k6,k7,
        i0,i1,i2,i3,a0,a1,a2,a3,worker_status,status);
#endif
}

extern "C" void pb_p4x4_worker_ip(
    pb_hls_u32 client,
    hls::stream<pb_p4x4_tiled_cmd> &command_fifo,
    hls::stream<pb_p4x4_target_request> &target_request_fifo,
    hls::stream<pb_p4x4_target_item> &target_fifo,
    hls::stream<pb_p4x4_panel_request> &panel_request_fifo,
    hls::stream<pb_p4x4_panel_word> &panel_fifo,
    hls::stream<pb_p4x4_output_item> &output_fifo,
    hls::stream<pb_p4x4_commit_ack> &commit_ack_fifo)
{
#pragma HLS INTERFACE s_axilite port=client bundle=control
#pragma HLS INTERFACE axis port=command_fifo
#pragma HLS INTERFACE axis port=target_request_fifo
#pragma HLS INTERFACE axis port=target_fifo
#pragma HLS INTERFACE axis port=panel_request_fifo
#pragma HLS INTERFACE axis port=panel_fifo
#pragma HLS INTERFACE axis port=output_fifo
#pragma HLS INTERFACE axis port=commit_ack_fifo
#pragma HLS INTERFACE s_axilite port=return bundle=control
    pb_p4x4_tiled_worker(client,command_fifo,target_request_fifo,target_fifo,
        panel_request_fifo,panel_fifo,output_fifo,commit_ack_fifo);
}

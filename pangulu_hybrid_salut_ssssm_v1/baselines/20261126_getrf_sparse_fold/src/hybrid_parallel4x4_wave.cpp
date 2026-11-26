#include "hybrid_parallel4x4_wave.h"
#include "hybrid_worker_pool.h"
#include <hls_stream.h>

struct pb_parallel4x4_done {
    pb_hls_u32 pe;
    pb_hls_u32 status;
    pb_hls_u64 work;
};

static bool pb_par4_range_ok(pb_hls_u32 offset, pb_hls_u32 length,
                             pb_hls_u32 capacity)
{
#pragma HLS INLINE
    return offset <= capacity && length <= capacity-offset;
}

static bool pb_par4_desc_ok(const pb_global_matrix_desc &d)
{
#pragma HLS INLINE
    return d.rows != 0U && d.cols != 0U &&
           d.ptr_length >= d.cols+1U &&
           d.pack_ptr_length >= d.cols+1U &&
           d.lane_length >= d.packed_words &&
           pb_par4_range_ok(d.ptr_offset,d.ptr_length,PB_PAR4_PTR_POOL_CAP) &&
           pb_par4_range_ok(d.pack_ptr_offset,d.pack_ptr_length,
                            PB_PAR4_PACK_POOL_CAP) &&
           pb_par4_range_ok(d.lane_offset,d.lane_length,
                            PB_PAR4_LANE_POOL_CAP);
}

static pb_hls_u64 pb_par4_work(const pb_global_worker_cmd &c)
{
#pragma HLS INLINE
    const pb_hls_u64 m=c.a_rows,n=c.a_cols,k=c.shared_dim;
    if(c.kind==PB_LU_SHARED_GETRF)return m*m*m+1U;
    if(c.kind==PB_LU_SHARED_GESSM||c.kind==PB_LU_SHARED_TSTRF)
        return m*n*k+1U;
    return 2U*m*n*k+1U;
}

static pb_hls_u32 pb_par4_output0(const pb_parallel4x4_wave_cmd &c)
{
#pragma HLS INLINE
    return c.task.kind==PB_LU_SHARED_GETRF?c.task.l_matrix:c.task.a_matrix;
}

static pb_hls_u32 pb_par4_output1(const pb_parallel4x4_wave_cmd &c)
{
#pragma HLS INLINE
    return c.task.kind==PB_LU_SHARED_GETRF?c.task.u_matrix:0xffffffffU;
}

/* A wave is legal only when the tasks are pairwise independent.  Read/read
 * sharing is permitted.  Any output that aliases another task's A/L/U input
 * or output is rejected, so independent AXI masters can never race. */
static bool pb_par4_wave_independent(
    const pb_parallel4x4_wave_cmd c[PB_PAR4_WORKERS])
{
    for(pb_hls_u32 i=0U;i<PB_PAR4_WORKERS;++i){
        if(!c[i].active)continue;
        const pb_hls_u32 oi0=pb_par4_output0(c[i]);
        const pb_hls_u32 oi1=pb_par4_output1(c[i]);
        for(pb_hls_u32 j=0U;j<PB_PAR4_WORKERS;++j){
            if(i==j||!c[j].active)continue;
            const pb_hls_u32 ins[3]={c[j].task.a_matrix,c[j].task.l_matrix,
                                     c[j].task.u_matrix};
#pragma HLS ARRAY_PARTITION variable=ins complete
            for(pb_hls_u32 k=0U;k<3U;++k){
#pragma HLS UNROLL
                if(oi0==ins[k]||(oi1!=0xffffffffU&&oi1==ins[k]))return false;
            }
        }
    }
    return true;
}

static void pb_par4_source(
    const pb_parallel4x4_wave_cmd commands[PB_PAR4_WORKERS],
    hls::stream<pb_parallel4x4_wave_cmd> &q0,
    hls::stream<pb_parallel4x4_wave_cmd> &q1,
    hls::stream<pb_parallel4x4_wave_cmd> &q2,
    hls::stream<pb_parallel4x4_wave_cmd> &q3,
    hls::stream<pb_parallel4x4_wave_cmd> &q4,
    hls::stream<pb_parallel4x4_wave_cmd> &q5,
    hls::stream<pb_parallel4x4_wave_cmd> &q6,
    hls::stream<pb_parallel4x4_wave_cmd> &q7,
    hls::stream<pb_hls_u32> &wave_valid)
{
#pragma HLS INLINE off
    pb_parallel4x4_wave_cmd c[PB_PAR4_WORKERS];
#pragma HLS ARRAY_PARTITION variable=c complete
    for(pb_hls_u32 i=0U;i<PB_PAR4_WORKERS;++i){
#pragma HLS UNROLL
        c[i]=commands[i];
    }
    pb_hls_u32 active_mask=0U;
    for(pb_hls_u32 i=0U;i<PB_PAR4_WORKERS;++i){
#pragma HLS UNROLL
        if(c[i].active)active_mask|=1U<<i;
    }
    const bool valid=active_mask!=0U&&pb_par4_wave_independent(c);
    /* bit 8 is the validation flag; bits 7:0 are the occupied workers. */
    wave_valid.write(active_mask|(valid?0x100U:0U));
    if(!valid){
        for(pb_hls_u32 i=0U;i<PB_PAR4_WORKERS;++i){
#pragma HLS UNROLL
            c[i].task.pe_id=0xffffffffU;
        }
    }
    q0.write(c[0]);q1.write(c[1]);q2.write(c[2]);q3.write(c[3]);
    q4.write(c[4]);q5.write(c[5]);q6.write(c[6]);q7.write(c[7]);
}

template<int PE>
static void pb_par4_worker(
    hls::stream<pb_parallel4x4_wave_cmd> &in,
    hls::stream<pb_parallel4x4_done> &out,
    const pb_hls_u32 *ptr, const pb_hls_u32 *pack,
    pb_hls_lword *lane0, pb_hls_lword *lane1,
    pb_hls_lword *lane2, pb_hls_lword *lane3)
{
#pragma HLS INLINE off
    const pb_parallel4x4_wave_cmd c=in.read();
    pb_hls_u32 s=PB_HLS_OK;
    const bool lu=PE<(int)PB_PAR4_LU_WORKERS;
    const bool kind_ok=lu?(c.task.kind<=PB_LU_SHARED_TSTRF):
                          (c.task.kind==PB_LU_SHARED_SSSSM);
    if(!c.active){
        s=PB_HLS_OK;
    }else if(c.task.pe_id!=(pb_hls_u32)PE||!kind_ok||
       !pb_par4_desc_ok(c.a_desc)||!pb_par4_desc_ok(c.l_desc)||
       !pb_par4_desc_ok(c.u_desc)){
        s=PB_HLS_BAD_SIZE;
    }else{
        pb_hybrid_worker_dispatch(
            PE,c.task.kind,
            ptr+c.a_desc.ptr_offset,pack+c.a_desc.pack_ptr_offset,
            lane0+c.a_desc.lane_offset,lane1+c.a_desc.lane_offset,
            lane2+c.a_desc.lane_offset,lane3+c.a_desc.lane_offset,
            ptr+c.l_desc.ptr_offset,pack+c.l_desc.pack_ptr_offset,
            lane0+c.l_desc.lane_offset,lane1+c.l_desc.lane_offset,
            lane2+c.l_desc.lane_offset,lane3+c.l_desc.lane_offset,
            ptr+c.u_desc.ptr_offset,pack+c.u_desc.pack_ptr_offset,
            lane0+c.u_desc.lane_offset,lane1+c.u_desc.lane_offset,
            lane2+c.u_desc.lane_offset,lane3+c.u_desc.lane_offset,
            c.task.a_rows,c.task.a_cols,c.task.shared_dim,
            c.task.pivot_eps,s);
    }
    pb_parallel4x4_done d={};d.pe=PE;d.status=s;
    d.work=c.active&&s==PB_HLS_OK?pb_par4_work(c.task):0U;
    out.write(d);
}

static bool pb_par4_read_done(pb_hls_u32 pe,pb_parallel4x4_done &d,
    hls::stream<pb_parallel4x4_done> &d0,
    hls::stream<pb_parallel4x4_done> &d1,
    hls::stream<pb_parallel4x4_done> &d2,
    hls::stream<pb_parallel4x4_done> &d3,
    hls::stream<pb_parallel4x4_done> &d4,
    hls::stream<pb_parallel4x4_done> &d5,
    hls::stream<pb_parallel4x4_done> &d6,
    hls::stream<pb_parallel4x4_done> &d7)
{
#pragma HLS INLINE
    if(pe==0U)return d0.read_nb(d);if(pe==1U)return d1.read_nb(d);
    if(pe==2U)return d2.read_nb(d);if(pe==3U)return d3.read_nb(d);
    if(pe==4U)return d4.read_nb(d);if(pe==5U)return d5.read_nb(d);
    if(pe==6U)return d6.read_nb(d);return d7.read_nb(d);
}

static void pb_par4_collect(
    hls::stream<pb_parallel4x4_done> &d0,
    hls::stream<pb_parallel4x4_done> &d1,
    hls::stream<pb_parallel4x4_done> &d2,
    hls::stream<pb_parallel4x4_done> &d3,
    hls::stream<pb_parallel4x4_done> &d4,
    hls::stream<pb_parallel4x4_done> &d5,
    hls::stream<pb_parallel4x4_done> &d6,
    hls::stream<pb_parallel4x4_done> &d7,
    hls::stream<pb_hls_u32> &wave_valid,
    pb_hls_u32 worker_status[PB_PAR4_WORKERS],
    pb_hls_u64 worker_work[PB_PAR4_WORKERS],
    pb_hls_u32 &done_mask,pb_hls_u32 &max_inflight,pb_hls_u32 &status)
{
#pragma HLS INLINE off
    const pb_hls_u32 meta=wave_valid.read();
    const pb_hls_u32 active_mask=meta&0xffU;
    const bool valid=(meta&0x100U)!=0U;
    pb_hls_u32 seen=0U;status=valid?PB_HLS_OK:PB_HLS_BAD_PATTERN;
    while(seen!=0xffU){
        for(pb_hls_u32 pe=0U;pe<PB_PAR4_WORKERS;++pe){
#pragma HLS PIPELINE II=1
            if(seen&(1U<<pe))continue;
            pb_parallel4x4_done d;
            if(!pb_par4_read_done(pe,d,d0,d1,d2,d3,d4,d5,d6,d7))continue;
            worker_status[pe]=d.status;worker_work[pe]=d.work;
            seen|=1U<<pe;
            if(d.pe!=pe||((active_mask&(1U<<pe))&&d.status!=PB_HLS_OK))
                status=PB_HLS_BAD_PATTERN;
        }
    }
    done_mask=active_mask;
    pb_hls_u32 occupied=0U;
    for(pb_hls_u32 pe=0U;pe<PB_PAR4_WORKERS;++pe){
#pragma HLS UNROLL
        if(active_mask&(1U<<pe))++occupied;
    }
    /* Every occupied command is emitted before any completion is required. */
    max_inflight=occupied;
}

#define PB_PAR4_PORT_DECL(ID) \
    const pb_hls_u32 *w##ID##_ptr, const pb_hls_u32 *w##ID##_pack, \
    pb_hls_lword *w##ID##_lane0, pb_hls_lword *w##ID##_lane1, \
    pb_hls_lword *w##ID##_lane2, pb_hls_lword *w##ID##_lane3

extern "C" void pb_hybrid_parallel4x4_wave(
    const pb_parallel4x4_wave_cmd commands[PB_PAR4_WORKERS],
    PB_PAR4_PORT_DECL(0), PB_PAR4_PORT_DECL(1),
    PB_PAR4_PORT_DECL(2), PB_PAR4_PORT_DECL(3),
    PB_PAR4_PORT_DECL(4), PB_PAR4_PORT_DECL(5),
    PB_PAR4_PORT_DECL(6), PB_PAR4_PORT_DECL(7),
    pb_hls_u32 worker_status[PB_PAR4_WORKERS],
    pb_hls_u64 worker_work[PB_PAR4_WORKERS],
    pb_hls_u32 &done_mask,pb_hls_u32 &max_inflight,pb_hls_u32 &status)
{
#pragma HLS INTERFACE m_axi port=commands offset=slave bundle=cmd depth=8
#pragma HLS INTERFACE m_axi port=worker_status offset=slave bundle=event depth=8
#pragma HLS INTERFACE m_axi port=worker_work offset=slave bundle=event depth=8
#pragma HLS INTERFACE m_axi port=w0_ptr offset=slave bundle=w0 depth=PB_PAR4_PTR_POOL_CAP
#pragma HLS INTERFACE m_axi port=w0_pack offset=slave bundle=w0 depth=PB_PAR4_PACK_POOL_CAP
#pragma HLS INTERFACE m_axi port=w0_lane0 offset=slave bundle=w0 depth=PB_PAR4_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=w0_lane1 offset=slave bundle=w0 depth=PB_PAR4_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=w0_lane2 offset=slave bundle=w0 depth=PB_PAR4_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=w0_lane3 offset=slave bundle=w0 depth=PB_PAR4_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=w1_ptr offset=slave bundle=w1 depth=PB_PAR4_PTR_POOL_CAP
#pragma HLS INTERFACE m_axi port=w1_pack offset=slave bundle=w1 depth=PB_PAR4_PACK_POOL_CAP
#pragma HLS INTERFACE m_axi port=w1_lane0 offset=slave bundle=w1 depth=PB_PAR4_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=w1_lane1 offset=slave bundle=w1 depth=PB_PAR4_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=w1_lane2 offset=slave bundle=w1 depth=PB_PAR4_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=w1_lane3 offset=slave bundle=w1 depth=PB_PAR4_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=w2_ptr offset=slave bundle=w2 depth=PB_PAR4_PTR_POOL_CAP
#pragma HLS INTERFACE m_axi port=w2_pack offset=slave bundle=w2 depth=PB_PAR4_PACK_POOL_CAP
#pragma HLS INTERFACE m_axi port=w2_lane0 offset=slave bundle=w2 depth=PB_PAR4_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=w2_lane1 offset=slave bundle=w2 depth=PB_PAR4_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=w2_lane2 offset=slave bundle=w2 depth=PB_PAR4_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=w2_lane3 offset=slave bundle=w2 depth=PB_PAR4_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=w3_ptr offset=slave bundle=w3 depth=PB_PAR4_PTR_POOL_CAP
#pragma HLS INTERFACE m_axi port=w3_pack offset=slave bundle=w3 depth=PB_PAR4_PACK_POOL_CAP
#pragma HLS INTERFACE m_axi port=w3_lane0 offset=slave bundle=w3 depth=PB_PAR4_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=w3_lane1 offset=slave bundle=w3 depth=PB_PAR4_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=w3_lane2 offset=slave bundle=w3 depth=PB_PAR4_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=w3_lane3 offset=slave bundle=w3 depth=PB_PAR4_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=w4_ptr offset=slave bundle=w4 depth=PB_PAR4_PTR_POOL_CAP
#pragma HLS INTERFACE m_axi port=w4_pack offset=slave bundle=w4 depth=PB_PAR4_PACK_POOL_CAP
#pragma HLS INTERFACE m_axi port=w4_lane0 offset=slave bundle=w4 depth=PB_PAR4_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=w4_lane1 offset=slave bundle=w4 depth=PB_PAR4_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=w4_lane2 offset=slave bundle=w4 depth=PB_PAR4_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=w4_lane3 offset=slave bundle=w4 depth=PB_PAR4_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=w5_ptr offset=slave bundle=w5 depth=PB_PAR4_PTR_POOL_CAP
#pragma HLS INTERFACE m_axi port=w5_pack offset=slave bundle=w5 depth=PB_PAR4_PACK_POOL_CAP
#pragma HLS INTERFACE m_axi port=w5_lane0 offset=slave bundle=w5 depth=PB_PAR4_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=w5_lane1 offset=slave bundle=w5 depth=PB_PAR4_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=w5_lane2 offset=slave bundle=w5 depth=PB_PAR4_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=w5_lane3 offset=slave bundle=w5 depth=PB_PAR4_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=w6_ptr offset=slave bundle=w6 depth=PB_PAR4_PTR_POOL_CAP
#pragma HLS INTERFACE m_axi port=w6_pack offset=slave bundle=w6 depth=PB_PAR4_PACK_POOL_CAP
#pragma HLS INTERFACE m_axi port=w6_lane0 offset=slave bundle=w6 depth=PB_PAR4_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=w6_lane1 offset=slave bundle=w6 depth=PB_PAR4_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=w6_lane2 offset=slave bundle=w6 depth=PB_PAR4_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=w6_lane3 offset=slave bundle=w6 depth=PB_PAR4_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=w7_ptr offset=slave bundle=w7 depth=PB_PAR4_PTR_POOL_CAP
#pragma HLS INTERFACE m_axi port=w7_pack offset=slave bundle=w7 depth=PB_PAR4_PACK_POOL_CAP
#pragma HLS INTERFACE m_axi port=w7_lane0 offset=slave bundle=w7 depth=PB_PAR4_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=w7_lane1 offset=slave bundle=w7 depth=PB_PAR4_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=w7_lane2 offset=slave bundle=w7 depth=PB_PAR4_LANE_POOL_CAP
#pragma HLS INTERFACE m_axi port=w7_lane3 offset=slave bundle=w7 depth=PB_PAR4_LANE_POOL_CAP
#pragma HLS INTERFACE s_axilite port=return bundle=control
    hls::stream<pb_parallel4x4_wave_cmd> q0,q1,q2,q3,q4,q5,q6,q7;
    hls::stream<pb_parallel4x4_done> d0,d1,d2,d3,d4,d5,d6,d7;
    hls::stream<pb_hls_u32> wave_valid;
#pragma HLS STREAM variable=q0 depth=2
#pragma HLS STREAM variable=q1 depth=2
#pragma HLS STREAM variable=q2 depth=2
#pragma HLS STREAM variable=q3 depth=2
#pragma HLS STREAM variable=q4 depth=2
#pragma HLS STREAM variable=q5 depth=2
#pragma HLS STREAM variable=q6 depth=2
#pragma HLS STREAM variable=q7 depth=2
#pragma HLS STREAM variable=d0 depth=2
#pragma HLS STREAM variable=d1 depth=2
#pragma HLS STREAM variable=d2 depth=2
#pragma HLS STREAM variable=d3 depth=2
#pragma HLS STREAM variable=d4 depth=2
#pragma HLS STREAM variable=d5 depth=2
#pragma HLS STREAM variable=d6 depth=2
#pragma HLS STREAM variable=d7 depth=2
#pragma HLS STREAM variable=wave_valid depth=3
#pragma HLS DATAFLOW
    pb_par4_source(commands,q0,q1,q2,q3,q4,q5,q6,q7,wave_valid);
    pb_par4_worker<0>(q0,d0,w0_ptr,w0_pack,w0_lane0,w0_lane1,w0_lane2,w0_lane3);
    pb_par4_worker<1>(q1,d1,w1_ptr,w1_pack,w1_lane0,w1_lane1,w1_lane2,w1_lane3);
    pb_par4_worker<2>(q2,d2,w2_ptr,w2_pack,w2_lane0,w2_lane1,w2_lane2,w2_lane3);
    pb_par4_worker<3>(q3,d3,w3_ptr,w3_pack,w3_lane0,w3_lane1,w3_lane2,w3_lane3);
    pb_par4_worker<4>(q4,d4,w4_ptr,w4_pack,w4_lane0,w4_lane1,w4_lane2,w4_lane3);
    pb_par4_worker<5>(q5,d5,w5_ptr,w5_pack,w5_lane0,w5_lane1,w5_lane2,w5_lane3);
    pb_par4_worker<6>(q6,d6,w6_ptr,w6_pack,w6_lane0,w6_lane1,w6_lane2,w6_lane3);
    pb_par4_worker<7>(q7,d7,w7_ptr,w7_pack,w7_lane0,w7_lane1,w7_lane2,w7_lane3);
    pb_par4_collect(d0,d1,d2,d3,d4,d5,d6,d7,wave_valid,worker_status,worker_work,
                    done_mask,max_inflight,status);
}

#undef PB_PAR4_PORT_DECL

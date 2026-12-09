// DDR tile layout: dense bank stripes, or 65 CSC column pointers (padded to
// 9 bus beats) followed by sorted {FP32,row} pairs, four per beat.
#include <ap_int.h>
#include <hls_stream.h>
using Beat = ap_uint<256>;
using Word = ap_uint<32>;

#include "stream_commit.hpp"
#include "full_csc.hpp"

static void dense_read(const Beat *mem, hls::stream<Beat>& tile) {
    for(int i=0;i<512;++i) {
#pragma HLS PIPELINE II=1
        tile.write(mem[i]);
    }
}

static void dense_write(Beat *mem, hls::stream<Beat>& tile) {
    for(int i=0;i<512;++i) {
#pragma HLS PIPELINE II=1
        mem[i]=tile.read();
    }
}

static void write_entries(Beat *mem, const Beat packed[1024], unsigned n) {
    for(unsigned i=0;i<n;++i) {
#pragma HLS PIPELINE II=1
        mem[9+i]=packed[i];
    }
}

// One command per phase, serialized by the task controller. mode 0/1 loads
// dense/CSC. Mode 2/3 commits dense/CSC. A CSC commit consumes the pattern
// saved by the preceding CSC load. Reserve 1033 output beats for worst-case fill.
extern "C" unsigned tile_io(unsigned mode, const Beat *src, Beat *dst,
                             hls::stream<Beat>& to_pe, hls::stream<Beat>& from_pe,
                             hls::stream<ap_uint<64> >& additions, unsigned &nfill) {
#pragma HLS INTERFACE m_axi port=src offset=direct bundle=ddr depth=1033 max_read_burst_length=16
#pragma HLS INTERFACE m_axi port=dst offset=direct bundle=ddr depth=1033 max_write_burst_length=16
#pragma HLS INTERFACE ap_fifo port=to_pe
#pragma HLS INTERFACE ap_fifo port=from_pe
#pragma HLS INTERFACE ap_fifo port=additions
    // One adapter per active PE. A successful CSC load owns the pattern
    // until its matching commit; the scheduler holds the task through ACK.
    static ap_uint<64> present[64];
    static bool pattern_ready=false;
    nfill=0;
    if(mode==0) { pattern_ready=false; dense_read(src,to_pe); return 0; }
    if(mode==2) { pattern_ready=false; dense_write(dst,from_pe); return 0; }
    static Beat ptrs[9];
    unsigned ends[65];
    Word values[8][512];
#pragma HLS ARRAY_PARTITION variable=values complete dim=1
    static Beat packed[1024];
    // Modes 4/5 are paired by the controller for a validated canonical CSC
    // image. Buffer all input before writing so a failed read cannot commit.
    static unsigned copy_beats;
    if(mode==4) {
        pattern_ready=false;
        for(int i=0;i<9;++i) ptrs[i]=src[i];
        unsigned nnz=ptrs[8].range(31,0);
        if(nnz>4096) return 1;
        copy_beats=(nnz+3)/4;
        for(unsigned i=0;i<copy_beats;++i) {
#pragma HLS PIPELINE II=1
            packed[i]=src[9+i];
        }
        return 0;
    }
    if(mode==5) {
        for(int i=0;i<9;++i) dst[i]=ptrs[i];
        write_entries(dst,packed,copy_beats);
        return 0;
    }
    if(mode==1 || mode==6) {
        pattern_ready=false;
        for(int i=0;i<9;++i) ptrs[i]=src[i];
        for(int i=0;i<65;++i) ends[i]=ptrs[i/8].range(32*(i%8)+31,32*(i%8));
        if(ends[0]!=0 || ends[64]>4096) return 1;
        for(int i=1;i<=64;++i) if(ends[i]<ends[i-1]) return 1;
        if(mode==6 && ends[64]==4096) {
            bool full=true;
            for(unsigned c=0;c<64;++c) if(ends[c]!=64*c) full=false;
            if(full) {
                for(unsigned c=0;c<64;++c) present[c]=~ap_uint<64>(0);
                if(!full_csc_load(src,to_pe)) return 2;
                pattern_ready=true;
                return 0;
            }
        }
        unsigned beats=(ends[64]+3)/4;
        for(unsigned i=0;i<beats;++i) {
#pragma HLS PIPELINE II=1
            packed[i]=src[9+i];
        }
        for(unsigned c=0;c<64;++c) {
            int prev=-1;
            ap_uint<64> mask=0;
            for(unsigned i=ends[c];i<ends[c+1];++i) {
#pragma HLS PIPELINE II=1
                ap_uint<64> entry=packed[i/4].range((i%4)*64+63,(i%4)*64);
                unsigned row=entry.range(31,0);
                if(row>=64 || int(row)<=prev) return 1;
                prev=row;
                mask[row]=1;
                values[row%8][row/8*64+c]=entry.range(63,32);
            }
            present[c]=mask;
        }
        pattern_ready=true;
        for(int s=0;s<512;++s) {
#pragma HLS PIPELINE II=1
            Beat stripe=0;
            for(int b=0;b<8;++b) {
#pragma HLS UNROLL
                if(present[s%64][s/64*8+b]) stripe.range(b*32+31,b*32)=values[b][s];
            }
            to_pe.write(stripe);
        }
        return 0;
    }
    if((mode!=3 && mode!=7) || !pattern_ready) return 1;
    if(mode==7) {
        bool full=true;
        for(unsigned c=0;c<64;++c) if(present[c]!=~ap_uint<64>(0)) full=false;
        if(full) {
            pattern_ready=false;
            full_csc_commit(dst,from_pe);
            return 0;
        }
    }
    pattern_ready=false;
    commit_stream(dst,present,from_pe,additions,nfill);
    return 0;
}

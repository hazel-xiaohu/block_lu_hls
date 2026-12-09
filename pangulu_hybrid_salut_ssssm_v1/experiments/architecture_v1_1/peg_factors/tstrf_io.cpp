// Fixed-pattern CSC right solve. Both commands use the same private symbol table.
#include <ap_int.h>
#include <hls_stream.h>
using Beat = ap_uint<256>;
using Word = ap_uint<32>;
using Packet = ap_uint<273>; // lane mask, logical stripe address, eight FP32
#include "stream_commit.hpp"

static void request_stripes(unsigned groups, const ap_uint<17> itinerary[512],
                            hls::stream<ap_uint<9> >& fetch,
                            hls::stream<ap_uint<17> >& descriptions) {
    for (unsigned i=0;i<groups;i++) {
#pragma HLS PIPELINE II=1
        ap_uint<17> desc=itinerary[i];
        fetch.write(desc.range(8,0));
        descriptions.write(desc);
    }
}

static void collect(unsigned groups, Beat records[1024],
                    hls::stream<ap_uint<17> >& descriptions, hls::stream<Beat>& from_pe) {
    unsigned entry_index=0;
    Beat word=0;
    for (unsigned i=0;i<groups;i++) {
        ap_uint<17> desc=descriptions.read();
        ap_uint<9> addr=desc.range(8,0);
        ap_uint<8> mask=desc.range(16,9);
        Beat stripe=from_pe.read();
        while (mask) {
#pragma HLS PIPELINE II=1
            unsigned lane=__builtin_ctz(unsigned(mask));
            mask &= mask-1;
            Word val=stripe.range(32*lane+31,32*lane);
            ap_uint<64> entry=(val,Word(8*(unsigned(addr)/64)+lane));
            word.range(64*(entry_index%4)+63,64*(entry_index%4))=entry;
            ++entry_index;
            if (entry_index%4==0) { records[entry_index/4-1]=word; word=0; }
        }
    }
    if (entry_index%4) records[entry_index/4]=word;
}

static void gather(unsigned groups, const ap_uint<17> itinerary[512], Beat records[1024],
                   hls::stream<ap_uint<9> >& fetch, hls::stream<Beat>& from_pe) {
#pragma HLS DATAFLOW
    hls::stream<ap_uint<17> > descriptions;
#pragma HLS STREAM variable=descriptions depth=4
    request_stripes(groups,itinerary,fetch,descriptions);
    collect(groups,records,descriptions,from_pe);
}

extern "C" unsigned tstrf_io(unsigned mode, bool sparse_load, bool sparse_commit,
        const Beat *src, Beat *dst, hls::stream<Packet>& to_pe,
        hls::stream<ap_uint<9> >& fetch, hls::stream<Beat>& from_pe,
        hls::stream<ap_uint<64> >& additions, unsigned &nfill) {
#pragma HLS INTERFACE m_axi port=src offset=direct bundle=ddr depth=1033 max_read_burst_length=16
#pragma HLS INTERFACE m_axi port=dst offset=direct bundle=ddr depth=1033 max_write_burst_length=16
#pragma HLS INTERFACE ap_fifo port=to_pe
#pragma HLS INTERFACE ap_fifo port=fetch
#pragma HLS INTERFACE ap_fifo port=from_pe
#pragma HLS INTERFACE ap_fifo port=additions
    static Beat headers[9], records[1024];
    static ap_uint<64> present[64];
    static ap_uint<17> itinerary[512]; // mask and logical stripe, in CSC record order
    static unsigned groups, nnz;
    static bool valid;
    nfill=0;
    if (mode==6) {
        // The shared decoder supplies the structural rows, including stored zeros.
        // Rebuild the same CSC header and fetch order used by the sparse commit.
        valid=false;
        unsigned entries=0, count=0;
        for (unsigned h=0;h<8;++h) {
            Beat header=0;
            for (unsigned j=0;j<8;++j) {
                unsigned col=h*8+j;
                header.range(32*j+31,32*j)=entries;
                ap_uint<64> mask=from_pe.read().range(63,0);
                present[col]=mask;
                for (unsigned g=0;g<8;++g) {
#pragma HLS PIPELINE II=1
                    ap_uint<8> lanes=mask.range(8*g+7,8*g);
                    if (lanes) {
                        ap_uint<9> addr=g*64+col;
                        if (sparse_commit) itinerary[count++]=(lanes,addr);
                        unsigned population=0;
                        for (unsigned b=0;b<8;++b) {
#pragma HLS UNROLL
                            population+=lanes[b];
                        }
                        entries+=population;
                    }
                }
            }
            headers[h]=header;
        }
        headers[8]=entries;
        nnz=entries;
        groups=count;
        valid=true;
        return 0;
    }
    if (mode==1) {
        valid=false;
        for (unsigned i=0;i<9;i++) headers[i]=src[i];
        nnz=headers[8].range(31,0);
        if (headers[0].range(31,0)!=0 || nnz>4096) return 1;
        for (unsigned i=0;i<(nnz+3)/4;i++) {
#pragma HLS PIPELINE II=1
            records[i]=src[9+i];
        }
        unsigned cursor=0, count=0;
        Beat dense[512];
        for (unsigned col=0;col<64;col++) {
            unsigned end=headers[(col+1)/8].range(32*((col+1)%8)+31,32*((col+1)%8));
            if (end<cursor || end>nnz) return 1;
            if (end==cursor) {
                present[col]=0;
                continue;
            }
            int prev=-1;
            ap_uint<8> mask=0;
            Beat stripe=0;
            ap_uint<64> column_mask=0;
            // The sentinel flushes the final group without reading a padding record.
            for (unsigned i=cursor;i<=end;i++) {
#pragma HLS PIPELINE II=1
                bool eof=i==end;
                ap_uint<64> entry=0;
                if (!eof) entry=records[i/4].range(64*(i%4)+63,64*(i%4));
                unsigned row=entry.range(31,0);
                if (!eof && (row>=64 || int(row)<=prev)) return 1;
                if (mask && (eof || row/8!=unsigned(prev)/8)) {
                    ap_uint<9> addr=(unsigned(prev)/8)*64+col;
                    if (sparse_load) to_pe.write((mask,addr,stripe));
                    else dense[addr]=stripe;
                    if (sparse_commit) itinerary[count++]=(mask,addr);
                    stripe=0;
                    mask=0;
                }
                if (!eof) {
                    mask[row%8]=1;
                    column_mask[row]=1;
                    stripe.range(32*(row%8)+31,32*(row%8))=entry.range(63,32);
                    prev=row;
                }
            }
            present[col]=column_mask;
            cursor=end;
        }
        if (!sparse_load) {
            for (unsigned i=0;i<512;i++) {
#pragma HLS PIPELINE II=1
                ap_uint<8> m=present[i%64].range(8*(i/64)+7,8*(i/64));
                Beat data=m?dense[i]:Beat(0);
                to_pe.write((m,ap_uint<9>(i),data));
            }
        }
        groups=count;
        valid=true;
        return 0;
    }
    if (mode!=3 || !valid) return 1;
    valid=false;
    if (!sparse_commit) {
        commit_stream(dst,present,from_pe,additions,nfill);
        return 0;
    }
    gather(groups,itinerary,records,fetch,from_pe);
    headers[8]=nnz;
    for (unsigned i=0;i<9;i++) dst[i]=headers[i];
    for (unsigned i=0;i<(nnz+3)/4;i++) {
#pragma HLS PIPELINE II=1
        dst[9+i]=records[i];
    }
    return 0;
}

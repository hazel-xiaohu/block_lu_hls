// Consume eight-row stripes in column-major order. The symbolic mask includes
// explicit FP32 zeros. Stage the image so DDR sees contiguous bursts.
#include <ap_int.h>
#include <hls_stream.h>
using Beat=ap_uint<256>;
extern "C" void factor_csc_store(Beat *dst,hls::stream<ap_uint<264> >& stripes) {
#pragma HLS INTERFACE m_axi port=dst offset=direct bundle=ddr depth=1033 max_write_burst_length=16
#pragma HLS INTERFACE ap_fifo port=stripes
    Beat image[1033];
    Beat entries=0, ptrs=0;
    unsigned count=0;
    for(unsigned j=0;j<64;j++) {
        ptrs.range(32*(j%8)+31,32*(j%8))=count;
        if(j%8==7) image[j/8]=ptrs;
        for(unsigned group=0;group<8;group++) {
            ap_uint<264> packet=stripes.read();
            for(unsigned b=0;b<8;b++) {
#pragma HLS PIPELINE II=1
                if(packet[256+b]) {
                    ap_uint<64> pair=(packet.range(32*b+31,32*b),ap_uint<32>(8*group+b));
                    entries.range(64*(count%4)+63,64*(count%4))=pair;
                    if(count%4==3) {image[9+count/4]=entries; entries=0;}
                    ++count;
                }
            }
        }
    }
    image[8]=count;
    if(count%4) image[9+count/4]=entries;
    for(unsigned i=0;i<9+(count+3)/4;i++) {
#pragma HLS PIPELINE II=1
        dst[i]=image[i];
    }
}

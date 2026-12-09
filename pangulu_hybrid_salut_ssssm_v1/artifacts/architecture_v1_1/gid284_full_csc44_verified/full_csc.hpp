// A 64x64 tile with a canonical, structurally full CSC column has the
// implicit row sequence 0..63. Keep the ordinary on-wire {FP32,row} pairs.
using HalfStripe = ap_uint<128>;

static bool full_csc_load(const Beat* src, hls::stream<Beat>& to_pe) {
    HalfStripe lower[512], upper[512];
    bool valid=true;
full_read: for (unsigned i=0;i<1024;++i) {
#pragma HLS PIPELINE II=1
        Beat word=src[9+i];
        HalfStripe values=0;
        for (unsigned lane=0;lane<4;++lane) {
#pragma HLS UNROLL
            Word row=word.range(64*lane+31,64*lane);
            if (row!=4*(i%16)+lane) valid=false;
            values.range(32*lane+31,32*lane)=word.range(64*lane+63,64*lane+32);
        }
        if (i%2) upper[i/2]=values;
        else lower[i/2]=values;
    }
    if (!valid) return false;
full_emit: for (unsigned s=0;s<512;++s) {
#pragma HLS PIPELINE II=1
        unsigned index=(s%64)*8+s/64;
        Beat stripe=(upper[index],lower[index]);
        to_pe.write(stripe);
    }
    return true;
}

static void full_csc_commit(Beat* dst,hls::stream<Beat>& from_pe) {
    Beat stripes[512];
full_capture: for(unsigned s=0;s<512;++s) {
#pragma HLS PIPELINE II=1
        stripes[(s%64)*8+s/64]=from_pe.read();
    }
full_write: for(unsigned i=0;i<1033;++i) {
#pragma HLS PIPELINE II=1
        Beat word=0;
        if(i<9) {
            for(unsigned lane=0;lane<8;++lane) {
#pragma HLS UNROLL
                unsigned col=8*i+lane;
                if(col<=64)word.range(32*lane+31,32*lane)=64*col;
            }
        } else {
            unsigned pair=i-9;
            Beat stripe=stripes[pair/2];
            HalfStripe half=pair%2?HalfStripe(stripe.range(255,128)):HalfStripe(stripe.range(127,0));
            for(unsigned lane=0;lane<4;++lane) {
#pragma HLS UNROLL
                word.range(64*lane+31,64*lane)=4*(pair%16)+lane;
                word.range(64*lane+63,64*lane+32)=half.range(32*lane+31,32*lane);
            }
        }
        dst[i]=word;
    }
}

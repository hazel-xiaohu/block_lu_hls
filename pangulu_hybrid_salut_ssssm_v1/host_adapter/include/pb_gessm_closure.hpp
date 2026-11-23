#pragma once
// Host-side structural certificate, reusable until either CSC structure changes.
// No FP value participates. A successful certificate permits an internal worker
// command, not a change to task kind in the serialized DAG.
#include "pb_csc_kernels.h"
#include <vector>
struct pb_gessm_pattern_view {
    const pb_hls_u32 *ptr, *pack;
    const pb_hls_lword *lane[4];
    unsigned cols, ptr_count, pack_count, words_per_lane;
    unsigned row(unsigned j,unsigned d) const {
        return static_cast<unsigned>(lane[d%4][pack[j]+d/4]);
    }
};
inline bool pb_gessm_layout_valid(const pb_gessm_pattern_view &v,unsigned rows,bool lower){
    if(!v.cols || !rows || !v.ptr || !v.pack || v.cols>=v.ptr_count ||
       v.cols>=v.pack_count || v.ptr[0] || v.pack[0])return false;
    for(unsigned j=0;j<v.cols;j++){
        if(v.ptr[j+1]<v.ptr[j] || v.pack[j+1]<v.pack[j] || v.pack[j+1]>v.words_per_lane)return false;
        unsigned n=v.ptr[j+1]-v.ptr[j],prev=0;
        if(v.pack[j+1]-v.pack[j]!=n/4+(n%4!=0) || (lower && !n))return false;
        for(unsigned d=0;d<n;d++){
            if(!v.lane[d%4])return false;
            unsigned r=v.row(j,d);
            if(r>=rows || (d && r<=prev) || (lower && !d && r!=j))return false;
            prev=r;
        }
    }
    return true;
}
inline bool pb_gessm_prove_closed(const pb_gessm_pattern_view &a,const pb_gessm_pattern_view &l){
    if(!pb_gessm_layout_valid(l,l.cols,true) || !pb_gessm_layout_valid(a,l.cols,false))return false;
    std::vector<unsigned> present(l.cols,0);
    for(unsigned j=0;j<a.cols;j++){
        const unsigned n=a.ptr[j+1]-a.ptr[j];
        for(unsigned d=0;d<n;d++)present[a.row(j,d)]=j+1;
        for(unsigned d=0;d<n;d++){
            unsigned k=a.row(j,d);
            for(unsigned e=1;e<l.ptr[k+1]-l.ptr[k];e++)
                if(present[l.row(k,e)]!=j+1)return false;
        }
    }
    return true;
}

// Directed host C-simulation. In the open case, skipping the missing row 1
// would lose a contribution to stored row 2 (a numerical, not just routing test).
#include "dag_compute_probe.h"
#include "pb_gessm_closure.hpp"
#include <cstdio>
#include <cstring>
#include <cstdlib>
struct M {
    unsigned ptr[DAG_PTR]{},pack[DAG_PTR]{};
    pb_hls_lword lane[4][DAG_LANE]{};
    pb_gessm_pattern_view view(unsigned cols) const {
        return {ptr,pack,{lane[0],lane[1],lane[2],lane[3]},cols,DAG_PTR,DAG_PTR,DAG_LANE};
    }
};
static pb_hls_lword word(unsigned r,float f){
    unsigned b;std::memcpy(&b,&f,4);return (pb_hls_lword(b)<<32)|r;
}
static void ck(bool v){if(!v){std::fprintf(stderr,"GESSM policy regression failed\n");std::abort();}}
#define ARG(m) m.ptr,m.pack,m.lane[0],m.lane[1],m.lane[2],m.lane[3]
static void solve(bool closed,float diag,bool offer_cert){
    M a,l,u;
    a.ptr[1]=closed?3:2;a.pack[1]=1;a.lane[0][0]=word(0,2);
    if(closed)a.lane[1][0]=word(1,0);
    a.lane[closed?2:1][0]=word(2,10);
    l.ptr[1]=2;l.ptr[2]=4;l.ptr[3]=5;
    l.pack[1]=1;l.pack[2]=2;l.pack[3]=3;
    l.lane[0][0]=word(0,diag);l.lane[1][0]=word(1,3);
    l.lane[0][1]=word(1,1);l.lane[1][1]=word(2,2);l.lane[0][2]=word(2,1);
    const bool cert=pb_gessm_prove_closed(a.view(1),l.view(3));
    ck(cert==closed); unsigned st=999;
    unsigned cmd=(cert && offer_cert)?PB_CMD_GESSM_CLOSED:unsigned(PB_LU_SHARED_GESSM);
    st=pb_dag_compute_probe(cmd,3,1,3,1e-6f,ARG(a),ARG(l),ARG(u));
    if(diag==0){ck(st==PB_HLS_BAD_PATTERN);return;}
    float x=2.0f/diag;
    ck(st==PB_HLS_OK && a.lane[0][0]==word(0,x) && a.lane[closed?2:1][0]==word(2,10+6*x));
    if(closed)ck(a.lane[1][0]==word(1,-3*x));
    M bad=a;bad.lane[0][0]=word(2,0);ck(!pb_gessm_prove_closed(bad.view(1),l.view(3)));
    bad=a;bad.pack[1]=DAG_LANE+1;ck(!pb_gessm_prove_closed(bad.view(1),l.view(3)));
}
// Exercise per-column routing within ONE certified block, with nonzero CSC
// offsets and padding: sparse {0,1}, empty, full {0,1,2}, sparse {2}.
static void mixed_columns(bool offer_cert){
    M a,l,u;
    unsigned ptr[]={0,2,2,5,6}, pack[]={0,1,1,2,3};
    std::memcpy(a.ptr,ptr,sizeof ptr);std::memcpy(a.pack,pack,sizeof pack);
    a.lane[0][0]=word(0,2);a.lane[1][0]=word(1,8);
    a.lane[0][1]=word(0,1);a.lane[1][1]=word(1,5);a.lane[2][1]=word(2,7);
    a.lane[0][2]=word(2,9);
    l.ptr[1]=2;l.ptr[2]=3;l.ptr[3]=4;l.pack[1]=1;l.pack[2]=2;l.pack[3]=3;
    l.lane[0][0]=word(0,1);l.lane[1][0]=word(1,3);
    l.lane[0][1]=word(1,1);l.lane[0][2]=word(2,1);
    ck(pb_gessm_prove_closed(a.view(4),l.view(3)));
    M gold=a;gold.lane[1][0]=word(1,2);gold.lane[1][1]=word(1,2);
    unsigned cmd=offer_cert?PB_CMD_GESSM_CLOSED:unsigned(PB_LU_SHARED_GESSM);
    ck(pb_dag_compute_probe(cmd,3,4,3,1e-6f,ARG(a),ARG(l),ARG(u))==PB_HLS_OK);
    ck(!std::memcmp(a.lane,gold.lane,sizeof a.lane));
}
int main(){
    for(bool closed:{false,true})for(bool offer:{false,true})for(float diag:{1.f,2.f,0.f})solve(closed,diag,offer);
    mixed_columns(false); mixed_columns(true);
    std::puts("GESSM_POLICY_DIRECTED_PASS");
}

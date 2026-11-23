#include "dag_compute_probe.h"
#include <cstdio>
#include <cstring>
#if PB_GESSM_VARIANT >= 2
#include "pb_gessm_closure.hpp"
#endif
struct matrix { unsigned ptr[DAG_PTR],pack[DAG_PTR];pb_hls_lword x[4][DAG_LANE],gold[4][DAG_LANE]; };
#define DATA(a) a.ptr,a.pack,a.x[0],a.x[1],a.x[2],a.x[3]
int main(int argc,char **argv){
    if(argc!=2)return 1;
    FILE*f=std::fopen(argv[1],"rb");if(!f)return 2;
    int measured=0, certified=0;
    for(int t=0;t<DAG_TX;t++){
        unsigned h[4];float eps;matrix m[3];
        if(fread(h,sizeof h,1,f)!=1||fread(&eps,4,1,f)!=1||fread(m,sizeof m,1,f)!=1)return 3;
#ifdef PB_TB_GESSM_ONLY
        if(h[0]!=1)continue;
#endif
        ++measured;
        unsigned cmd=h[0];
#if PB_GESSM_VARIANT >= 2
        if(cmd==PB_LU_SHARED_GESSM){
            auto view=[](const matrix &z,unsigned cols)->pb_gessm_pattern_view {
                return {z.ptr,z.pack,{z.x[0],z.x[1],z.x[2],z.x[3]},cols,DAG_PTR,DAG_PTR,DAG_LANE};
            };
            if(pb_gessm_prove_closed(view(m[0],h[2]),view(m[1],h[1]))){
                cmd=PB_CMD_GESSM_CLOSED;certified++;
            }
        }
#endif
        if(pb_dag_compute_probe(cmd,h[1],h[2],h[3],eps,DATA(m[0]),DATA(m[1]),DATA(m[2])))return 4;
        for(int a=(h[0]?0:1);a<=(h[0]?0:2);a++)if(memcmp(m[a].x,m[a].gold,sizeof m[a].x)){
            std::fprintf(stderr,"DAG_COMPUTE_MISMATCH task=%d kind=%u arg=%d\n",t,h[0],a);return 5;
        }
    }
    if(fgetc(f)!=EOF)return 6;
#ifdef PB_TB_GESSM_ONLY
    if(measured!=104)return 7;
#if PB_GESSM_VARIANT >= 2
    if(certified!=104)return 8;
    std::printf("GESSM_CLOSURE_VERIFIED %d\n",certified);
#endif
#endif
    std::printf("DAG_COMPUTE_%d_WORDS_PASS\n", measured);return 0;
}

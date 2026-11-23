// XSIM DPI testbench. DDR state is changed only by AXI write responses.
// Golden snapshots are used for assertions, never as live operand data.
#include "pb_mtx_flat_adapter.hpp"
#include "hybrid_worker_pool.h"
#include "pb_fast_rtl_worker.h"
#include "dag_probe_shape.h"
#if PB_GESSM_VARIANT >= 2
#include "pb_gessm_closure.hpp"
#endif
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <set>
using V=std::vector<uint64_t>;
using Args=std::array<V,3>;
static pb_mtx_flat_image im;
static V ddr,initial,ref;
static std::vector<Args> before,after;
static std::vector<int> rem,seen,version;
static std::vector<std::array<int,3>> expected_version;
static std::set<int> ready[2];
static int task[8],panel_pos[8],panel_until[8],retired,mode,stale,faults,checked,changed,produced,hits,misses;
static Args live[8];
struct Slot {int id=-1,ver=-1,until=0; V data;};
static Slot cache[4];
static int critical_panel=-1;
static int latencies[DAG_TX];static bool calibrated;
static uint64_t panel_refill_bytes;
static Slot retained; // directed controls only: prevent replacement from masking a dropped invalidation
static FILE *trace;
static void check(bool ok,const char* msg){if(!ok){std::fprintf(stderr,"DAG_CHECK_FAIL %s\n",msg);std::fflush(nullptr);std::abort();}}
static int id(int t,int arg){auto &q=im.tasks.at(t);return arg==0?q.a_matrix:arg==1?q.l_matrix:q.u_matrix;}
static int len(int m){return 4*im.matrices.at(m).lane_length;}
static int base(int m){return 4*im.matrices.at(m).lane_offset;}
static V slice(const V&v,int m){return V(v.begin()+base(m),v.begin()+base(m)+len(m));}
static void put(V&v,int m,const V&x){std::copy(x.begin(),x.end(),v.begin()+base(m));}
static void calc(int t,int p,Args &v){
    auto &q=im.tasks[t]; std::array<std::array<V,4>,3> s;
    for(int a=0;a<3;a++)for(unsigned i=0;i<v[a].size();i++)s[a][i%4].push_back(v[a][i]);
#define ARG(a) im.ptr_pool.data()+im.matrices[id(t,a)].ptr_offset, im.pack_ptr_pool.data()+im.matrices[id(t,a)].pack_ptr_offset, s[a][0].data(),s[a][1].data(),s[a][2].data(),s[a][3].data()
    unsigned status=999;
    unsigned cmd=q.kind;
#if PB_GESSM_VARIANT >= 2
    // Row indices/ptr are immutable; pool commits change only the FP32 half.
    static std::vector<int> certificates(im.task_count,-1);
    if(cmd==PB_LU_SHARED_GESSM){
        auto view=[&](int a)->pb_gessm_pattern_view{
            const auto &m=im.matrices[id(t,a)];
            return {im.ptr_pool.data()+m.ptr_offset,im.pack_ptr_pool.data()+m.pack_ptr_offset,
                    {s[a][0].data(),s[a][1].data(),s[a][2].data(),s[a][3].data()},
                    m.cols,m.ptr_length,m.pack_ptr_length,m.lane_length};
        };
        if(certificates[t]<0)certificates[t]=pb_gessm_prove_closed(view(0),view(1));
        if(certificates[t])cmd=PB_CMD_GESSM_CLOSED;
    }
#endif
    pb_hybrid_worker_dispatch(p,cmd,ARG(0),ARG(1),ARG(2),q.a_rows,q.a_cols,q.shared_dim,q.pivot_eps,status);
#undef ARG
    check(!status,"numeric kernel");
    for(int a=0;a<3;a++)for(unsigned i=0;i<v[a].size();i++)v[a][i]=s[a][i%4][i/4];
}
extern "C" int dag_init(const char *path,const char *refpath,int control) {
    std::string error;check(!pb_mtx_flat_read_binary(path,im,error),"flat input");
#ifdef PB_DAG_FULL_NB512
    check(im.n==2624 && im.nb==512 && im.task_count==80 && im.edge_count==166 && im.matrix_count==46,"full input identity");
#else
    check(im.n==1024 && im.nb==16 && im.task_count==510 && im.edge_count==922 && im.matrix_count==400,"input identity");
#endif
    for(unsigned i=0;i<im.lane0_pool.size();i++)
        for(auto *v:{&im.lane0_pool,&im.lane1_pool,&im.lane2_pool,&im.lane3_pool})initial.push_back(v->at(i));
    std::ifstream f(refpath,std::ios::binary);uint32_t h[8];f.read((char*)h,sizeof h);
    check(f && h[0]==0x50425246 && h[1]==1 && h[2]*4==initial.size() && h[3]==im.task_count && h[4]==im.matrix_count,"reference header");
    ref.resize(initial.size());
    for(int lane=0;lane<4;lane++)for(unsigned i=lane;i<ref.size();i+=4)f.read((char*)&ref[i],8);
    check(f && f.peek()==EOF,"reference length");
    ddr=initial;V serial=initial;std::vector<int> ver(im.matrix_count),incoming(im.task_count);
    for(auto s:im.successor_idx){check(s<im.task_count,"edge range");incoming[s]++;}
    version.assign(im.matrix_count,0);seen.assign(im.task_count,0);mode=control;
    for(int t=0;t<DAG_TX;t++){
        auto &q=im.tasks[t];check(q.kind<=3 && q.dependency_count==(unsigned)incoming[t],"indegree");
        for(unsigned e=im.successor_ptr[t];e<im.successor_ptr[t+1];e++)check(im.successor_idx[e]>(unsigned)t,"not a topological fixture");
        rem.push_back(q.dependency_count);if(!rem.back())ready[q.kind==3].insert(t);
        Args v; std::array<int,3> versions;
        for(int a=0;a<3;a++){v[a]=slice(serial,id(t,a));versions[a]=ver[id(t,a)];}
        before.push_back(v);expected_version.push_back(versions);calc(t,q.kind==3?4:0,v);after.push_back(v);
        for(int a=(q.kind?0:1);a<=(q.kind?0:2);a++){
            int m=id(t,a);put(serial,m,v[a]);ver[m]++;
        }
    }
    check(serial==ref,"serial vs frozen CPU output");
    if(const char *lut=std::getenv("PB_DAG_LATENCIES")){
        std::ifstream f(lut);int i,v;for(int t=0;t<DAG_TX;t++){
            check(bool(f>>i>>v) && i==t && v>0,"invalid RTL compute latency trace");latencies[t]=v;
        }
        std::string excess;check(!(f>>excess),"extra latency records");calibrated=true;
    }
    std::printf("DAG_COMPUTE_TIMING %s\n",calibrated?"rtl_per_task_local_ram":"uncalibrated_raw_lut");
    for(int t=0;t<DAG_TX && critical_panel<0;t++)for(int a=1;a<=2;a++){
        int k=im.tasks[t].kind,m=id(t,a);
        if((k==a || k==3) && expected_version[t][a]==1 && before[t][a]!=slice(initial,m))
            {critical_panel=m;break;}
    }
    check(critical_panel>=0,"no changed producer/consumer witness");
    trace=std::fopen("dag_tasks.csv","w");check(trace,"task log");
    std::fprintf(trace,"event,task,worker,cycle\n");
    std::fill(task,task+8,-1);return ddr.size();
}
extern "C" int dag_cfg(int i,int field){
    if(field==4)return im.successor_idx.at(i);
    return field==0?im.tasks.at(i).kind==3:field==1?im.tasks.at(i).dependency_count:im.successor_ptr.at(i+(field==3));
}
extern "C" int dag_assign(int p,int t,int tick){
#ifdef PB_DAG_SLOT_REPLAY
    // Physical slot eligibility is verified separately from the numerical oracle.
    auto &r=ready[im.tasks.at(t).kind==3];
#else
    auto &r=ready[p>=4];
#endif
    check(r.erase(t)==1,"RTL issue not ready or wrong worker type");
    check(task[p]==-1 && !seen[t]++,"duplicate dispatch");
    task[p]=t;panel_pos[p]=1;panel_until[p]=0;
    for(int a=0;a<3;a++)live[p][a]=slice(initial,id(t,a)); // structural templates only
    std::fprintf(trace,"issue,%d,%d,%d\n",t,p,tick);return im.tasks[t].kind;
}
extern "C" int dag_matrix(int p,int a){return id(task[p],a);}
extern "C" int dag_base(int m){return base(m);}
extern "C" int dag_len(int m){return len(m);}
extern "C" unsigned long long dag_read(int i){return ddr.at(i);}
extern "C" void dag_write(int i,unsigned value){ddr.at(i)=(uint64_t(value)<<32)|uint32_t(ddr[i]);}
extern "C" void dag_stage(int p,int k,unsigned long long w){
    check(w==before[task[p]][0].at(k),"staged A vs serial"); live[p][0].at(k)=w;
}
extern "C" int dag_panels(int p,int tick){
    int t=task[p],kind=im.tasks[t].kind;
    if(tick<panel_until[p])return 0;
    while(panel_pos[p]<=2){
        int a=panel_pos[p];
        if(!kind || kind==1&&a==2 || kind==2&&a==1){panel_pos[p]++;continue;}
        int m=id(t,a);auto &c=cache[m%4];if(tick<c.until)return 0;
        Slot &line=(mode && retained.id==m)?retained:c;
        bool hit=line.id==m;if(!hit){line.id=m;line.data=slice(ddr,m);line.ver=version[m];misses++;panel_refill_bytes+=8ull*len(m);}else hits++;
        // Temporal assertion plus exact payload comparison for each consumer.
        checked++; if(expected_version[t][a])produced++;
        if(before[t][a]!=slice(initial,m))changed++;
        if(line.data!=before[t][a] || line.ver!=expected_version[t][a]){
            std::printf("DAG_STALE task=%d pe=%d panel=%d expected_ver=%d got_ver=%d payload_diff=%d\n",
                        t,p,m,expected_version[t][a],line.ver,line.data!=before[t][a]);
            check(mode==2 && m==critical_panel && line.data!=before[t][a],"unexpected mismatch"); stale++;return -1;
        }
        live[p][a]=line.data;panel_pos[p]++;
        // One direct-mapped matrix entry/bank, separate panel read path.
        // Hit is a local view; miss refills one four-lane group per cycle.
        c.until=tick+(hit?1:1+len(m)/4);panel_until[p]=c.until;return 0;
    }
    return 1;
}
extern "C" int dag_compute(int p){
    int t=task[p];auto &q=im.tasks[t];
#ifdef PB_DAG_SLOT_REPLAY
    calc(t,q.kind==3?4:0,live[p]); // functional oracle, NOT a generic PE latency measurement
#else
    calc(t,p,live[p]);
#endif
    for(int a=(q.kind?0:1);a<=(q.kind?0:2);a++)check(live[p][a]==after[t][a],"kernel output mismatch");
    return calibrated?latencies[t]:pb_fast_task_cycles_raw(q.kind,q.a_rows,q.a_cols,q.shared_dim,
        len(q.a_matrix)/4,len(q.l_matrix)/4,len(q.u_matrix)/4);
}
extern "C" unsigned dag_value(int p,int a,int k){return live[p][a].at(k)>>32;}
extern "C" void dag_prewrite(int m){
    if(mode && m==critical_panel && version[m]==0){retained.id=m;retained.ver=0;retained.data=slice(ddr,m);}
}
extern "C" void dag_publish(int p,int m){
    int t=task[p];int a=im.tasks[t].kind?0:(id(t,1)==m?1:2);
    check(id(t,a)==m && slice(ddr,m)==after[t][a],"invalidation before complete AXI writeback");
    auto &c=cache[m%4];version[m]++;
    if(c.id==m)c.id=-1;
    if(retained.id==m){if(mode==2 && version[m]==1)faults++;else retained.id=-1;}
}
extern "C" void dag_retire(int p,int tick){
    int t=task[p];check(t>=0 && seen[t]==1,"duplicate retire");seen[t]++;retired++;
    std::fprintf(trace,"retire,%d,%d,%d\n",t,p,tick);
    for(unsigned e=im.successor_ptr[t];e<im.successor_ptr[t+1];e++){
        int s=im.successor_idx[e];check(rem[s]>0,"duplicate release");
        if(!--rem[s])ready[im.tasks[s].kind==3].insert(s);
    }
    task[p]=-1;
}
extern "C" int dag_finish(){
    std::fflush(trace);
    std::printf("DAG_VISIBLE checked=%d produced=%d changed=%d hits=%d misses=%d stale=%d frozen_words=%zu panel_refill_bytes=%llu\n",
                checked,produced,changed,hits,misses,stale,ref.size(),(unsigned long long)panel_refill_bytes);
    return mode==2 ? faults==1 && stale==1 : !stale && changed && retired==DAG_TX &&
        ddr==ref && std::count(seen.begin(),seen.end(),2)==DAG_TX;
}
#ifdef PB_DAG_DUMP_MAIN
int main(int argc,char **argv){
    check(argc==4,"usage: dump flat ref out");dag_init(argv[1],argv[2],0);
    std::ofstream f(argv[3],std::ios::binary);
    for(int t=0;t<DAG_TX;t++){
        auto &q=im.tasks[t];unsigned header[]={q.kind,q.a_rows,q.a_cols,q.shared_dim};
        f.write((char*)header,sizeof header);f.write((char*)&q.pivot_eps,4);
        for(int a=0;a<3;a++){
            auto &m=im.matrices[id(t,a)];unsigned ptr[DAG_PTR]={},pack[DAG_PTR]={};
            check(m.ptr_length<=DAG_PTR && m.pack_ptr_length<=DAG_PTR && m.lane_length<=DAG_LANE,"probe depth");
            std::copy_n(im.ptr_pool.data()+m.ptr_offset,m.ptr_length,ptr);
            std::copy_n(im.pack_ptr_pool.data()+m.pack_ptr_offset,m.pack_ptr_length,pack);
            f.write((char*)ptr,sizeof ptr);f.write((char*)pack,sizeof pack);
            for(const V *v:{&before[t][a],&after[t][a]}) {
                uint64_t lanes[4][DAG_LANE]={};
                for(unsigned i=0;i<v->size();i++) lanes[i%4][i/4]=v->at(i);
                f.write((char*)lanes,sizeof lanes);
            }
        }
    }
    check(bool(f),"writing vectors");
}
#endif

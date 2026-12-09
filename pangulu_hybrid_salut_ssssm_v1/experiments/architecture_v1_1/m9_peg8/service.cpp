// XSim resident pool and parent-to-tile command producer. The same lowering
// drives the real RTL endpoint or the fast numerical execution mode.
#include "tile_io.hpp"
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <thread>
using namespace m9;
namespace {
std::unique_ptr<Image> image;
int sim_mode;
constexpr unsigned segment=2048,window=3*segment;
struct Context {
    enum State{IDLE,WORKING,COMMAND,END,FAILED};
    std::mutex m;std::condition_variable cv;std::thread thread;
    State state=IDLE;Op op{}; Transfer tx;unsigned gid=0;std::string error;
    unsigned count[4]{},rtl[4]{},parent_tiles=0,parent_rtl=0;bool real=false;
    bool prepared_first=false,real_first=false;
};
std::unique_ptr<Context> workers[8],staged;
std::vector<Beat> staged_data;
Context& worker(int p){return *workers[p];}
bool seen_kind[4]{};bool seen_peg[8]{};
void wait_event(Context& c,std::unique_lock<std::mutex>& lock){
    c.cv.wait(lock,[&]{return c.state!=Context::WORKING;});
}
void start(Context& c,unsigned gid){
    if(c.thread.joinable())c.thread.join();
    c.state=Context::WORKING;c.gid=gid;c.parent_tiles=0;c.parent_rtl=0;
    c.prepared_first=false;c.real_first=false;c.real=false;c.error.clear();
    c.thread=std::thread([&,gid]{
        try {
            execute(*image,gid,[&](Op o){
                std::unique_lock lock(c.m);c.op=o;c.state=Context::COMMAND;c.cv.notify_one();
                c.cv.wait(lock,[&]{return c.state==Context::WORKING;});
            });
            std::lock_guard lock(c.m);c.state=Context::END;
        }catch(const std::exception& e){std::lock_guard lock(c.m);c.error=e.what();c.state=Context::FAILED;}
        c.cv.notify_one();
    });
}
void advance(Context& c){
    std::unique_lock lock(c.m);c.state=Context::WORKING;c.cv.notify_one();wait_event(c,lock);
}
}
extern "C" void m9_init(const char* path,int mode){image=std::make_unique<Image>(path);sim_mode=mode;}
bool choose_rtl(unsigned gid,int kind,int p,bool first){
    if(sim_mode==4) return first && (gid==70 || gid==71);
    bool sample=!seen_kind[kind] || !seen_peg[p];
    bool whole=gid==15 || gid==26 || gid==159 || gid==284;
    return sim_mode==2 || ((sim_mode==1 || sim_mode==3) && sample) || (sim_mode==3 && whole);
}
extern "C" int m9_stage(int p,int gid){
    if(staged)throw std::runtime_error("double reservation");
    staged=std::make_unique<Context>();
    start(*staged,gid);
    std::unique_lock lock(staged->m);
    wait_event(*staged,lock);
    if(staged->state==Context::FAILED)throw std::runtime_error(staged->error);
    staged->prepared_first=true;
    staged->real_first=staged->state==Context::COMMAND && choose_rtl(gid,staged->op.kind,p,true);
    staged_data=staged->real_first ? Transfer::pack(*staged->op.a) : std::vector<Beat>{};
    return staged_data.size();
}
extern "C" int m9_staged_word(int idx,int lane){return staged_data.at(idx).at(lane);}
extern "C" void m9_start(int p,int gid){
    auto& active=workers[p];
    if(!active) active=std::make_unique<Context>();
    if(!staged || staged->gid!=unsigned(gid)){start(*active,gid);return;}
    if(active->thread.joinable())active->thread.join();
    std::copy_n(active->count,4,staged->count);
    std::copy_n(active->rtl,4,staged->rtl);
    active=std::move(staged);
}
extern "C" int m9_next(int p){
    auto& c=worker(p);std::unique_lock lock(c.m);wait_event(c,lock);
    if(c.state==Context::END){
        std::printf("M9_PARENT gid=%u peg=%d tiles=%u rtl=%u\n",c.gid,p,c.parent_tiles,c.parent_rtl);std::fflush(stdout);
        return 0;
    }
    if(c.state==Context::FAILED){std::fprintf(stderr,"GID %u: %s\n",c.gid,c.error.c_str());return -1;}
    auto& o=c.op;
    c.real=c.prepared_first ? c.real_first : choose_rtl(c.gid,o.kind,p,c.parent_tiles==0);
    c.prepared_first=false;
    ++c.parent_tiles;
    c.count[o.kind]++;
    if(c.real){++c.parent_rtl;seen_kind[o.kind]=true;seen_peg[p]=true;c.rtl[o.kind]++;c.tx.prepare(o);return 2;}
    evaluate(o);return 1;
}
extern "C" void m9_ack(int p){auto& c=worker(p);if(c.real)c.tx.commit();advance(c);}
extern "C" int m9_field(int p,int key){
    const auto& o=worker(p).op;switch(key){case 0:return o.kind;case 1:return o.rows;case 2:return o.cols;
        case 3:return std::bit_cast<U>(o.eps);default:return o.guarded;}
}
extern "C" int m9_map(int p,int c){return worker(p).tx.physical[c];}
extern "C" unsigned long long m9_mask(int p,int role,int c){
    auto& o=worker(p).op;Tile* t=role==0?o.a:role==1?o.l:o.u;if(!t)return 0;
    Word m=t->mask[c];if(role==2 && o.guarded)bits(m,[&](int r){if(r!=c && tiny(t->v[c][r]))m&=~(Word(1)<<r);});
    return m;
}
extern "C" int m9_value(int p,int role,int c,int r){
    auto& o=worker(p).op;Tile* t=role==1?o.l:o.u;return t?std::bit_cast<U>(t->v[c][r]):0;
}
extern "C" int m9_size(int p,int engine){return engine==4?worker(p).tx.commands.size():worker(p).tx.steps[engine].size();}
extern "C" unsigned long long m9_entry(int p,int e,int idx,int field){
    auto& t=worker(p).tx;if(e==4){auto s=t.commands.at(idx);return field==0?s.k:field==1?s.users:s.rows;}
    auto s=t.steps[e].at(idx);return field==0?s.seq:field==1?s.col:field==2?s.scalar:s.rows;
}
extern "C" int m9_bus(int p,int addr,int lane,int store,int data){
    int offset=addr-p*window;int slot=offset/segment,i=offset%segment;
    if(offset<0 || slot>2 || store!=(slot!=0))throw std::runtime_error("AXI ownership/direction");
    auto& mask=worker(p).tx.transferred.at(slot).at(i);
    if(mask&(1u<<lane))throw std::runtime_error("duplicate AXI tile beat");
    mask|=1u<<lane;
    auto& v=worker(p).tx.mem.at(slot).at(i)[lane];if(store)v=data;return v;
}
extern "C" int m9_check(const char* gold){
    for(int p=0;p<8;p++){
        auto& c=worker(p);if(c.thread.joinable())c.thread.join();
        std::printf("M9_WORKER peg=%d tiles=%u,%u,%u,%u rtl=%u,%u,%u,%u\n",p,
            c.count[0],c.count[1],c.count[2],c.count[3],c.rtl[0],c.rtl[1],c.rtl[2],c.rtl[3]);
    }
    auto bad=image->compare(gold);
    std::printf("M9_WORDS words=%zu mismatches=%zu\n",image->lane[0].size()*4,bad);std::fflush(stdout);
    return bad!=0;
}

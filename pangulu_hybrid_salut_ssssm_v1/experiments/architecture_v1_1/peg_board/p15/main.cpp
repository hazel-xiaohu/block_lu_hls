#include "descriptor_image.hpp"
#include "resident_schedule.hpp"
extern "C" {
#include "ff.h"
#include "xil_cache.h"
#include "xil_io.h"
#include "xtime_l.h"
}
#include <cstring>
using namespace p15;
namespace {
constexpr uintptr_t ctrl=0xa0000000,front=0xa1000000;
constexpr unsigned stride=256;
FATFS fs;
struct File : std::streambuf {
    FIL f{}; char last{}; bool opened=false;
    explicit File(const char* path){
        FRESULT rc=f_open(&f,path,FA_READ);
        if(rc!=FR_OK && rc!=FR_NO_FILE && rc!=FR_NO_PATH)throw std::runtime_error("SD open");
        opened=rc==FR_OK;
    }
    ~File(){if(opened)f_close(&f);}
    std::streamsize xsgetn(char* dst,std::streamsize count) override {
        std::streamsize read=0;
        while(read<count){
            UINT got=0,want=std::min<std::streamsize>(count-read,65536);
            if(f_read(&f,dst+read,want,&got)!=FR_OK)throw std::runtime_error("SD read");
            read+=got;if(got!=want)break;
        }
        return read;
    }
    int_type underflow() override {
        if(gptr() && gptr()<egptr())return traits_type::to_int_type(*gptr());
        if(xsgetn(&last,1)!=1)return traits_type::eof();
        setg(&last,&last,&last+1);return traits_type::to_int_type(last);
    }
};
struct alignas(16) Context {uint64_t reg[21];};
extern "C" void peg_swap(Context*,Context*);
Context main_ctx{};
struct Worker {
    Context ctx{};alignas(16) char stack[512*1024];
    Workspace ws;
    bool live=false;
    unsigned gid=0,p=0;
    uint64_t children[4]{};
};
Worker workers[4];
Worker* active=nullptr;
Image* image;
const char* failure=nullptr;
char error_text[160];
void yield(){auto w=active;peg_swap(&w->ctx,&main_ctx);}
U read_reg(unsigned p,unsigned off){return Xil_In32(front+stride*p+off);}
void reg(unsigned p,unsigned off,U v){Xil_Out32(front+stride*p+off,v);}
void flush(void* ptr,unsigned n){if(n)Xil_DCacheFlushRange((INTPTR)ptr,n);}
void invalidate(void* ptr,unsigned n){if(n)Xil_DCacheInvalidateRange((INTPTR)ptr,n);}
void execute_group(const std::vector<Op>& ops){
    auto& w=*active;auto& s=w.ws;
    auto layout=place_columns(ops.front());
    for(size_t i=0;i<ops.size();i++){
        Transfer t;t.prepare(ops[i],&layout);
        auto n=encode(s,t,w.gid,{(Word)s.input,(Word)s.lower,(Word)s.upper,(Word)s.source},
                      i+1<ops.size()?&ops[i+1]:nullptr);
        flush(s.descriptor,n*sizeof(Beat));flush(s.input,t.mem[0].size()*sizeof(Beat));
        if(!t.commands.empty())flush(s.source,sizeof(s.source));
        flush(s.lower,t.mem[1].size()*sizeof(Beat));flush(s.upper,t.mem[2].size()*sizeof(Beat));
        while(read_reg(w.p,0)&512)yield();
        reg(w.p,4,U((uintptr_t)s.descriptor));reg(w.p,8,U((Word)s.descriptor>>32));
        reg(w.p,12,n);reg(w.p,16,w.gid);reg(w.p,20,1);
        for(;;){
            U status=read_reg(w.p,0);
            if((status&7)==4)break;
            if((status&7)==5 || (Xil_In32(ctrl+12)&3)==3)throw std::runtime_error("descriptor/PEG error");
            yield();
        }
        w.children[t.op.kind]++;
        if(i+1==ops.size()){
            invalidate(s.lower,t.mem[1].size()*sizeof(Beat));invalidate(s.upper,t.mem[2].size()*sizeof(Beat));
            receive(s,t);
        }
    }
}
[[noreturn]] void worker_entry(){
    Worker* w=active;
    try{
        ResidentSchedule schedule(execute_group);
        lower_tiles(*image,w->gid,schedule);
        reg(w->p,16,w->gid);reg(w->p,20,2);
        // Wait until the fabric consumes FINISH, even for a zero-child parent.
        while(true){
            U s=read_reg(w->p,0);
            if(!(s&256) || ((s>>16)&511)!=w->gid)break;
            if((Xil_In32(ctrl+12)&3)==3)throw std::runtime_error("parent retirement");
            yield();
        }
    }catch(std::exception const& e){
        std::snprintf(error_text,sizeof(error_text),"gid=%u peg=%u %s",w->gid,w->p,e.what());failure=error_text;
    }
    w->live=false;yield();__builtin_trap();
}
void schedule(Image& im){
    image=&im;failure=nullptr;
    if(im.job.empty() || im.job.size()>285)throw std::runtime_error("DAG capacity");
    std::vector<std::vector<unsigned>> parents(im.job.size());
    for(unsigned i=0;i<im.job.size();i++)for(U j=im.sp[i];j<im.sp[i+1];j++){
        auto g=im.si.at(j);
        if(g>=im.job.size() || g==i || parents[g].size()>=3)throw std::runtime_error("DAG predecessor range");
        parents[g].push_back(i);
    }
    Xil_Out32(ctrl,1);
    for(unsigned i=0;i<parents.size();i++){
        U tags=(1u<<27)-1;
        for(unsigned d=0;d<parents[i].size();d++)tags=(tags&~(511u<<(9*d)))|(parents[i][d]<<(9*d));
        Xil_Out32(ctrl+4,i);Xil_Out32(ctrl+8,tags);
    }
    if((Xil_In32(ctrl+12)>>22)!=parents.size() || read_reg(0,24)!=0x50454734)
        throw std::runtime_error("board ABI/DAG readback");
    for(auto& w:workers){w.live=false;std::fill_n(w.children,4,0);}
    std::vector<bool> launched(parents.size());
    Xil_Out32(ctrl,2);
    XTime last;XTime_GetTime(&last);unsigned prev=0;
    while(true){
        U phase=Xil_In32(ctrl+12)&3;
        if(phase==3 || failure)throw std::runtime_error(failure?failure:"DAG fault");
        unsigned completed=0;bool live=false;
        for(unsigned p=0;p<4;p++){
            auto& w=workers[p];U s=read_reg(p,0);unsigned gid=(s>>16)&511;
            if(!w.live && (s&256) && gid<launched.size() && !launched[gid]){
                launched[gid]=true;w.p=p;w.gid=gid;w.live=true;w.ctx={};
                w.ctx.reg[11]=(uintptr_t)&worker_entry;w.ctx.reg[12]=(uintptr_t)(w.stack+sizeof(w.stack));
            }
            if(w.live){active=&w;peg_swap(&main_ctx,&w.ctx);active=nullptr;}
            for(auto n:w.children)completed+=n;
            live|=w.live;
        }
        if(phase==2 && !live)break;
        XTime now;XTime_GetTime(&now);
        if(completed!=prev){prev=completed;last=now;}
        else if(now-last>120ull*COUNTS_PER_SECOND)throw std::runtime_error("120s without child completion");
    }
    if(failure || std::find(launched.begin(),launched.end(),false)!=launched.end())
        throw std::runtime_error(failure?failure:"missing parent");
    for(auto& w:workers)std::printf("PEG_CHILDREN pe=%u getrf=%lu gessm=%lu tstrf=%lu ssssm=%lu\r\n",
        unsigned(&w-workers),w.children[0],w.children[1],w.children[2],w.children[3]);
    Word cycles=(Word(Xil_In32(ctrl+20))<<32)|Xil_In32(ctrl+16);
    std::printf("PEG_COMPLETE parents=%u fabric_cycles=%lu\r\n",unsigned(parents.size()),cycles);
}
bool run(const std::string& folder){
    auto flat=folder+"/pb_flat.bin",gold=folder+"/pb_gold.bin";
    File input(flat.c_str());if(!input.opened)return false;
    std::istream stream(&input);Image im(stream);
    std::printf("PEG_START %s parents=%u\r\n",flat.c_str(),unsigned(im.job.size()));
    schedule(im);
    File expected(gold.c_str());
    if(expected.opened){
        std::istream ref(&expected);auto bad=im.compare(ref);
        std::printf("PEG_REFERENCE words=%lu mismatches=%lu\r\n",im.lane[0].size()*4,bad);
        if(bad)throw std::runtime_error("factor mismatch");
    }else im.collect_factors();
    FIL result;
    if(f_open(&result,(folder+"/pb_out.bin").c_str(),FA_CREATE_ALWAYS|FA_WRITE)!=FR_OK)
        throw std::runtime_error("factor file create");
    for(auto& lane:im.lane){
        UINT written;unsigned bytes=lane.size()*sizeof(Word);
        if(f_write(&result,lane.data(),bytes,&written)!=FR_OK || written!=bytes){f_close(&result);throw std::runtime_error("factor file write");}
    }
    if(f_close(&result)!=FR_OK)throw std::runtime_error("factor file close");
    return true;
}
}
int main(){
    try{
        if(f_mount(&fs,"0:",1)!=FR_OK)throw std::runtime_error("SD mount");
        unsigned runs=0;
        for(const char* dir:{"0:/M2","0:/ADD20","0:/M9","0:"})runs+=run(dir);
        if(!runs)throw std::runtime_error("no pb_flat.bin on SD");
        std::printf("PEG_FINISHED matrices=%u\r\n",runs);return 0;
    }catch(std::exception const& e){std::printf("PEG_FAILED %s\r\n",e.what());return 1;}
}

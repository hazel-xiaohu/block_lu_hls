// Use the isolated numerical image and cooperative parent lowering from the
// existing XSim harness. Every emitted child crosses the real AXI descriptor
// port. Only values written by the PEG are copied back to the matrix image.
#include "service.cpp"
#include "descriptor_image.hpp"
namespace {
p15::Workspace ws[4];
unsigned size_beats[4],writes[4],starts[4];
unsigned base_addr(int p){return 0x10000000+(unsigned(p)<<20);}
}
extern "C" int board_next(int p){
    int v=m9_next(p);if(v==0)return 0;if(v!=2)throw std::runtime_error("non-RTL child");
    auto& c=worker(p);auto& t=c.tx;
    auto layout=m9::place_columns(c.group->front());t.prepare(c.op,&layout);
    U base=base_addr(p);
    size_beats[p]=p15::encode(ws[p],t,c.gid,{base+0x40000,base+0x50000,base+0x60000,base+0x70000},
        c.index+1<c.group->size()?&c.group->at(c.index+1):nullptr);
    ++starts[p];return size_beats[p];
}
extern "C" unsigned board_word(int port,unsigned addr,int i){
    if(addr<base_addr(0) || addr>=base_addr(4) || (addr&31))throw std::runtime_error("DDR read address");
    int p=(addr-base_addr(0))>>20;unsigned off=(addr-base_addr(p))/32;
    auto& s=ws[p];
    if(port==2 && off<size_beats[p])return s.descriptor[off][i];
    if(port==0 && off>=0x40000/32 && off<0x40000/32+worker(p).tx.mem[0].size())return s.input[off-0x40000/32][i];
    if(port==1 && off>=0x70000/32 && off<(0x70000+sizeof(s.source))/32){
        auto n=(off-0x70000/32)*8+i;return s.source[n/64][n%64];
    }
    throw std::runtime_error("invalid PEG read region");
}
extern "C" void board_store(unsigned addr,int lane,unsigned data,unsigned enable){
    if(addr<base_addr(0) || addr>=base_addr(4) || (addr&31))throw std::runtime_error("DDR write address");
    int p=(addr-base_addr(0))>>20;auto off=addr-base_addr(p);auto& t=worker(p).tx;
    int slot=off>=0x60000?2:1;unsigned i=(off-(slot==2?0x60000:0x50000))/32;
    if(i>=t.mem[slot].size() || enable!=15)throw std::runtime_error("invalid PEG store");
    auto& mask=t.transferred[slot][i];if(mask&(1u<<lane))throw std::runtime_error("duplicate store");
    mask|=1u<<lane;(slot==2?ws[p].upper:ws[p].lower)[i][lane]=data;++writes[p];
}
extern "C" void board_ack(int p){
    auto& c=worker(p);
    if(c.index+1==c.group->size()){
        for(int s=1;s<3;s++)for(auto m:c.tx.transferred[s])if(m!=255)throw std::runtime_error("missing store");
        p15::receive(ws[p],c.tx);
    }else for(auto m:c.tx.transferred[1])if(m)throw std::runtime_error("intermediate store");
    advance(c);
}

// PS and RTL regression share this byte layout. Each Beat is one 256-bit AXI R.
#pragma once
#include "tile_io.hpp"
namespace p15 {
using namespace m9;
constexpr unsigned max_beats=6723, tile_beats=1033;
struct alignas(64) Workspace {
    alignas(64) Beat descriptor[max_beats];
    alignas(64) Beat input[tile_beats], lower[tile_beats], upper[tile_beats];
    alignas(64) U source[64][64];
};
struct Bases {Word input,lower,upper,source;};
inline void wide(Beat& b,unsigned i,Word w){b[i]=U(w);b[i+1]=U(w>>32);}
inline unsigned encode(Workspace& ws,const Transfer& t,unsigned gid,const Bases& addr,const Op* next){
    auto& o=t.op;
    if(t.commands.size()>2048)throw std::runtime_error("PEG command capacity");
    Beat h2{};
    for(unsigned p=0;p<4;++p){
        if(t.steps[p].size()>1024)throw std::runtime_error("PEG step capacity");
        h2[p]=t.steps[p].size();
    }
    if(next){h2[4]=1|(next->kind<<2)|(gid<<8);h2[5]=next->target_id;}
    ws.descriptor[0]={0x34474550,o.kind,gid,o.target_id,U(o.rows|(o.cols<<8)),std::bit_cast<U>(o.eps),U(t.commands.size()),0};
    Beat address{};wide(address,0,addr.input);wide(address,2,addr.lower);
    wide(address,4,addr.upper);wide(address,6,addr.source);
    ws.descriptor[1]=address;ws.descriptor[2]=h2;
    unsigned i=3;
    for(int c=0;c<64;++c){
        Beat col{};auto um=o.u?o.u->mask[c]:0;
        if(o.u && o.guarded)bits(um,[&](int r){if(r!=c && tiny(o.u->v[c][r]))um&=~(Word(1)<<r);});
        wide(col,0,o.a->mask[c]);wide(col,2,o.l?o.l->mask[c]:0);wide(col,4,um);
        col[6]=o.u?std::bit_cast<U>(o.u->v[c][c]):0;col[7]=t.physical[c];
        ws.descriptor[i++]=col;
    }
    if(o.kind==2)for(int c=0;c<64;++c)for(int r=0;r<64;r+=8){
        Beat values{};for(int k=0;k<8;k++)values[k]=std::bit_cast<U>(o.u->v[c][r+k]);
        ws.descriptor[i++]=values;
    }
    for(auto cmd:t.commands){
        Beat b{U(cmd.k),U(cmd.users)};wide(b,2,cmd.rows);ws.descriptor[i++]=b;
        bits(cmd.rows,[&](int r){ws.source[cmd.k][r]=std::bit_cast<U>(o.l->v[cmd.k][r]);});
    }
    for(auto& list:t.steps)for(auto step:list){
        Beat b{U(step.seq),U(step.col),step.scalar};wide(b,4,step.rows);ws.descriptor[i++]=b;
    }
    std::copy(t.mem[0].begin(),t.mem[0].end(),ws.input);
    return i;
}
inline void receive(Workspace& ws,Transfer& t){
    std::copy_n(ws.lower,t.mem[1].size(),t.mem[1].begin());
    if(t.op.kind==0){
        std::copy_n(ws.upper,t.mem[2].size(),t.mem[2].begin());
        t.unpack(*t.op.l,1);t.unpack(*t.op.u,2);
    }else t.unpack(*t.op.a,1);
}
}

#pragma once
#include "column_plan.hpp"
namespace m9 {
using Beat=std::array<U,8>;
struct Command {int k,users;Word rows;};
struct Step {int seq,col;U scalar;Word rows;};
struct Transfer {
    Op op{}; std::array<std::vector<Beat>,3> mem;
    std::array<std::vector<uint8_t>,3> transferred;
    std::array<std::vector<Step>,4> steps;std::vector<Command> commands;
    std::array<int,64> physical;
    static size_t words(const Tile& t){size_t n=0;for(auto m:t.mask)n+=std::popcount(m);return 9+(n+3)/4;}
    static std::vector<Beat> pack(const Tile& t){
        std::vector<Beat> data(words(t));unsigned n=0;
        for(int c=0;c<64;c++){
            data[c/8][c%8]=n;
            bits(t.mask[c],[&](int r){
                auto& b=data[9+n/4];b[2*(n%4)]=r;b[2*(n%4)+1]=std::bit_cast<U>(t.v[c][r]);n++;
            });
        }
        data[8][0]=n;return data;
    }
    void prepare(const Op& o,const std::array<int,64>* fixed=nullptr){
        op=o;commands.clear();for(auto& v:steps)v.clear();
        mem[0]=pack(*o.a);
        mem[1].assign(words(o.kind==0?*o.l:*o.a),{});
        mem[2].clear();if(o.kind==0)mem[2].resize(words(*o.u));
        for(int i=0;i<3;i++)transferred[i].assign(mem[i].size(),0);
        physical=fixed?*fixed:place_columns(o);
        if(o.kind!=1 && o.kind!=3)return;
        std::array<int,64> logical;
        for(int c=0;c<64;c++)logical[physical[c]]=c;
        for(int g=0;g<16;g++){
            std::array<Word,4> reachable;
            for(int p=0;p<4;p++)reachable[p]=o.a->mask[logical[4*g+p]];
            for(int k=0;k<(o.kind==1?o.rows:64);k++){
                int users=0;Word rows=0;unsigned seq=commands.size();
                for(int p=0;p<4;p++){
                    int pc=4*g+p,c=logical[pc];if(c>=o.cols)continue;
                    Word mask=o.l->mask[k];U scalar;
                    if(o.kind==1){
                        if(!(reachable[p]&(Word(1)<<k)))continue;
                        mask&=all<<k;scalar=((((mask>>k)&1)<<6)|k);
                        reachable[p]|=mask;
                    }else{
                        if(!(o.u->mask[c]&(Word(1)<<k)))continue;
                        float factor=o.u->v[c][k];if(o.guarded && tiny(factor))continue;
                        mask&=o.a->mask[c];if(!mask)continue;scalar=std::bit_cast<U>(factor);
                    }
                    if(mask){users|=1<<p;rows|=mask;}
                    steps[p].push_back({mask?int(seq):65535,pc,scalar,o.kind==1?(mask&below(k)):mask});
                }
                if(users)commands.push_back({k,users,rows});
            }
        }
    }
    void unpack(Tile& t,int slot){
        auto& data=mem[slot];unsigned n=0;
        for(int c=0;c<64;c++){
            if(data[c/8][c%8]!=n)throw std::runtime_error("output CSC pointer");
            bits(t.mask[c],[&](int r){
                auto& b=data.at(9+n/4);if(b[2*(n%4)]!=U(r))throw std::runtime_error("output row");
                t.v[c][r]=std::bit_cast<float>(b[2*(n%4)+1]);n++;
            });
        }
        if(data[8][0]!=n)throw std::runtime_error("output nnz");
        for(int i=1;i<8;i++)if(data[8][i])throw std::runtime_error("CSC header padding");
        if(n%4)for(unsigned i=2*(n%4);i<8;i++)if(data.back()[i])throw std::runtime_error("CSC payload padding");
    }
    void commit(){
        for(const auto& bitmap:transferred)for(auto lanes:bitmap)
            if(lanes!=255)throw std::runtime_error("incomplete AXI tile");
        if(op.kind==0){unpack(*op.l,1);unpack(*op.u,2);}
        else unpack(*op.a,1);
    }
};
}

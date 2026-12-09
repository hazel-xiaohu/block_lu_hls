// Source-overlap grouping for the resident GESSM/SSSSM command lists.
// Same primary scores and bank-load proxy as the single-PEG host planner.
#pragma once
#include "model.hpp"
#include <tuple>
namespace m9 {
inline std::array<int,64> place_columns(const Op& o){
    std::array<int,64> physical;physical.fill(-1);
    if(o.kind!=1 && o.kind!=3){
        int pos=0;for(int active=1;active>=0;active--)for(int c=0;c<64;c++)
            if(bool(o.a->mask[c])==bool(active))physical[c]=pos++;
        return physical;
    }
    struct Uses { Word keys{};Mask rows{}; };
    std::array<Uses,64> uses{};std::array<int,64> weight{};
    Word free=0;
    for(int j=0;j<o.cols;j++){
        Word reach=o.a->mask[j];
        for(int k=0;k<(o.kind==1?o.rows:64);k++){
            Word m=o.l->mask[k];
            if(o.kind==1){if(!(reach&(Word(1)<<k)))continue;m&=all<<k;reach|=m;}
            else {if(!(o.u->mask[j]&(Word(1)<<k)) || (o.guarded && tiny(o.u->v[j][k])))continue;
                m&=o.a->mask[j];if(!m)continue;}
            uses[j].keys|=Word(1)<<k;uses[j].rows[k]=m;int rounds=0;
            for(int b=0;b<4;b++)rounds=std::max(rounds,std::popcount(m&(Word(0x1111111111111111)<<b)));
            weight[j]+=3+rounds;
        }
        if(weight[j])free|=Word(1)<<j;
    }
    auto overlap=[](const Uses& a,const Uses& b){
        Word keys=a.keys&b.keys;int n=0;bits(keys,[&](int k){n+=std::popcount(a.rows[k]&b.rows[k]);});
        return std::pair(n,std::popcount(keys));
    };
#ifdef PEG_BENCH_SYMBOLIC_GROUPS
    // Pairwise scores are immutable throughout the greedy placement.
    std::pair<int,int> pair_score[64][64];
    bits(free,[&](int i){bits(free&below(i),[&](int j){pair_score[i][j]=overlap(uses[i],uses[j]);});});
#endif
    std::array<int,4> slots{},work{};
    while(free){
        std::array<int,4> group{};int n=0;Uses merged;
        auto add=[&](int j){free&=~(Word(1)<<j);group[n++]=j;merged.keys|=uses[j].keys;
            bits(uses[j].keys,[&](int k){merged.rows[k]|=uses[j].rows[k];});};
        int first=std::countr_zero(free),second=-1;
        std::tuple<int,int,int> best{-1,-1,-1};
        bits(free,[&](int i){bits(free&below(i),[&](int j){
#ifdef PEG_BENCH_SYMBOLIC_GROUPS
            auto [r,k]=pair_score[i][j];
#else
            auto [r,k]=overlap(uses[i],uses[j]);
#endif
            auto score=std::tuple(r,k,weight[i]+weight[j]);
            if(score>best){best=score;first=i;second=j;}
        });});
        add(first);if(second>=0)add(second);
        while(n<4 && free){
            best={-1,-1,-1};int pick=0;
            bits(free,[&](int j){auto [r,k]=overlap(merged,uses[j]);auto score=std::tuple(r,k,weight[j]);
                if(score>best){pick=j;best=score;}});
            add(pick);
        }
        std::array<int,4> owner{0,1,2,3};
        std::sort(owner.begin(),owner.end(),[&](int a,int b){return std::tie(work[a],slots[a],a)<std::tie(work[b],slots[b],b);});
        std::sort(group.begin(),group.begin()+n,[&](int a,int b){return weight[a]!=weight[b]?weight[a]>weight[b]:a<b;});
        for(int i=0;i<n;i++){int pe=owner[i],j=group[i];physical[j]=4*slots[pe]+pe;++slots[pe];work[pe]+=weight[j];}
    }
    for(int j=0;j<64;j++)if(physical[j]<0){
        int pe=std::min_element(slots.begin(),slots.end())-slots.begin();physical[j]=4*slots[pe]+pe;++slots[pe];
    }
    return physical;
}
}

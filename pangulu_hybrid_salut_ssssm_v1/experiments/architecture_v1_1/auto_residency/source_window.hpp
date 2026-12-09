#pragma once
#include "tile_io.hpp"

namespace m9 {
// The source keys encode four panels. Target residency is independent of this window.
struct SourceWindow {
    std::array<int,64> map;
    std::vector<Command> commands;
    std::array<const Tile*,4> left{};
    std::array<unsigned,4> offset{};
    bool joined=false;
    void prepare(const std::vector<Op>& group){
        map=place_columns(group.front());commands.clear();joined=false;
        if(group.size()<2 || group.size()>left.size())return;
        std::pair<size_t,size_t> best{SIZE_MAX,SIZE_MAX};
        for(const auto& candidate:group){
            auto layout=place_columns(candidate);
            std::vector<Command> plan;
            std::array<unsigned,4> offsets{};
            size_t beats=0;
            for(size_t i=0;i<group.size();++i){
                Transfer tx;tx.prepare(group[i],&layout);
                offsets[i]=plan.size();left[i]=group[i].l;
                for(auto cmd:tx.commands){
                    beats+=(std::popcount(cmd.rows)+3)/4;
                    cmd.k+=64*i;plan.push_back(cmd);
                }
            }
            auto cost=std::pair{beats,plan.size()};
            if(plan.size()<=2048 && cost<best){
                best=cost;map=layout;commands=std::move(plan);offset=offsets;joined=true;
            }
        }
    }
};
}

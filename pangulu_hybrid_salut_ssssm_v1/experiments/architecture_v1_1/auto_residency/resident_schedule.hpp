#pragma once
#include "model.hpp"
#include <list>

namespace m9 {
// Pending groups commute with each other. The next reader of a deferred target,
// or writer of a still-needed operand, forces that group to run first.
template<class Dispatch> class ResidentSchedule {
    using Group=std::vector<Op>;
    std::list<Group> pending;
    Dispatch dispatch;

    static bool reads(const Group& group,const Tile* tile){
        return std::any_of(group.begin(),group.end(),[&](const Op& o){
            return tile==o.l || tile==o.u;
        });
    }
    template<class Conflict> void flush_if(Conflict conflict){
        for(auto it=pending.begin();it!=pending.end();){
            if(conflict(*it)){ dispatch(*it); it=pending.erase(it); }
            else ++it;
        }
    }
public:
    explicit ResidentSchedule(Dispatch emit):dispatch(emit){}
    void before_copy(Tile& dst,const Tile& src){
        flush_if([&](const Group& g){
            auto target=g.front().a;
            return target==&src || target==&dst || reads(g,&dst);
        });
    }
    void issue(Op o){
        bool update=o.kind==3 && o.a!=o.l && o.a!=o.u;
        flush_if([&](const Group& g){
            auto target=g.front().a;
            if(target==o.l || target==o.u || reads(g,o.a))return true;
            if(o.kind==0 && (reads(g,o.l) || reads(g,o.u)))return true;
            return target==o.a && (!update || g.front().target_id!=o.target_id ||
                    g.front().rows!=o.rows || g.front().cols!=o.cols);
        });
        if(!update){dispatch(Group{o});return;}
        for(auto& group:pending)if(group.front().a==o.a){group.push_back(o);return;}
        pending.push_back(Group{o});
    }
    void finish(){flush_if([](const Group&){return true;});}
};
}

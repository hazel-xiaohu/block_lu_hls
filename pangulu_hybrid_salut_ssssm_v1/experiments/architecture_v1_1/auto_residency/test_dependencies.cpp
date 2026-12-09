#include "resident_schedule.hpp"
#include <cassert>
using namespace m9;
int main(){
    Tile a{},b{},l{},u{},temp{};
    using Groups=std::vector<std::vector<Op>>;
    Groups log;
    ResidentSchedule schedule([&](auto const& group){log.push_back(group);});
    auto update=[&](Tile* dst,Tile* left,Tile* right){
        schedule.issue({3,dst,left,right,64,64,0,false,unsigned(dst==&a?9:12)});
    };
    update(&a,&l,&u);update(&b,&l,&u);update(&a,&l,&u);
    schedule.before_copy(temp,a);
    assert(log.size()==1 && log[0].size()==2 && log[0][0].a==&a);
    schedule.before_copy(l,temp);
    assert(log.size()==2 && log[1].size()==1 && log[1][0].a==&b);
    log.clear();
    update(&a,&l,&u);update(&b,&a,&u); // RAW
    assert(log.size()==1 && log.back().front().a==&a);
    update(&a,&l,&u); // WAR on the deferred B update
    assert(log.size()==2 && log.back().front().a==&b);
    schedule.issue({0,&temp,&l,&u,64,64,0}); // factor outputs overwrite operands
    assert(log.size()==4 && log[2][0].a==&a && log[3][0].kind==0);
    update(&b,&l,&u);schedule.finish();assert(log.size()==5);
    std::puts("SCHEDULE_HAZARD_PASS");
}

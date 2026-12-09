#include "resident_schedule.hpp"
#include <map>
#include <queue>
using namespace m9;
int main(int argc,char** argv){
    if(argc!=3 && argc!=4)return 2;
    std::ofstream groups;
    if(argc==4){groups.open(argv[3]);if(!groups)return 2;groups<<"gid,target_id,steps,full\n";}
    Image im(argv[1]);
    std::map<size_t,size_t> lengths;
    size_t steps=0,full=0,sparse=0,pairs=0,full_single=0;
    std::vector<unsigned> degree(im.job.size());
    for(auto child:im.si)++degree.at(child);
    std::queue<unsigned> ready;
    for(unsigned g=0;g<degree.size();++g)if(!degree[g])ready.push(g);
    size_t retired=0;
    while(!ready.empty()){
        unsigned gid=ready.front();ready.pop();
        ResidentSchedule schedule([&](const std::vector<Op>& group){
            if(group.front().kind==3){
                bool dense=std::all_of(group.front().a->mask.begin(),group.front().a->mask.end(),[](Word m){return m==all;});
                if(groups.is_open())groups<<gid<<','<<group.front().target_id<<','<<group.size()<<','<<dense<<'\n';
                ++lengths[group.size()]; (dense?full:sparse)++;
                full_single+=(dense && group.size()==1); pairs+=group.size()-1;
            }
            for(const Op& o:group){evaluate(o);++steps;}
        });
        lower_tiles(im,gid,schedule);++retired;
        for(unsigned e=im.sp[gid];e<im.sp[gid+1];++e){
            unsigned child=im.si[e];
            if(--degree[child]==0)ready.push(child);
        }
    }
    if(retired!=im.job.size())throw std::runtime_error("cyclic DAG");
    size_t words=0;for(auto& lane:im.lane)words+=lane.size();
    size_t bad=im.compare(argv[2]);
    for(auto [len,count]:lengths)std::printf("length=%zu groups=%zu\n",len,count);
    std::printf("parents=%zu steps=%zu full_groups=%zu sparse_groups=%zu full_single=%zu skipped_pairs=%zu words=%zu mismatches=%zu\n",im.job.size(),steps,full,sparse,full_single,pairs,words,bad);
    return bad!=0;
}

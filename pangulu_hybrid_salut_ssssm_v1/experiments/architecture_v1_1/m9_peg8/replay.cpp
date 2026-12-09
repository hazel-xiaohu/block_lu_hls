// Execute every emitted descriptor against its packed CSC payload, using the
// same PEG ownership trace as XSim. This is a functional test, without clocks.
#include "tile_io.hpp"
#include <condition_variable>
#include <mutex>
#include <sstream>
#include <thread>
using namespace m9;
struct Counters {size_t tiles=0,cmds=0,ops=0;};
static void replay_tile(Transfer& tx, const Op& o,Counters& counts){
    tx.prepare(o);counts.tiles++;counts.cmds+=tx.commands.size();
    Tile work;work.mask=o.a->mask;tx.unpack(work,0);
    if(o.kind==0 || o.kind==2){
        Op local=o;local.a=&work;
        if(o.kind==0){
            Tile l=*o.l,u=*o.u;local.l=&l;local.u=&u;evaluate(local);
            tx.mem[1]=Transfer::pack(l);tx.mem[2]=Transfer::pack(u);
            tx.unpack(*o.l,1);tx.unpack(*o.u,2);return;
        }
        evaluate(local);
    }else{
        std::array<int,64> logical{};
        for(int j=0;j<64;j++)logical.at(tx.physical[j])=j;
        std::vector<int> subscribers(tx.commands.size());
        std::vector<Word> used(tx.commands.size());
        for(int pe=0;pe<4;pe++)for(auto s:tx.steps[pe]){
            ++counts.ops;
            int j=logical.at(s.col);
            if(s.col%4!=pe || j>=o.cols)throw std::runtime_error("tile column ownership");
            int k;float scalar;
            if(s.seq!=65535){
                auto cmd=tx.commands.at(s.seq);k=cmd.k;
                if(!(cmd.users&(1<<pe)) || (subscribers[s.seq]&(1<<pe)) || (s.rows&~cmd.rows))
                    throw std::runtime_error("source slot subscription");
                subscribers[s.seq]|=1<<pe;used[s.seq]|=s.rows;
                if(o.kind==1 && (s.scalar&64))used[s.seq]|=Word(1)<<k;
            }else k=s.scalar&63;
            if(o.kind==1){
                if(k!=int(s.scalar&63))throw std::runtime_error("GESSM source key");
                scalar=work.v[j][k];if(tiny(scalar))continue;
                if(!(s.scalar&64) || tiny(o.l->v[k][k]))throw std::runtime_error("GESSM pivot");
                if(o.l->v[k][k]!=1){scalar/=o.l->v[k][k];work.v[j][k]=scalar;}
                if(tiny(scalar))continue;
            }else scalar=std::bit_cast<float>(s.scalar);
            for(int bank=0;bank<4;bank++)bits(s.rows&(Word(0x1111111111111111)<<bank),[&](int r){
                float product=o.l->v[k][r]*scalar;work.v[j][r]-=product;
            });
        }
        for(size_t i=0;i<subscribers.size();i++)
            if(subscribers[i]!=tx.commands[i].users || used[i]!=tx.commands[i].rows)
                throw std::runtime_error("unused source rows or missing subscriber");
    }
    tx.mem[1]=Transfer::pack(work);tx.unpack(*o.a,1);
}
int main(int argc,char** argv){
    if(argc!=4)return 2;
    Image im(argv[1]);std::ifstream trace(argv[3]);
    std::array<std::vector<unsigned>,8> queue;
    std::string line;std::getline(trace,line);std::vector<bool> assigned(im.job.size());
    while(std::getline(trace,line)){
        int cycle,p,g;
        if(std::sscanf(line.c_str(),"dispatch,%d,%d,%d",&cycle,&p,&g)!=3)continue;
        if(assigned.at(g))throw std::runtime_error("duplicate parent");
        assigned[g]=true;queue.at(p).push_back(g);
    }
    if(std::count(assigned.begin(),assigned.end(),true)!=int(im.job.size()))throw std::runtime_error("incomplete assignment");
    std::vector<std::vector<unsigned>> parents(im.job.size());
    for(unsigned g=0;g<im.job.size();g++)for(unsigned i=im.sp[g];i<im.sp[g+1];i++)parents.at(im.si[i]).push_back(g);
    std::mutex lock;std::condition_variable changed;std::vector<bool> done(im.job.size());
    std::array<std::thread,8> workers;std::array<Counters,8> stats{};
    for(int p=0;p<8;p++)workers[p]=std::thread([&,p]{
        Transfer tx;
        for(auto g:queue[p]){
            {std::unique_lock wait(lock);changed.wait(wait,[&]{
                return std::all_of(parents[g].begin(),parents[g].end(),[&](auto i){return done[i];});});}
            execute(im,g,[&](Op op){replay_tile(tx,op,stats[p]);});
            {std::lock_guard write(lock);done[g]=true;}changed.notify_all();
        }
    });
    Counters total;
    for(int i=0;i<8;i++){workers[i].join();total.tiles+=stats[i].tiles;total.ops+=stats[i].ops;total.cmds+=stats[i].cmds;}
    size_t bad=im.compare(argv[2]);
    std::printf("M9_PLAN_%s owners=8 parents=%zu tiles=%zu source_commands=%zu column_ops=%zu words=%zu mismatches=%zu\n",
                bad?"FAIL":"PASS",im.job.size(),total.tiles,total.cmds,total.ops,4*im.lane[0].size(),bad);
    return bad!=0;
}

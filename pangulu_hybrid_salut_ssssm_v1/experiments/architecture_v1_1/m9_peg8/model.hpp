// M9 parent-task lowering. Storage and scalar formats match the board flat image.
#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace m9 {
using U=uint32_t; using Word=uint64_t; using Descriptor=std::array<U,10>;
using Mask=std::array<Word,64>;
constexpr Word all=~Word(0);
inline bool tiny(float f){return std::fabs(f)<1.e-30f;}
inline float inverse(float v,float eps){return 1.f/(std::fabs(v)<=eps?eps:v);}
template<class F> void bits(Word mask,F visit){while(mask){int i=std::countr_zero(mask);mask&=mask-1;visit(i);}}
struct Tile {
    Mask mask{};
    float v[64][64]{}; // column, row
};
struct Matrix {
    int rows=0,cols=0,nr=0,nc=0;
    std::vector<std::unique_ptr<Tile>> tiles;
    Matrix()=default;
    Matrix(int h,int w):rows(h),cols(w),nr((h+63)/64),nc((w+63)/64),tiles(nr*nc){}
    Tile* get(int r,int c) const{return tiles[r*nc+c].get();}
    Tile& ensure(int r,int c){auto& t=tiles[r*nc+c];if(!t)t=std::make_unique<Tile>();return *t;}
};
struct Image {
    std::vector<Descriptor> desc,job; std::vector<U> sp,si,ptr,pk;
    std::array<std::vector<Word>,4> lane; std::vector<Matrix> matrices;
    template<class T> static void read(std::istream& f,T* p,size_t n){
        if(!f.read(reinterpret_cast<char*>(p),n*sizeof(T)))throw std::runtime_error("truncated image");
    }
    template<class T> static void vec(std::istream& f,std::vector<T>& v){
        Word n;read(f,&n,1);if(n>(1ull<<27))throw std::runtime_error("image length");
        v.resize(n);read(f,v.data(),n);
    }
    template<class F> void entries(unsigned mid,F visit){
        const auto& d=desc[mid];for(U c=0;c<d[1];c++) {
            U count=ptr[d[4]+c+1]-ptr[d[4]+c];
            for(U q=0;q<count;q++){Word& word=lane[q%4][d[8]+pk[d[6]+c]+q/4]; visit(c,U(word),word);}
        }
    }
    explicit Image(const std::string& path){
        std::ifstream f(path,std::ios::binary);load(f);
    }
    explicit Image(std::istream& f){load(f);}
    void load(std::istream& f){
        U h[9];read(f,h,9);
        if(h[0]!=1346520641 || h[1]!=2)throw std::runtime_error("flat image version");
        vec(f,desc);vec(f,job);vec(f,sp);vec(f,si);vec(f,ptr);vec(f,pk);for(auto& l:lane)vec(f,l);
        if(desc.size()!=h[6] || job.size()!=h[7] || sp.size()!=job.size()+1 || sp.back()!=si.size())throw std::runtime_error("DAG shape");
        for(U id=0;id<desc.size();id++){
            const auto& d=desc[id];auto& m=matrices.emplace_back(d[0],d[1]);
            entries(id,[&](U c,U r,Word& w){
                if(r>=d[0])throw std::runtime_error("CSC row");
                auto& t=m.ensure(r/64,c/64);t.mask[c%64]|=Word(1)<<(r%64);
                t.v[c%64][r%64]=std::bit_cast<float>(U(w>>32));
            });
        }
    }
    void collect_factors(){
        for(U id=0;id<desc.size();id++)entries(id,[&](U c,U r,Word& w){
            U b=std::bit_cast<U>(matrices[id].get(r/64,c/64)->v[c%64][r%64]);w=(Word(b)<<32)|r;
        });
    }
    size_t compare(const std::string& path){
        std::ifstream f(path,std::ios::binary);return compare(f);
    }
    size_t compare(std::istream& f){
        collect_factors();size_t bad=0;
        for(auto& l:lane){std::vector<Word> gold(l.size());read(f,gold.data(),gold.size());
            for(size_t i=0;i<l.size();i++)if(l[i]!=gold[i]){if(bad<4)std::fprintf(stderr,"word %zu got %016lx expected %016lx\n",i,l[i],gold[i]);bad++;}
        }
        if(f.peek()!=EOF)throw std::runtime_error("gold length");
        return bad;
    }
};
// Each command below fits one PEG. Lower and upper may name independent tiles.
struct Op {unsigned kind;Tile *a,*l,*u;int rows,cols;float eps;bool guarded=false;unsigned target_id=0;};
inline Word below(int k){return (all<<k)<<1;}
inline Word active_rows(const Op& o,int k,int j){
    Word m=o.kind==2?o.a->mask[k]:o.l->mask[k];
    return o.kind>=2?m&o.a->mask[j]:m&below(k);
}
inline void evaluate(const Op& o){
    Tile& a=*o.a;
    int nk=o.kind==3?64:o.kind==1?o.rows:o.cols;
    for(int k=0;k<nk;k++){
        if(o.kind==0 || o.kind==2){
            if(o.kind==2 && !a.mask[k])continue;
            float d=inverse(o.kind==0?a.v[k][k]:o.u->v[k][k],o.eps);
            Word m=o.kind==0?(o.l->mask[k]&below(k)):a.mask[k];
            bits(m,[&](int r){a.v[k][r]*=d;if(o.kind==0)o.l->v[k][r]=a.v[k][r];});
            if(o.kind==0)o.l->v[k][k]=1;
        }
        for(int base=0;base<o.cols;base+=4){
            Word remaining[4]{};float broadcast[4]{};
            for(int pe=0;pe<4;pe++){
                int j=base+pe;
                if(j>=o.cols || ((o.kind==0 || o.kind==2) && j<=k))continue;
                float scalar;
                if(o.kind>=2){
                    if(!(o.u->mask[j]&(Word(1)<<k)))continue;
                    scalar=o.u->v[j][k];if(o.guarded && tiny(scalar))continue;
                }else{
                    scalar=a.v[j][k];if(tiny(scalar))continue;
                    if(o.kind==1){
                        float d=o.l->v[k][k];if(tiny(d))throw std::runtime_error("GESSM diagonal");
                        if(d!=1.f){scalar/=d;a.v[j][k]=scalar;}if(tiny(scalar))continue;
                    }
                }
                broadcast[pe]=scalar;remaining[pe]=active_rows(o,k,j);
            }
            const float* src=o.kind==2?a.v[k]:o.l->v[k];
            while(remaining[0]|remaining[1]|remaining[2]|remaining[3]){
                for(int pe=0;pe<4;pe++)if(remaining[pe]){
                    for(int bank=0;bank<4;bank++){
                        Word candidates=remaining[pe]&(0x1111111111111111ull<<bank);
                        if(!candidates)continue;
                        int r=std::countr_zero(candidates);
                        float product=src[r]*broadcast[pe];a.v[base+pe][r]-=product;
                        remaining[pe]&=~(Word(1)<<r);
                    }
                }
            }
        }
    }
    if(o.kind==0)for(int j=0;j<o.cols;j++)bits(o.u->mask[j],[&](int r){o.u->v[j][r]=a.v[j][r];});
}
inline void project(Tile& dst,const Tile& src){
    for(int j=0;j<64;j++)bits(dst.mask[j],[&](int r){dst.v[j][r]=src.v[j][r];});
}
template<class Schedule> void lower_tiles(Image& im,unsigned gid,Schedule& schedule){
    auto emit=[&](Op op){schedule.issue(op);};
    auto q=im.job.at(gid);auto& a=im.matrices[q[1]];auto& l=im.matrices[q[2]];auto& u=im.matrices[q[3]];
    unsigned op=q[0];float eps=std::bit_cast<float>(q[9]);
    const int h=q[6],n=q[7],inner=q[8],nr=(h+63)/64,nc=(n+63)/64;
    if(h<1 || n<1 || h>a.rows || n>a.cols || inner<1 || inner>2048)
        throw std::runtime_error("parent extents");
    Matrix scratch(h,n);
    Matrix& w=(op<2)?scratch:a;
    if(op==0){
        for(int i=0;i<nr;i++)for(int j=0;j<nc;j++){
            auto at=a.get(i,j),lt=l.get(i,j),ut=u.get(i,j);
            if(!(at || lt || ut))continue;
            auto& t=w.ensure(i,j);if(at)t=*at;
            for(int c=0;c<64;c++)t.mask[c]|=(lt?lt->mask[c]:0)|(ut?ut->mask[c]:0);
        }
    }
    if(op==1){
        // Forward reachability preserves intermediate rows even outside the output CSC.
        for(int j=0;j<nc;j++)for(int c=0;c<64;c++){
            for(int i=0;i<nr;i++)if(auto t=a.get(i,j);t && t->mask[c]){
                auto& to=w.ensure(i,j);to.mask[c]=t->mask[c];
                bits(t->mask[c],[&](int r){to.v[c][r]=t->v[c][r];});
            }
            for(int k=0;k<h;k++)if(auto t=w.get(k/64,j);t && (t->mask[c]>>(k%64)&1)){
                for(int i=k/64;i<nr;i++)if(auto left=l.get(i,k/64)){
                    Word m=left->mask[k%64];if(i==k/64)m&=below(k%64);
                    if(m)w.ensure(i,j).mask[c]|=m;
                }
            }
        }
    }
    // A dependency trace needs the persistent input tile behind each private scratch tile.
    if constexpr(requires { schedule.bind_workspace(w,a); }){
        if(op<2)schedule.bind_workspace(w,a);
    }
    auto height=[&](int i){return std::min(64,h-i*64);};
    auto width=[&](int j){return std::min(64,n-j*64);};
    auto update=[&](int i,int j,Tile* left,Tile* right,bool guard){
        Tile* t=w.get(i,j);if(!t || !left || !right)return;
        // Exact structural intersection. Identity tiles already have the current image.
        bool work=false;
        for(int c=0;c<64 && !work;c++)if(t->mask[c])bits(right->mask[c],[&](int k){work|=(left->mask[k]&t->mask[c])!=0;});
        if(work)emit(Op{3,t,left,right,height(i),width(j),eps,guard,unsigned(i*nc+j)});
    };
    if(op==3){
        for(int i=0;i<nr;i++)for(int j=0;j<nc;j++)for(int s=0;s<(inner+63)/64;s++)update(i,j,l.get(i,s),u.get(s,j),false);
        schedule.finish();
        return;
    }
    auto copy=[&](Tile& dst,const Tile& src){schedule.before_copy(dst,src);project(dst,src);};
    for(int s=0;s<(op==2?nc:nr);s++){
        if(op==0)emit(Op{0,&w.ensure(s,s),&l.ensure(s,s),&u.ensure(s,s),height(s),width(s),eps});
        if(op<=1){
            for(int j=op==0?s+1:0;j<nc;j++)if(auto t=w.get(s,j)){
                emit(Op{1,t,l.get(s,s),nullptr,height(s),width(j),eps});
                if(op==0){if(auto out=u.get(s,j))copy(*out,*t);}
                else if(auto out=a.get(s,j))copy(*out,*t);
            }
        }
        if(op==0 || op==2){
            for(int i=op==0?s+1:0;i<nr;i++)if(auto t=w.get(i,s)){
                if(op==0){auto out=l.get(i,s);if(!out)continue;copy(*out,*t);t=out;}
                emit(Op{2,t,nullptr,u.get(s,s),height(i),width(s),eps,op==0});
            }
        }
        for(int i=op==2?0:s+1;i<nr;i++)for(int j=op==1?0:s+1;j<nc;j++){
            Tile* left=op==2?a.get(i,s):l.get(i,s);
            Tile* right=op==1?w.get(s,j):u.get(s,j);
            update(i,j,left,right,op<=1);
        }
    }
    schedule.finish();
}

template<class Emit> struct ImmediateSchedule {
    Emit& emit;
    void issue(Op o){emit(o);}
    void before_copy(Tile&,const Tile&){}
    void finish(){}
};
template<class Emit> void execute(Image& im,unsigned gid,Emit emit){
    ImmediateSchedule<Emit> schedule{emit};
    lower_tiles(im,gid,schedule);
}
}

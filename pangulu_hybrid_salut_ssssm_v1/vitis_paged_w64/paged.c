#include "paged.h"
#include <string.h>

/* PBFA v2 little endian, lengths are uint64_t, records are 10 words. */
static int count(Reader rd,void *ctx,uint32_t cap,uint32_t *n){
    uint64_t v;if(rd(ctx,&v,8)||v>cap)return -1;*n=(uint32_t)v;return 0;
}
int load_image(Image *p, Reader rd,void *ctx,Allocator alloc){
    uword h[9],len;
    if(rd(ctx,h,sizeof h)||h[0]!=0x50424641||h[1]!=2||!h[2]||!h[3]||h[3]>DIM||
       !h[6]||h[6]>7264||!h[7]||h[7]>37085||h[8]>97729)return -1;
    p->n=h[2];p->nb=h[3];p->nm=h[6];p->nt=h[7];p->ne=h[8];
#define EXACT(n) (count(rd,ctx,(n),&len)||len!=(n))
#define ALLOC(field,n) ((field)=alloc((size_t)((n)?(n):1)*sizeof(*(field))))
    if(EXACT(p->nm)||!ALLOC(p->desc,p->nm))return -2;
    for(uword i=0;i<p->nm;i++){memset(p->desc[i],0,64);if(rd(ctx,p->desc[i],40))return -3;}
    if(EXACT(p->nt)||!ALLOC(p->task,p->nt)||rd(ctx,p->task,40UL*p->nt))return -4;
    if(EXACT(p->nt+1)||!ALLOC(p->sp,p->nt+1)||rd(ctx,p->sp,4UL*(p->nt+1))||
       EXACT(p->ne)||!ALLOC(p->si,p->ne)||(p->ne&&rd(ctx,p->si,4UL*p->ne)))return -5;
    if(count(rd,ctx,PTR_CAP,&p->np)||!ALLOC(p->ptr,p->np)||rd(ctx,p->ptr,4UL*p->np)||
       count(rd,ctx,PTR_CAP,&p->nk)||!ALLOC(p->pack,p->nk)||rd(ctx,p->pack,4UL*p->nk))return -6;
    for(int l=0;l<4;l++){
        if(count(rd,ctx,LANE_CAP,&len)||(l&&p->nl!=len))return -7;
        p->nl=len;if(!ALLOC(p->lane[l],len)||rd(ctx,p->lane[l],8UL*len))return -8;
    }
    if(p->sp[0]||p->sp[p->nt]!=p->ne)return -9;
    uword *deg=alloc(4UL*p->nt);if(!deg)return -10;memset(deg,0,4UL*p->nt);
    for(uword t=0;t<p->nt;t++){
        const uword *q=p->task[t];
        if(p->sp[t]>p->sp[t+1]||p->sp[t+1]>p->ne||q[0]>3||q[1]>=p->nm||
           q[2]>=p->nm||q[3]>=p->nm||deg[t]!=q[5])return -11;
        for(int i=6;i<=8;i++)if(!q[i]||q[i]>p->nb)return -12;
        for(uword j=p->sp[t];j<p->sp[t+1];j++){
            uword dst=p->si[j];if(dst<=t||dst>=p->nt)return -13;deg[dst]++;
        }
    }
    for(uword m=0;m<p->nm;m++){
        const uword *d=p->desc[m];
        if(!d[0]||d[0]>DIM||!d[1]||d[1]>DIM||d[5]!=d[1]+1||d[7]!=d[5]||
           d[3]!=d[9]||(uint64_t)d[4]+d[5]>p->np||(uint64_t)d[6]+d[7]>p->nk||
           (uint64_t)d[8]+d[9]>p->nl)return -14;
        const uword *ptr=p->ptr+d[4], *pk=p->pack+d[6];
        if(ptr[0]||pk[0]||ptr[d[1]]!=d[2]||pk[d[1]]!=d[3])return -15;
        for(uword j=0;j<d[1];j++){
            uword nn=ptr[j+1]-ptr[j],nw=pk[j+1]-pk[j];
            if(ptr[j+1]<ptr[j]||pk[j+1]<pk[j]||nn>d[0]||nw!=(nn+3)/4||nw>COL)return -16;
            for(uword k=0;k<nn;k++)
                if((uword)p->lane[k%4][d[8]+pk[j]+k/4]>=d[0])return -17;
        }
    }
    return 0;
}
int make_window(Window *w,const Image *p,uword base){
    if(base>=p->nt)return -1;
    w->nt=p->nt-base<W?p->nt-base:W;w->nm=w->ne=0;w->sp[0]=0;
    memset(w->field[8],0,sizeof w->field[8]);
    for(uword i=0;i<w->nt;i++){
        const uword *q=p->task[base+i];w->field[0][i]=q[0];
        for(uword k=1;k<=3;k++){
            uword m=0;while(m<w->nm&&w->ids[m]!=q[k])m++;
            if(m==w->nm){if(m==M)return -2;w->ids[m]=q[k];memcpy(w->desc[m],p->desc[q[k]],64);w->nm++;}
            w->field[k][i]=m;
        }
        for(int k=4;k<=7;k++)w->field[k][i]=q[k+2];
        for(uword j=p->sp[base+i];j<p->sp[base+i+1];j++){
            uword dst=p->si[j]-base;if(dst>=w->nt)continue;
            if(w->ne==E)return -3;
            w->si[w->ne++]=dst;w->field[8][dst]++;
        }
        w->sp[i+1]=w->ne;
    }
    return 0;
}

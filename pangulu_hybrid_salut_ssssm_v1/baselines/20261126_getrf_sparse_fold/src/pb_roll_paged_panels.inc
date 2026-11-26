// Included inside the streamed LU build after the column transport helpers.
// Same column loops in host CSim and hardware; only transport differs.
struct pb_panel_column { pb_hls_lword v[4][PB_ROLL_TILE_LANE_CAP]; };
struct pb_panel_fifo {
    unsigned pe;
    hls::stream<pb_pool_pkt> &req, &rsp;
#if defined(PB_ROLL_BUSY_TIMER) && defined(PB_ROLL_DONE_ARBITER) && !defined(PB_ROLL_DONE_NO_ACK)
    hls::stream<pb_roll_busy_control> &busy_control;
#endif
    unsigned load(unsigned id,const unsigned *p,const unsigned *k,unsigned col,
                  pb_panel_column &buf,unsigned &n,pb_hls_u64 &bytes) {
        unsigned words;
        PB_ROLL_BUSY_MARK(PB_ROLL_BUSY_POOL);
        unsigned status=pb_roll_fetch_column(pe,id,p,k,col,buf.v[0],buf.v[1],buf.v[2],buf.v[3],
            req,rsp,bytes,n,words);
        PB_ROLL_BUSY_MARK(PB_ROLL_BUSY_COMPUTE);
        return status;
    }
    unsigned store(unsigned id,const unsigned *k,unsigned col,const pb_panel_column &buf,pb_hls_u64 &bytes) {
        PB_ROLL_BUSY_MARK(PB_ROLL_BUSY_COMMIT);
        unsigned status=pb_roll_commit_column(pe,id,k,col,k[col+1]-k[col],buf.v[0],buf.v[1],buf.v[2],buf.v[3],req,rsp,bytes);
        PB_ROLL_BUSY_MARK(PB_ROLL_BUSY_COMPUTE);
        return status;
    }
};
#ifndef __SYNTHESIS__
struct pb_panel_host {
    const pb_global_matrix_desc *desc;
    pb_hls_lword *v[4];
    unsigned load(unsigned id,const unsigned *p,const unsigned *k,unsigned col,
                  pb_panel_column &buf,unsigned &n,pb_hls_u64 &bytes) {
        const auto &d=desc[id];
        if(col>=d.cols || k[col+1]<k[col] || k[col+1]>d.lane_length)return PB_HLS_BAD_PATTERN;
        unsigned words=k[col+1]-k[col]; n=p[col+1]-p[col];
        if(words>PB_ROLL_TILE_LANE_CAP || n>4*words)return PB_HLS_BAD_SIZE;
        for(unsigned i=0;i<words;++i)for(unsigned l=0;l<4;++l)
            buf.v[l][i]=v[l][d.lane_offset+k[col]+i];
        bytes+=32ULL*words;return PB_HLS_OK;
    }
    unsigned store(unsigned id,const unsigned *k,unsigned col,const pb_panel_column &buf,pb_hls_u64 &bytes) {
        const unsigned words=k[col+1]-k[col];
        for(unsigned i=0;i<words;++i)for(unsigned l=0;l<4;++l)
            v[l][desc[id].lane_offset+k[col]+i]=buf.v[l][i];
        bytes+=32ULL*words;return PB_HLS_OK;
    }
};
#endif
#ifdef PB_GESSM_COLUMN_PREFETCH
// The scatter process does not touch the pool. There is exactly one outstanding
// pool consumer even when the two processes overlap. No speculative commit.
static void pb_rhs_scatter(const pb_panel_column &cur,unsigned n,unsigned rows,
                           float *acc,float delta[4][PB_HLS_MAX_N],unsigned &status){
#pragma HLS INLINE off
    for(unsigned r=0;r<rows;++r){
#pragma HLS PIPELINE II=1
        acc[r]=0;
        for(unsigned s=0;s<4;++s){
#pragma HLS UNROLL
            delta[s][r]=0;
        }
    }
    status=PB_HLS_OK;
    for(unsigned q=0;q<n;++q){
        auto z=cur.v[q%4][q/4];unsigned r=pb_roll_lword_row(z);
        if(r<rows)acc[r]=pb_roll_lword_value(z);
        else status=PB_HLS_BAD_PATTERN;
    }
}
template<class Pool>
static void pb_rhs_fetch_next(Pool &pool,unsigned id,const unsigned *ap,const unsigned *ak,
                              unsigned col,unsigned cols,pb_panel_column &next,unsigned &n,
                              pb_hls_u64 &bytes,unsigned &status){
#pragma HLS INLINE off
    n=0;bytes=0;status=PB_HLS_OK;
    if(col<cols)status=pool.load(id,ap,ak,col,next,n,bytes);
}
template<class Pool>
static void pb_rhs_prepare(Pool &pool,unsigned id,const unsigned *ap,const unsigned *ak,
                           unsigned next_col,unsigned cols,pb_panel_column &next,unsigned &next_n,
                           pb_hls_u64 &bytes,unsigned &fetch_status,const pb_panel_column &cur,
                           unsigned n,unsigned rows,float *acc,float delta[4][PB_HLS_MAX_N],
                           unsigned &scatter_status){
#pragma HLS INLINE off
#ifndef PB_GESSM_SERIAL_PREPARE
#pragma HLS DATAFLOW
#endif
    pb_rhs_fetch_next(pool,id,ap,ak,next_col,cols,next,next_n,bytes,fetch_status);
    pb_rhs_scatter(cur,n,rows,acc,delta,scatter_status);
}
#endif
template<bool SS,class Pool>
static unsigned pb_roll_paged_panel_task(const pb_global_worker_cmd &c, Pool &pool,
    const unsigned *ap,const unsigned *ak,const unsigned *lp,const unsigned *lk,
    const unsigned *up,const unsigned *uk,pb_hls_u64 &rb,pb_hls_u64 &wb){
    if(!c.a_rows||!c.a_cols||!c.shared_dim||c.a_rows>PB_HLS_MAX_N||
       c.a_cols>PB_HLS_MAX_N||c.shared_dim>PB_HLS_MAX_N||
       (!SS && c.shared_dim!=c.a_rows))return PB_HLS_BAD_SIZE;
    pb_panel_column primary,l,u;
#pragma HLS ARRAY_PARTITION variable=primary.v complete dim=1
#pragma HLS ARRAY_PARTITION variable=l.v complete dim=1
#pragma HLS ARRAY_PARTITION variable=u.v complete dim=1
    float acc[PB_HLS_MAX_N], delta[4][PB_HLS_MAX_N];
#pragma HLS ARRAY_PARTITION variable=delta complete dim=1
#ifdef PB_GESSM_COLUMN_PREFETCH
    unsigned next_col=0,saved_n=0;
    // u is unused by GESSM. Keep static RAM identities at DATAFLOW boundaries
    // (2022.2 cannot disaggregate a runtime-selected reference to a column).
#endif
    for(unsigned col=0;col<c.a_cols;++col){
        unsigned an=0,un=0;
        unsigned st=PB_HLS_OK;
#ifdef PB_GESSM_COLUMN_PREFETCH
        pb_panel_column &a=primary;
        if(!SS && col<next_col)continue;
        if(!SS && ap[col]==ap[col+1] && ak[col]==ak[col+1])continue;
        if(!SS && saved_n){
            an=saved_n;
            for(unsigned w=0;w<ak[col+1]-ak[col];++w){
#pragma HLS PIPELINE II=1
                for(unsigned lane=0;lane<4;++lane){
#pragma HLS UNROLL
                    primary.v[lane][w]=u.v[lane][w];
                }
            }
        }
        else
#else
        pb_panel_column &a=primary;
#endif
        st=pool.load(c.a_matrix,ap,ak,col,a,an,rb);
        if(st!=PB_HLS_OK)return st;
        if(!an)continue;
        if(an>c.a_rows)return PB_HLS_BAD_PATTERN;
#ifdef PB_GESSM_COLUMN_PREFETCH
        if(!SS){
            next_col=col+1;
            while(next_col<c.a_cols && ap[next_col]==ap[next_col+1] &&
                  ak[next_col]==ak[next_col+1])++next_col;
            pb_hls_u64 bytes;unsigned scatter_status;
            pb_rhs_prepare(pool,c.a_matrix,ap,ak,next_col,c.a_cols,u,saved_n,
                bytes,st,a,an,c.a_rows,acc,delta,scatter_status);
            rb+=bytes;if(st)return st;if(scatter_status)return scatter_status;
        }else
#endif
        {
        if(!SS)for(unsigned r=0;r<c.a_rows;++r){
            acc[r]=0;for(unsigned s=0;s<4;++s)delta[s][r]=0;
        }
        for(unsigned q=0;q<an;++q){
            auto z=a.v[q%4][q/4];unsigned r=pb_roll_lword_row(z);
            if(r>=c.a_rows)return PB_HLS_BAD_PATTERN;
            acc[SS?q:r]=pb_roll_lword_value(z);
        }
        }
        if(SS){st=pool.load(c.u_matrix,up,uk,col,u,un,rb);if(st)return st;}
        for(unsigned t=0;t<(SS?un:c.a_rows);++t){
            unsigned k=t;float x;
            if(SS){auto z=u.v[t%4][t/4];k=pb_roll_lword_row(z);x=pb_roll_lword_value(z);}
            else {x=pb_roll_acc_get(acc,delta[0],delta[1],delta[2],delta[3],k);
                if(x<1e-30f&&x>-1e-30f)continue;}
            if(k>=c.shared_dim)return PB_HLS_BAD_PATTERN;
            unsigned ln;st=pool.load(c.l_matrix,lp,lk,k,l,ln,rb);if(st)return st;
            if(SS){
                pb_paged_ss_update(an,ln,a.v[0],a.v[1],a.v[2],a.v[3],
                    l.v[0],l.v[1],l.v[2],l.v[3],x,c.a_rows,acc);
            }else {
                if(!ln||pb_roll_lword_row(l.v[0][0])!=k)return PB_HLS_BAD_PATTERN;
                float diag=pb_roll_lword_value(l.v[0][0]);
                if(diag<1e-30f&&diag>-1e-30f)return PB_HLS_BAD_PATTERN;
                if(diag!=1.0f)x/=diag;
                acc[k]=x;for(unsigned s=0;s<4;++s)delta[s][k]=0;
                if(x<1e-30f&&x>-1e-30f)continue;
                for(unsigned w=0;w<(ln+3)/4;++w){
                    for(unsigned s=0;s<4;++s){
#pragma HLS UNROLL
                        if(4*w+s && 4*w+s<ln){
                            auto z=l.v[s][w];unsigned r=pb_roll_lword_row(z);
                            if(r>=c.a_rows)return PB_HLS_BAD_PATTERN;
                            delta[s][r]-=pb_roll_lword_value(z)*x;
                        }
                    }
                }
            }
        }
        for(unsigned q=0;q<an;++q){
            auto &z=a.v[q%4][q/4];unsigned r=pb_roll_lword_row(z);
            z=pb_roll_lword_with_value(z,SS?acc[q]:pb_roll_acc_get(acc,delta[0],delta[1],delta[2],delta[3],r));
        }
        st=pool.store(c.a_matrix,ak,col,a,wb);if(st)return st;
    }
    return PB_HLS_OK;
}

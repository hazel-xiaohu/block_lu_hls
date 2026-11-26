#include "paged.h"
#include "ff.h"
#include "xil_cache.h"
#include "xtime_l.h"
#include "xpb_hybrid_parallel4x4_rolling.h"
#include <stdio.h>
#include <string.h>

#define IP(name) XPb_hybrid_parallel4x4_rolling_##name
static Window win __attribute__((aligned(64)));
static Image im;
static FATFS fs;
static FIL file;
static XPb_hybrid_parallel4x4_rolling hw;
static uint64_t gold[1024] __attribute__((aligned(64)));
extern char _end[];
#define DDR_BEGIN ((uintptr_t)0x10000000)
#define DDR_END   ((uintptr_t)0x70000000)
static uintptr_t next=DDR_BEGIN;
static void *reserve(size_t n){
    uintptr_t a=(next+63)&~(uintptr_t)63;
    if(a>DDR_END||n>DDR_END-a)return NULL;
    next=a+n;return (void *)a;
}
static int read_sd(void *ctx,void *p,size_t len){
    while(len){UINT n=len>1048576?1048576:(UINT)len,got=0;
        if(f_read(ctx,p,n,&got)!=FR_OK||got!=n)return -1;
        p=(char*)p+n;len-=n;
    }return 0;
}
static int fail(const char *stage,int rc){
    printf("PB_PAGED_ERROR stage=%s rc=%d\r\n",stage,rc);return 1;
}
static void set_pool(void){
    IP(Set_ptr_pool_count)(&hw,im.np);IP(Set_pack_pool_count)(&hw,im.nk);
    IP(Set_lane_pool_count)(&hw,im.nl);
    IP(Set_ptr_pool)(&hw,(uintptr_t)im.ptr);IP(Set_pack_ptr_pool)(&hw,(uintptr_t)im.pack);
    Xil_DCacheFlushRange((UINTPTR)im.ptr,4UL*im.np);
    Xil_DCacheFlushRange((UINTPTR)im.pack,4UL*im.nk);
#define LANE(i) IP(Set_lane##i##_pool)(&hw,(uintptr_t)im.lane[i]); \
    Xil_DCacheFlushRange((UINTPTR)im.lane[i],8UL*im.nl)
    LANE(0);LANE(1);LANE(2);LANE(3);
#undef LANE
}
static void submit(void){
    Xil_DCacheFlushRange((UINTPTR)&win,sizeof win);
    IP(Set_task_count)(&hw,win.nt);IP(Set_edge_count)(&hw,win.ne);IP(Set_matrix_count)(&hw,win.nm);
#define SET(k,f) IP(Set_##k)(&hw,(uintptr_t)(win.f))
    SET(task_kind,field[0]);SET(task_a_matrix,field[1]);SET(task_l_matrix,field[2]);
    SET(task_u_matrix,field[3]);SET(task_a_rows,field[4]);SET(task_a_cols,field[5]);
    SET(task_shared_dim,field[6]);SET(task_pivot_eps,field[7]);SET(dependency_count,field[8]);
    SET(successor_ptr,sp);SET(successor_idx,si);SET(matrix_desc_words,desc);
#undef SET
    IP(Start)(&hw);
}
static int compare(void){
    FRESULT fr=f_open(&file,"0:/pb_gold.bin",FA_READ);
    if(fr==FR_NO_FILE){puts("PB_PAGED_REFERENCE NOT_CHECKED (no pb_gold.bin)");return 0;}
    if(fr!=FR_OK||(uint64_t)f_size(&file)!=32ULL*im.nl)return fail("reference_file",fr);
    uint64_t bad=0;
    for(unsigned l=0;l<4;l++){
        Xil_DCacheInvalidateRange((UINTPTR)im.lane[l],8UL*im.nl);
        for(unsigned i=0;i<im.nl;){unsigned n=im.nl-i;if(n>1024)n=1024;
            if(read_sd(&file,gold,n*8))return fail("reference_read",-1);
            for(unsigned j=0;j<n;j++)bad+=gold[j]!=im.lane[l][i+j];
            i+=n;
        }
    }
    f_close(&file);
    printf("PB_PAGED_REFERENCE words=%llu mismatches=%llu %s\r\n",
        4ULL*im.nl,(unsigned long long)bad,bad?"FAIL":"PASS");
    return bad!=0;
}
int main(void){
    puts("PB_PAGED_START NB_MAX=2048 window=64 words_per_lane_per_column=512");
    if((uintptr_t)_end>=DDR_BEGIN)return fail("ddr_overlap",-1);
    IP(Config) *cfg=IP(LookupConfig)(0);
    if(!cfg||IP(CfgInitialize)(&hw,cfg)!=XST_SUCCESS)return fail("ip_init",-1);
    int rc=f_mount(&fs,"0:",1);if(rc)return fail("mount",rc);
    rc=f_open(&file,"0:/pb_flat.bin",FA_READ);if(rc)return fail("flat_open",rc);
    rc=load_image(&im,read_sd,&file,reserve);
    if(!rc&&f_tell(&file)!=f_size(&file))rc=-18;
    f_close(&file);if(rc)return fail("flat_preflight",rc);
    printf("PB_PAGED_INPUT n=%u nb=%u matrices=%u tasks=%u edges=%u ddr_bytes=%lu\r\n",
        im.n,im.nb,im.nm,im.nt,im.ne,(unsigned long)(next-DDR_BEGIN));
    set_pool();
    unsigned completed=0,windows=0;uint64_t ticks=0;
    for(unsigned base=0;base<im.nt;base+=W){
        if((rc=make_window(&win,&im,base)))return fail("make_window",rc);
        XTime a,b;XTime_GetTime(&a);submit();
        while(!IP(IsDone)(&hw)){
            XTime_GetTime(&b);if(b-a>(uint64_t)COUNTS_PER_SECOND*1800){
                printf("PB_TIMEOUT base=%u\r\n",base);return fail("window_timeout",-1);
            }
        }
        XTime_GetTime(&b);ticks+=b-a;
        unsigned issued=IP(Get_issued_count)(&hw),done=IP(Get_completed_count)(&hw);
        unsigned status=IP(Get_status)(&hw),errors=IP(Get_protocol_errors)(&hw);
        printf("PB_PAGED_WINDOW base=%u tasks=%u issued=%u completed=%u status=%u errors=%u\r\n",
               base,win.nt,issued,done,status,errors);
        if(status||errors||issued!=win.nt||done!=win.nt)return fail("window_result",-1);
        /* All MMIO sampling and UART output follow the end timestamp and
         * precede the next Start. Counters describe this launch, not the batch. */
        printf("PB_M9_DIAG base=%u tasks=%u submit_wait_ms=%.6f makespan_cycles=%llu"
               " max_inflight=%u max_lu_inflight=%u max_ssssm_inflight=%u"
               " panel_cache_hits=%u panel_cache_misses=%u"
               " pool_read_bytes=%llu pool_write_bytes=%llu"
               " worker_read_bytes=%llu worker_write_bytes=%llu bank_conflict_count=%llu\r\n",
               base,win.nt,(double)(b-a)*1000/COUNTS_PER_SECOND,
               (unsigned long long)IP(Get_makespan_cycles)(&hw),
               IP(Get_max_inflight)(&hw),IP(Get_max_lu_inflight)(&hw),IP(Get_max_ssssm_inflight)(&hw),
               IP(Get_panel_cache_hits)(&hw),IP(Get_panel_cache_misses)(&hw),
               (unsigned long long)IP(Get_ddr_read_bytes)(&hw),(unsigned long long)IP(Get_ddr_write_bytes)(&hw),
               (unsigned long long)IP(Get_total_read_bytes)(&hw),(unsigned long long)IP(Get_total_write_bytes)(&hw),
               (unsigned long long)IP(Get_pool_bank_conflict_cycles)(&hw));
        completed+=done;windows++;
    }
    printf("PB_PAGED_EXEC_DONE windows=%u completed=%u submit_wait_ms=%.3f\r\n",
          windows,completed,(double)ticks*1000/COUNTS_PER_SECOND);
    return compare();
}

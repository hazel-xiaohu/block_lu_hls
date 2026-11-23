#include "dag_compute_probe.h"
#include "hybrid_worker_pool.h"
#define DAG_PR_IMPL(p) _Pragma(#p)
#define DAG_PR(p) DAG_PR_IMPL(p)
#define DAG_MEM(p,n) DAG_PR(HLS interface ap_memory port=p depth=n latency=1)
#define DAG_RAM(p) DAG_MEM(p##ptr,DAG_PTR) DAG_MEM(p##pack,DAG_PTR) DAG_MEM(p##0,DAG_LANE) DAG_MEM(p##1,DAG_LANE) DAG_MEM(p##2,DAG_LANE) DAG_MEM(p##3,DAG_LANE)
#define DAG_VALUES(p) p##ptr,p##pack,p##0,p##1,p##2,p##3
extern "C" pb_hls_u32 pb_dag_compute_probe(pb_hls_u32 kind,pb_hls_u32 rows,pb_hls_u32 cols,pb_hls_u32 shared,float eps,
                                             DAG_OPERAND(a),DAG_OPERAND(l),DAG_OPERAND(u)){
    DAG_RAM(a) DAG_RAM(l) DAG_RAM(u)
    pb_hls_u32 status=~0u;
    pb_hybrid_worker_dispatch(kind==3?4:0,kind,DAG_VALUES(a),DAG_VALUES(l),DAG_VALUES(u),rows,cols,shared,eps,status);
    return status;
}

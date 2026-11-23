#pragma once
#include "pb_csc_kernels.h"
#include "dag_probe_shape.h"
#define DAG_OPERAND(p) const pb_hls_u32 p##ptr[DAG_PTR],const pb_hls_u32 p##pack[DAG_PTR],pb_hls_lword p##0[DAG_LANE],pb_hls_lword p##1[DAG_LANE],pb_hls_lword p##2[DAG_LANE],pb_hls_lword p##3[DAG_LANE]
extern "C" pb_hls_u32 pb_dag_compute_probe(pb_hls_u32 kind,pb_hls_u32 rows,pb_hls_u32 cols,pb_hls_u32 shared,float eps,
                                             DAG_OPERAND(a),DAG_OPERAND(l),DAG_OPERAND(u));

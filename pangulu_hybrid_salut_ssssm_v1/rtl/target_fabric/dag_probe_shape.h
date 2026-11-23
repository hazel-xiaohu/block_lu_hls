#pragma once
// The compact 510-task fixture and the full NB=512 fixture use separate probes.
#ifdef PB_DAG_FULL_NB512
#define DAG_PTR 513
#define DAG_LANE 1024
#define DAG_TX 80
#else
#define DAG_PTR 33
#define DAG_LANE 64
#define DAG_TX 510
#endif

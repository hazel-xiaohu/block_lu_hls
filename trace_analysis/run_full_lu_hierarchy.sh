#!/usr/bin/env bash
set -euo pipefail
trace_root=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
matrix=${1:-"$trace_root/input/Zd_Jac3_db_after_symbolic.mtx"}
block_size=${2:-512}
capacities=${3:-32K,64K,128K,256K,512K,1M,2M,4M,8M,16M}
line_bytes=${5:-64}
local_bytes=${6:-16K}
output=${4:-"$trace_root/outputs/full_lu_fixed_total_b${block_size}_local${local_bytes}"}
bash "$trace_root/run_full_lu_inplace_pilot.sh" \
  "$matrix" "$block_size" "$capacities" "$output" "$line_bytes" OC,SN,SL,BRJ "$local_bytes"

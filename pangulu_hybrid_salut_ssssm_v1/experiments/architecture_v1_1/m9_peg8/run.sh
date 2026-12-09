#!/usr/bin/env bash
set -eo pipefail
here=$(cd "$(dirname "$0")" && pwd)
if [[ ${1:-} == auto ]]; then
    shift
    exec bash "$here/../auto_residency/run.sh" "$@"
elif [[ -d ${1:-} ]]; then
    exec bash "$here/../auto_residency/run.sh" "$@"
fi
repo=$(cd "$here/../../.." && pwd)
fac=$repo/experiments/architecture_v1_1/peg_factors
gs=$repo/experiments/architecture_v1_1/peg_gessm
base=$repo/baselines/peg_4x4_source64_20261203
ref=$repo/baselines/architecture_v1.0
sd=${M9_SD:-$repo/artifacts/compact_lu/gessm_stage3/products8/direct_base/banks8/shared4/short_forward/source_residency/getrf_skip_clear/scale8_write4/board150/delivery/sd_M9}
sd=$(realpath "$sd")
if [[ -n $FACTOR_HLS ]]; then FACTOR_HLS=$(realpath "$FACTOR_HLS"); fi
if [[ -n $TSTRF_HLS ]]; then TSTRF_HLS=$(realpath "$TSTRF_HLS"); fi
(cd "$base" && sha256sum --strict -c --quiet SHA256SUMS)
(cd "$ref" && sha256sum --strict -c --quiet SHA256SUMS)
work_root=$(realpath "${M9_WORK_ROOT:-/tmp}")
w=$(mktemp -d "$work_root/m9-peg8.XXXXXXXX")
echo "$w"
cd "$w"
mode=${1:-3}
case $mode in 0|1|2|3|4|pair);; *) echo "expected XSim mode 0, 1, 2, 3, 4 or pair" >&2; exit 2;; esac
source "${XILINX_SETTINGS:-/output/xilinx_compat/xilinx_compat.sh}"
export FACTOR_SRC="$fac" FROZEN_DMA_HLS="$base/hls"
if [[ -z $FACTOR_HLS ]]; then vitis_hls -f "$fac/synth_store.tcl" >factor_hls.log 2>&1; FACTOR_HLS=$w; fi
if [[ -z $TSTRF_HLS ]]; then vitis_hls -f "$fac/synth_tstrf.tcl" >tstrf_hls.log 2>&1; TSTRF_HLS=$w; fi
export PYTHONDONTWRITEBYTECODE=1
python3 "$here/graph.py" "$sd/pb_flat.bin"
g++ -std=c++20 -O2 -ffp-contract=off -pthread -fPIC -shared "$here/service.cpp" -o m9.so
fixed=$TSTRF_HLS/tstrf_dma/sol/syn/verilog
rtl=$base/rtl
cp "$rtl"/dma/*.dat "$fixed"/*.dat .
xvlog --sv -i "$rtl" "$rtl/block_task_pkg.sv" "$gs"/{gessm_step,gessm_divider}.sv "$fac"/{panel_step,peg_source_load,peg_lane,peg,ssssm_memory_control,ssssm_memory_tile}.sv "$here"/{dag_dispatch,peg_link,shared_pool,parent_input_stage,cluster,tb,pool_tb,ownership_tb,input_stage_tb}.sv "$rtl"/ip/*.v "$ref"/rtl/ip/*fdiv*.v "$rtl"/dma/*.v "$fixed"/*.v "$FACTOR_HLS"/factor_store/sol/syn/verilog/*.v "$XILINX_VIVADO/data/verilog/src/glbl.v" >compile.log 2>&1
python3 -c 'print("7ffffff\n"*8 + format((511<<18)|(7<<9),"07x"))' >ownership_test.mem
xelab --timescale 1ns/1ps work.ownership_tb -s ownership_test >ownership_elab.log 2>&1
xsim ownership_test --runall --log ownership.log >ownership.console 2>&1
rg -q '^M9_OWNER_PASS' ownership.log
xelab --timescale 1ns/1ps work.input_stage_tb -s input_stage_test >input_stage_elab.log 2>&1
xsim input_stage_test --runall --log input_stage.log >input_stage.console 2>&1
rg -q '^M9_INPUT_STAGE_PASS' input_stage.log
xelab --timescale 1ns/1ps work.pool_tb -s pool_test >pool_elab.log 2>&1
xsim pool_test --runall --log pool.log >pool.console 2>&1
rg -q '^M9_POOL_PASS' pool.log
xelab --timescale 1ns/1ps --mt 4 -sv_root "$w" -sv_lib m9 -L floating_point_v7_1_15 -L unisims_ver work.tb work.glbl -s cluster >elab.log 2>&1
simulate() {
    local selected_mode=$1 enabled=$2
    LD_PRELOAD="$(g++ -print-file-name=libstdc++.so.6)${LD_PRELOAD:+:$LD_PRELOAD}" xsim cluster --testplusarg "flat=$sd/pb_flat.bin" --testplusarg "gold=$sd/pb_gold.bin" --testplusarg "mode=$selected_mode" --testplusarg "prefetch=$enabled" --runall --log result.log >console.log 2>&1
    rg '^M9_(PREFETCH|WORKER|WORDS|CLUSTER_PASS)' console.log
    rg -q '^M9_CLUSTER_PASS' result.log
    python3 "$here/check.py" "$sd/pb_flat.bin" parents.csv
    ./replay "$sd/pb_flat.bin" "$sd/pb_gold.bin" parents.csv | tee plan_replay.log
}
g++ -std=c++20 -O2 -ffp-contract=off -pthread "$here/replay.cpp" -o replay
if [[ $mode == pair ]]; then
    for enabled in 0 1; do
        simulate 4 "$enabled"
        mkdir "prefetch_$enabled"
        cp {parents,per_parent,per_peg,prefetch_trace}.csv {console,plan_replay}.log "prefetch_$enabled/"
    done
    python3 "$here/compare_prefetch.py" "$w"
else
    simulate "$mode" "${M9_PREFETCH:-1}"
fi

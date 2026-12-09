#!/usr/bin/env bash
set -eo pipefail
src=$(cd "$(dirname "$0")" && pwd)
repo=$(realpath "$src/../../..")
sd=$(realpath "${1:?input directory containing pb_flat.bin and pb_gold.bin}")
out=$(realpath -m "${2:?simulation output directory}")
pegs=${AUTO_PEGS:-8}
mode=${AUTO_MODE:-2}
case $pegs in 2|4|8);;*) exit 2;;esac
case $mode in 0|1|2);;*) exit 2;;esac
mkdir -p "$out"
cd "$out"
base="$repo/baselines/peg_4x4_source64_20261203/rtl"
ref="$repo/baselines/architecture_v1.0/rtl"
work="$repo/artifacts/architecture_v1_1"
dma="$work/gid284_full_csc44_verified/io/sol/syn/verilog"
fixed="$work/m9_peg8/build_ip/tstrf_dma/sol/syn/verilog"
factor="$work/m9_peg8/build_ip/factor_store/sol/syn/verilog"
g="$src/../m9_peg8";fac="$src/../peg_factors";gs="$src/../peg_gessm"
source /output/xilinx_compat/xilinx_compat.sh
python3 "$src/graph.py" "$sd/pb_flat.bin"
profile_args=()
if [[ -n ${AUTO_PROFILE_GID:-} ]]; then
    profile_args+=("$AUTO_PROFILE_GID")
fi
python3 "$src/prepare.py" "$repo" "${profile_args[@]}"
if [[ ${AUTO_SPARSE_LOAD:-0} == 1 ]]; then
    python3 "$src/sparse_load/integrate.py" "$dma"
    dma="$PWD/sparse_dma"
fi
if [[ ${AUTO_GESSM_STREAM:-0} == 1 ]]; then
    [[ ${AUTO_SPARSE_LOAD:-0} == 1 ]] || { echo "GESSM stream requires the sparse DMA build" >&2; exit 2; }
    python3 "$src/gessm_stream_load/integrate.py"
fi
factor_rtl=("$factor"/*.v)
if [[ ${AUTO_FACTOR_COMMIT:-1} == 1 ]]; then
    python3 "$src/factor_commit/integrate.py"
    factor_rtl=("$src/factor_commit/factor_stream_writer.sv")
fi
shared_rtl=()
if [[ ${AUTO_SHARED_COMMIT:-1} == 1 ]]; then
    python3 "$src/shared_commit/integrate.py" "$dma" "$fixed"
    shared_rtl=(shared_io/*.v)
fi
if [[ ${PEG_BOARD_SOURCE_TRACE:-0} == 1 ]]; then
    sed -i "/for(genvar p=0;p<P;p++)begin: driver/r $src/source_banks/issue_probe.svh" tb.sv
fi
g++ -std=c++20 -O2 -ffp-contract=off -pthread -shared -fPIC -I. -I"$src" -I"$g" service.cpp -o m9.so
cp "$dma"/*.dat "$fixed"/*.dat .
board_defs=()
factor_rtl_src="$fac"
gessm_rtl_src="$gs"
compute_rtl=peg.sv
if [[ ${PEG_BOARD_ROW_RAM:-0} == 1 && ${PEG_BOARD_SYNC_BANKS:-1} == 1 ]]; then
    python3 "$src/source_banks/integrate.py" "$PWD/source_banks_rtl" "$PWD/peg.sv"
    factor_rtl_src="$PWD/source_banks_rtl"
    gessm_rtl_src="$factor_rtl_src"
    compute_rtl="$factor_rtl_src/peg.sv"
    board_defs+=("$src/source_banks/source_banks.sv")
fi
if [[ ${PEG_BOARD_DDR_SOURCE:-0} == 1 ]]; then board_defs+=("$src/../peg_board/peg_source_ddr.sv"); fi
if [[ ${PEG_BOARD_ROW_RAM:-0} == 1 ]]; then board_defs+=(-d PEG_BOARD_ROW_RAM); fi
xvlog --sv "${board_defs[@]}" -d AUTO_PEGS="$pegs" -d AUTO_PARENTS="$(wc -l <m9_parents.mem)" -i "$base" "$base/block_task_pkg.sv" "$gessm_rtl_src/gessm_step.sv" "$gs/gessm_divider.sv" "$factor_rtl_src"/{panel_step,peg_source_load}.sv "$fac/peg_lane.sv" "$src/../gid284_source_cache44/source_row_cache.sv" "$compute_rtl" ssssm_memory_control.sv ssssm_memory_tile.sv dag_dispatch.sv "$src/resident_dispatch.sv" peg_link.sv "$g"/{shared_pool,parent_input_stage}.sv cluster.sv tb.sv "$base"/ip/*.v "$ref"/ip/*fdiv*.v "$dma"/*.v "$fixed"/*.v "${shared_rtl[@]}" "${factor_rtl[@]}" "$XILINX_VIVADO/data/verilog/src/glbl.v" >compile.log 2>&1
xelab --timescale 1ns/1ps --mt 4 -sv_root "$PWD" -sv_lib m9 -L floating_point_v7_1_15 -L unisims_ver work.tb work.glbl -s cluster >elab.log 2>&1
LD_PRELOAD="$(g++ -print-file-name=libstdc++.so.6)${LD_PRELOAD:+:$LD_PRELOAD}" xsim cluster --runall --testplusarg "flat=$sd/pb_flat.bin" --testplusarg "gold=$sd/pb_gold.bin" --testplusarg "mode=$mode" --testplusarg "prefetch=${M9_PREFETCH:-1}" --log result.log >console.log 2>&1
rg '^M9_WORDS .*mismatches=0$' console.log
rg '^M9_CLUSTER_PASS' console.log

python3 "$src/graph.py" "$sd/pb_flat.bin" parents.csv | tee dag_audit.log
if [[ -n ${AUTO_PROFILE_GID:-} ]]; then
    if [[ -n ${AUTO_PROFILE_TILE:-} ]]; then
        rg '^GESSM_IMAGE_PASS ' console.log
        rg '^GESSM_LOAD_CHECK ' console.log
        exit 0
    fi
    python3 "$src/summarize_profile.py" "$out" "$AUTO_PROFILE_GID"
    if [[ ${AUTO_LOAD_TIMELINE:-0} == 1 && $AUTO_PROFILE_GID == 284 ]]; then
        python3 "$src/summarize_load_timeline.py" "$out" "$work/auto_residency/group_overlap_gid284"
    fi
fi

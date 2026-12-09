#!/usr/bin/env bash
set -eo pipefail
src=$(cd "$(dirname "$0")" && pwd)
root=$(realpath "$src/../../../..")
hw=$(realpath "${1:?prepared board build}")
input=$(realpath "${2:?directory with pb_flat.bin and pb_gold.bin}")
sim=$(realpath -m "${3:?simulation work directory}")
mkdir -p "$sim";cd "$sim"
source /output/xilinx_compat/xilinx_compat.sh
a="$src/../.."; abi="$a/auto_residency"
base="$root/baselines/peg_4x4_source64_20261203/rtl"
fixed="$root/artifacts/architecture_v1_1/m9_peg8/build_ip/tstrf_dma/sol/syn/verilog"
python3 "$src/sim_shell.py" "$hw/project/peg4_system.gen/sources_1/bd/p15_shell/hdl/p15_shell_wrapper.v" >p15_shell.sv
python3 "$abi/graph.py" "$input/pb_flat.bin"
g++ -std=c++20 -O2 -ffp-contract=off -fPIC -shared -pthread -I"$hw" -I"$abi" -I"$a/m9_peg8" "$src/sim_service.cpp" -o board.so
cp "$hw/sparse_dma"/*.dat "$fixed"/*.dat .
xvlog --sv -d PEG_BOARD_ROW_RAM -d PEG_BOARD_RUNTIME_DAG -i "$base" \
 "$base/block_task_pkg.sv" "$abi/source_banks/source_banks.sv" "$hw/source_banks_rtl/gessm_step.sv" \
 "$a/peg_gessm/gessm_divider.sv" "$hw/source_banks_rtl"/{panel_step,peg_source_load}.sv \
 "$a/peg_factors/peg_lane.sv" "$a/gid284_source_cache44/source_row_cache.sv" "$hw/source_banks_rtl/peg.sv" \
 "$hw"/{ssssm_memory_control,ssssm_memory_tile,dag_dispatch}.sv "$abi/resident_dispatch.sv" \
 "$hw/peg_link.sv" "$a/m9_peg8"/{shared_pool,parent_input_stage}.sv "$hw/cluster.sv" \
 "$src/.."/{peg_board_control,peg_source_ddr}.sv "$hw/peg_cluster_mem.sv" "$src"/descriptor_*.sv \
 "$hw/peg4_p15.sv" p15_shell.sv "$base"/ip/*.v "$root"/baselines/architecture_v1.0/rtl/ip/*fdiv*.v \
 "$hw/sparse_dma"/*.v "$fixed"/*.v "$hw/shared_io"/*.v "$abi/factor_commit/factor_stream_writer.sv" \
 "$XILINX_VIVADO/data/verilog/src/glbl.v" >compile.log 2>&1
xelab --timescale 1ns/1ps --mt 4 -sv_root "$PWD" -sv_lib board -L floating_point_v7_1_15 -L unisims_ver work.peg4_p15 work.glbl -s board >elab.log 2>&1
LD_PRELOAD="$(g++ -print-file-name=libstdc++.so.6)${LD_PRELOAD:+:$LD_PRELOAD}" xsim board --runall --testplusarg "flat=$input/pb_flat.bin" --testplusarg "gold=$input/pb_gold.bin" --testplusarg "n=$(wc -l <m9_parents.mem)" >console.log 2>&1
rg '^M9_WORDS .*mismatches=0$|^PEG_BOARD_XSIM_PASS' console.log
rg -q '^PEG_BOARD_XSIM_PASS' console.log

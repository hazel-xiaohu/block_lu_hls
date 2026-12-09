#!/usr/bin/env bash
set -eo pipefail
here=$(cd "$(dirname "$0")" && pwd)
gs=$(cd "$here/../peg_gessm" && pwd)
repo=$(cd "$here/../../.." && pwd)
base=$repo/baselines/peg_4x4_source64_20261203
ref=$repo/baselines/architecture_v1.0
(cd "$base" && sha256sum --strict -c --quiet SHA256SUMS)
(cd "$ref" && sha256sum --strict -c --quiet SHA256SUMS)
work=$(mktemp -d /tmp/peg-factors.XXXXXXXX)
echo "$work"
prebuilt=${1:+$(realpath "$1")}
fixed_prebuilt=${2:+$(realpath "$2")}
cd "$work"
source "${XILINX_SETTINGS:-/output/xilinx_compat/xilinx_compat.sh}"
if [[ -n $prebuilt ]]; then hls=$prebuilt; else
    export FACTOR_SRC="$here"
    vitis_hls -f "$here/synth_store.tcl" >synth.log 2>&1
    hls=$work
fi
if [[ -n $fixed_prebuilt ]]; then fixed=$fixed_prebuilt; else
    export FACTOR_SRC="$here" FROZEN_DMA_HLS="$base/hls"
    vitis_hls -f "$here/synth_tstrf.tcl" >tstrf_synth.log 2>&1
    fixed=$work
fi
fixed_rtl=$fixed/tstrf_dma/sol/syn/verilog
cp "$fixed_rtl"/*.dat .
tar xzf "$base/vectors/gid15.tar.gz"; tar xzf "$ref/vectors/factors.tar.gz"
PYTHONDONTWRITEBYTECODE=1 PYTHONPATH="$gs:$base/planner" python3 "$here/panel_vectors.py"
cp "$base"/rtl/dma/*.dat .
patch -o source_model.svh "$base/tb/source_model.svh" "$gs/source_model.svh.patch"
patch -o gs_tb.sv "$base/tb/memory_tb.sv" "$gs/memory_tb.sv.patch"
patch -o memory_tb.sv gs_tb.sv "$here/panel_tb.patch"
rtl=$base/rtl
xvlog --sv -i "$work" -i "$here" -i "$rtl" -d PEG_COUNT=4 "$rtl/block_task_pkg.sv" "$gs"/{gessm_step,gessm_divider}.sv "$here"/{panel_step,peg_source_load,peg_lane,peg,ssssm_memory_control,ssssm_memory_tile}.sv memory_tb.sv "$rtl"/ip/*.v "$ref"/rtl/ip/*fdiv*.v "$rtl"/dma/*.v "$fixed_rtl"/*.v "$hls"/factor_store/sol/syn/verilog/*.v "$XILINX_VIVADO/data/verilog/src/glbl.v" >compile.log 2>&1
xelab --timescale 1ns/1ps --mt off -L floating_point_v7_1_15 -L unisims_ver work.memory_tb work.glbl -s snapshot >elab.log 2>&1
for mode in baseline load_only commit_only both_io bad_csc fixed_alias fixed_read_error fixed_write_error edge_suite copy inplace fail_l fail_u; do
    plus=()
    case $mode in baseline|load_only|commit_only|both_io) plus=(--testplusarg short_suite);; esac
    xsim snapshot "${plus[@]}" --testplusarg "$mode" --testplusarg latency=8 --testplusarg gap=1 --runall --log "$mode.log" >"$mode.console" 2>&1
    rg '^MEMORY_INTEGRATION_XSIM PASS' "$mode.log"
done
python3 "$gs/check.py" "$base" "$work" "$work/results"
python3 "$here/check.py" "$work" "$work/results" "$repo/artifacts/architecture_v1_1/peg_gessm"

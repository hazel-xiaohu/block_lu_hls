#!/usr/bin/env bash
set -eo pipefail
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../../.." && pwd)
base=$repo/baselines/peg_4x4_source64_20261203
ref=$repo/baselines/architecture_v1.0
(cd "$base" && sha256sum --strict -c --quiet SHA256SUMS)
(cd "$ref" && sha256sum --strict -c --quiet SHA256SUMS)
work=$(mktemp -d "${1:-/tmp}/peg-gessm.XXXXXXXX")
echo "$work"
cd "$work"
source "${XILINX_SETTINGS:-/output/xilinx_compat/xilinx_compat.sh}"
tar xzf "$base/vectors/gid15.tar.gz"
tar xzf "$ref/vectors/factors.tar.gz"
PYTHONDONTWRITEBYTECODE=1 PYTHONPATH="$base/planner" python3 "$here/vectors.py"
cp "$base"/rtl/dma/*.dat .
for f in source_model.svh memory_tb.sv; do patch -o "$f" "$base/tb/$f" "$here/$f.patch"; done
rtl=$base/rtl
xvlog --sv -i "$work" -i "$rtl" -d PEG_COUNT=4 "$rtl/block_task_pkg.sv" "$rtl/peg_source_load.sv" "$here"/{gessm_step,gessm_divider,peg_lane,peg,ssssm_memory_control,ssssm_memory_tile}.sv memory_tb.sv "$rtl"/ip/*.v "$ref"/rtl/ip/*fdiv*.v "$rtl"/dma/*.v "$XILINX_VIVADO/data/verilog/src/glbl.v" >compile.log 2>&1
xelab --timescale 1ns/1ps --mt off -L floating_point_v7_1_15 -L unisims_ver work.memory_tb work.glbl -s snapshot >elab.log 2>&1
for mode in copy inplace; do
    xsim snapshot --testplusarg "$mode" --testplusarg latency=8 --testplusarg gap=1 --runall --log "$mode.log" >"$mode.console" 2>&1
    rg '^MEMORY_INTEGRATION_XSIM PASS' "$mode.log"
done
python3 "$here/check.py" "$base" "$work" "$work/results"

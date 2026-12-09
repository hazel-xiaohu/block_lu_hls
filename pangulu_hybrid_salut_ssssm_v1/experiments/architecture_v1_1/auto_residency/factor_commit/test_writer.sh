#!/usr/bin/env bash
set -eo pipefail
src=$(cd "$(dirname "$0")" && pwd)
mkdir -p "${1:?simulation output directory}"
cd "$1"
source /output/xilinx_compat/xilinx_compat.sh
xvlog --sv "$src/factor_stream_writer.sv" "$src/writer_tb.sv" >compile.log 2>&1
xelab --timescale 1ns/1ps work.writer_tb -s writer >elab.log 2>&1
xsim writer --runall >console.log 2>&1
test "$(rg -c '^WRITER_PASS ' console.log)" = 5
rg '^WRITER_PASS ' console.log

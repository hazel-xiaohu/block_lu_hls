#!/usr/bin/env bash
# Usage: build_core.sh OUTPUT [memory [2|4|8] | worker | board].
# The board system has four PEGs. The default memory-only OOC array has eight.
set -eo pipefail
src=$(cd "$(dirname "$0")" && pwd)
root=$(realpath "$src/../../..")
out=$(realpath -m "${1:?synthesis output directory}")
target=${2:-memory}
case $target in memory|worker|board) ;; *) echo "expected memory, worker or board" >&2; exit 2 ;; esac
synth_args=("$target")
if [[ $# -ge 3 ]]; then
    if [[ $target != memory || ! $3 =~ ^(2|4|8)$ || $# != 3 ]]; then
        echo "expected memory followed by 2, 4 or 8 PEGs" >&2
        exit 2
    fi
    synth_args+=("$3")
fi
mkdir -p "$out"
cd "$out"
source /output/xilinx_compat/xilinx_compat.sh
abi="$src/../auto_residency"
python3 "$abi/prepare.py" "$root"
python3 "$abi/sparse_load/integrate.py" "$root/artifacts/architecture_v1_1/gid284_full_csc44_verified/io/sol/syn/verilog"
python3 "$abi/gessm_stream_load/integrate.py"
python3 "$abi/factor_commit/integrate.py"
fixed="$root/artifacts/architecture_v1_1/m9_peg8/build_ip/tstrf_dma/sol/syn/verilog"
python3 "$abi/shared_commit/integrate.py" "$PWD/sparse_dma" "$fixed"
export PEG_BOARD_SYNC_BANKS=${PEG_BOARD_SYNC_BANKS:-1}
if [[ $PEG_BOARD_SYNC_BANKS == 1 ]]; then
    python3 "$abi/source_banks/integrate.py" "$out/source_banks_rtl" "$out/peg.sv"
fi
if [[ $target != worker ]]; then
    python3 "$src/export_core.py" . peg_cluster_mem.sv --source-ddr
fi
if [[ $target == board ]]; then
    if [[ ! -f ./project/peg4_system.xpr ]]; then
        vivado -mode batch -nojournal -log shell.log -source "$src/create_p15_shell.tcl" -tclargs "$out/project"
    fi
    python3 "$src/p15/system_top.py" "$out" "$out/project/peg4_system.gen/sources_1/bd/p15_shell/hdl/p15_shell_wrapper.v"
fi
vivado -mode batch -nojournal -log core.log -source "$src/tile_ooc.tcl" -tclargs "${synth_args[@]}"

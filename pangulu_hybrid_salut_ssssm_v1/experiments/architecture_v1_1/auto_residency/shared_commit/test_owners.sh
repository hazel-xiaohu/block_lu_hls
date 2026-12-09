#!/usr/bin/env bash
# A/B replay of both HLS callers on the same PEG, with the existing CSC/ACK scoreboard.
# Usage: bash test_owners.sh OUTPUT_DIR
set -eo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(realpath "$here/../../../..")
fac="$root/experiments/architecture_v1_1/peg_factors"
gs="$fac/../peg_gessm"
base="$root/baselines/peg_4x4_source64_20261203"
ref="$root/baselines/architecture_v1.0/rtl"
fixed="$root/artifacts/architecture_v1_1/m9_peg8/build_ip/tstrf_dma/sol/syn/verilog"
factor="$root/artifacts/architecture_v1_1/m9_peg8/build_ip/factor_store/sol/syn/verilog"
out=$(realpath -m "${1:?output directory}")
mkdir -p "$out"
source /output/xilinx_compat/xilinx_compat.sh
for version in separate shared; do
    mkdir -p "$out/$version"
    cd "$out/$version"
    tar xzf "$base/vectors/gid15.tar.gz"
    tar xzf "$root/baselines/architecture_v1.0/vectors/factors.tar.gz"
    PYTHONDONTWRITEBYTECODE=1 PYTHONPATH="$gs:$base/planner" python3 "$fac/panel_vectors.py"
    python3 "$here/fill_case.py"
    # Alternate owners without reset. Include dense/empty TSTRF, GETRF L/U,
    # and a real sparse SSSSM. Keep independent vectors (no chained inputs).
    awk '($2==101||$2==102||$2==109||$2==105||$2==100||$2==150130||$2==150994||$2==160001){print}' io_cases.txt >selected.txt
    awk '($2==112||$2==113){print}' edge_cases.txt >>selected.txt
    awk '{row[$2]=$0} END{n=split("101 102 109 105 160001 100 113 112 150130 150994",ids);
        for(i=1;i<=n;i++){if(!(ids[i] in row))exit 1;print row[ids[i]]}}' selected.txt >io_cases.txt
    patch -o source_model.svh "$base/tb/source_model.svh" "$gs/source_model.svh.patch"
    patch -o gs_tb.sv "$base/tb/memory_tb.sv" "$gs/memory_tb.sv.patch"
    patch -o memory_tb.sv gs_tb.sv "$fac/panel_tb.patch"
    sed -i 's/allow_fill=id==83 || id==85;/allow_fill=id==83 || id==85 || id==160001;/' memory_tb.sv
    cp "$fac/ssssm_memory_tile.sv" .
    cp "$base"/rtl/dma/*.dat "$fixed"/*.dat .
    extra=()
    if [[ $version == shared ]]; then
        python3 "$here/integrate.py" "$base/rtl/dma" "$fixed"
        extra=(shared_io/*.v)
        # Check that the actual shared HLS instance accepted each call.
        sed -i '/^endmodule/i\    always @(posedge clk) if (!rst \&\& tile.commit_ap_start \&\& tile.commit_ap_ready) $display("COMMIT_ACCEPT gid=%0d fixed=%0d", id, tile.fixed_dma);' memory_tb.sv
    fi
    xvlog --sv -i "$PWD" -i "$fac" -i "$base/rtl" -d PEG_COUNT=4 "$base/rtl/block_task_pkg.sv" \
        "$gs"/{gessm_step,gessm_divider}.sv "$fac"/{panel_step,peg_source_load,peg_lane,peg,ssssm_memory_control}.sv \
        ssssm_memory_tile.sv memory_tb.sv "$base"/rtl/ip/*.v "$ref"/ip/*fdiv*.v "$base"/rtl/dma/*.v \
        "$fixed"/*.v "$factor"/*.v "${extra[@]}" "$XILINX_VIVADO/data/verilog/src/glbl.v" >compile.log 2>&1
    xelab --timescale 1ns/1ps --mt 4 -L floating_point_v7_1_15 -L unisims_ver work.memory_tb work.glbl -s owners >elab.log 2>&1
    xsim owners --testplusarg load_only --testplusarg latency=8 --testplusarg gap=1 --runall --log result.log >console.log 2>&1
    rg '^MEMORY_INTEGRATION_XSIM PASS' result.log
    rg '^MEM_RESULT ' result.log >cycles.csv
    xsim owners --testplusarg short_suite --testplusarg both_io --testplusarg latency=8 --testplusarg gap=1 --runall --log compact.log >compact.console 2>&1
    rg '^MEMORY_INTEGRATION_XSIM PASS' compact.log
    rg '^MEM_RESULT ' compact.log >compact.csv
    # Inject SLVERR during each caller's Commit, then reuse the PEG successfully.
    (
        cp io_cases.txt recovery_original.txt
        trap 'cp recovery_original.txt io_cases.txt' EXIT
        awk '$2==102 || $2==109 {$9=4;print} $2==105 || $2==150994 {print}' recovery_original.txt >io_cases.txt
        xsim owners --testplusarg load_only --testplusarg latency=8 --testplusarg gap=1 --runall --log recovery.log >recovery.console 2>&1
        rg '^REJECTED id=102 injection=4 PASS' recovery.log
        rg '^REJECTED id=109 injection=4 PASS' recovery.log
        rg '^MEMORY_INTEGRATION_XSIM PASS' recovery.log
        rg '^MEM_RESULT ' recovery.log >recovery.csv
    )
done
diff -u "$out/separate/cycles.csv" "$out/shared/cycles.csv"
diff -u "$out/separate/compact.csv" "$out/shared/compact.csv"
diff -u "$out/separate/recovery.csv" "$out/shared/recovery.csv"
for owner in 0 1; do rg "^COMMIT_ACCEPT .*fixed=$owner$" "$out/shared/result.log"; done

#!/usr/bin/env bash
# Frozen NB16 golden vectors, subset numerical RTL, then two identical fabric replays.
set -eo pipefail
root="$(cd "$(dirname "$0")" && pwd)"
if [[ -f /output/xilinx_compat/xilinx_compat.sh ]]; then
  source /output/xilinx_compat/xilinx_compat.sh
fi
set -u
src="$root/rtl/target_fabric"
base="$root/artifacts/rolling_top1024_nb16"
art="$root/artifacts/target_fabric"
old="$art/compute510.6aNZ9urC"
ref="$art/dag510.xiOhvcVF"
export PB_GESSM_EXPERIMENT="${PB_GESSM_EXPERIMENT:-0}"
case "$PB_GESSM_EXPERIMENT" in 0|1|2|3|4) ;; *) exit 2;; esac
run="$(mktemp -d "$art/gessm_v${PB_GESSM_EXPERIMENT}_510.XXXXXXXX")"
echo "Experiment: $run"
cd "$run"
trap 'echo FAILED line=$LINENO >&2' ERR
ln -s "$old/vectors.bin" vectors.bin
# Manifests from the original machine contain absolute filenames. Check the
# frozen digests against THIS checkout, in the recorded flat/ref/vector order.
mapfile -t digests < <(awk '{print $1}' "$old/inputs.sha256")
[[ ${#digests[@]} == 3 ]]
printf '%s  %s\n' "${digests[0]}" "$base.flat.bin" "${digests[1]}" "$base.ref.bin" "${digests[2]}" vectors.bin | sha256sum -c -
cmp "$old/rtl_latencies.tsv" "$ref/rtl_latencies.tsv"
sha256sum "$base.flat.bin" "$base.ref.bin" vectors.bin "$ref/rtl_latencies.tsv" > inputs.sha256
export PB_TB_GESSM_ONLY=1
unset PB_DAG_FULL_NB512
unset PB_TB_GESSM_DIRECTED
printf 'variant=%s\npredicated_div=%s\n' "$PB_GESSM_EXPERIMENT" "${PB_GESSM_AB_MUX:-0}" > variant.txt
vitis_hls -f "$src/probe.tcl" > probe.log 2>&1
python3 "$src/gessm_empty510.py" merge "$run" "$base.flat.bin" "$ref/rtl_latencies.tsv"
cpu="${PB_CPU_ROOT:-$root/host_adapter/pangulu_cpu}"
if [[ -z "${PB_CPU_ROOT:-}" && ! -f "$cpu/include/pb_block_lu.h" ]]; then
  cpu=/output/block_lu_hls/pangulu_dual_schedule_fpga_v1/03_vitis/pangulu_cpu
fi
hls="${XILINX_HLS:-/output/tools/Xilinx/Vitis_HLS/2022.2}"
extra_flags=()
if [[ ${PB_GESSM_AB_MUX:-0} == 1 ]]; then extra_flags+=(-DPB_GESSM_PREDICATED_DIV); fi
"${CXX:-g++}" "${extra_flags[@]}" -DPB_GESSM_VARIANT="$PB_GESSM_EXPERIMENT" -DPB_DAG_SLOT_REPLAY -std=c++17 -fPIC -O2 -shared -static-libstdc++ -static-libgcc -Wl,-Bsymbolic \
  -I"$cpu/include" -I"$hls/include" -I"$root/hls/src" -I"$root/host_adapter/include" \
  "$src/dag_driver.cpp" "$root/host_adapter/src/pb_mtx_flat_reader.cpp" \
  "$root/hls/src/pb_csc_kernels.cpp" "$root/hls/src/hybrid_worker_pool.cpp" -o dag.so
xvlog -sv "$src/pb_target_axi_bank.sv" "$src/pb_target_fabric.sv" "$src/pb_fabric_dag_dispatch.sv" "$src/tb_dag510.sv"
xelab -mt 2 tb_dag510 -generic_top BANKS=4 -generic_top LU_SLOTS=4 -generic_top FLEX=0 -generic_top MEASURE_SPLIT=1 -sv_root "$run" -sv_lib dag -s h44 > elab.log
for label in baseline optimized; do
  if [[ $label == baseline ]]; then export PB_DAG_LATENCIES="$ref/rtl_latencies.tsv"; else export PB_DAG_LATENCIES="$run/mixed_latencies.tsv"; fi
  xsim h44 -runall -log "$label.log" -testplusarg control=0 -testplusarg "flat=$base.flat.bin" -testplusarg "ref=$base.ref.bin"
  grep -q '^DAG510_PASS banks=4 control=0 issued=510 completed=510' "$label.log"
  mv dag_tasks.csv "tasks_$label.csv"
done
cmp tasks_baseline.csv "$ref/tasks_b4_c0.csv"
python3 "$src/gessm_empty510.py" report "$run" "$base.flat.bin" "$ref/rtl_latencies.tsv"

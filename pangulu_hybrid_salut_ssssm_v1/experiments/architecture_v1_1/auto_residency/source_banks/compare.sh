#!/usr/bin/env bash
# Run inside a Vivado 2022.2 installation using the same board AXI source in both arms.
set -eo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(realpath "$here/../../../..")
out=$(realpath -m "${1:?usage: compare.sh OUTPUT_DIRECTORY [unit|mixed|fixture|m9]}")
test_case=${2:-mixed}
src="$here/.."
artifacts="$root/artifacts/architecture_v1_1"
case $test_case in
    unit)
        mkdir -p "$out/unit"
        cd "$out/unit"
        source /output/xilinx_compat/xilinx_compat.sh
        python3 "$here/integrate.py" rtl "$src/../peg_factors/peg.sv"
        xvlog -sv "$here/source_banks.sv" rtl/peg_source_load.sv "$here/banks_tb.sv"
        xelab banks_tb -s bank_ports
        xsim bank_ports -runall | tee result.log
        rg '^BANKS_PASS' result.log
        exit
        ;;
    mixed) vectors="$artifacts/unified_update_issue";;
    fixture) vectors="$artifacts/auto_residency/vectors";;
    m9) vectors="$artifacts/peg_board/cases/M9";;
    *) echo "unknown case $test_case" >&2; exit 2;;
esac
unset AUTO_PROFILE_GID AUTO_PROFILE_TILE
if [[ $test_case == m9 ]]; then export AUTO_PROFILE_GID=284 AUTO_PROFILE_TILE=50; fi
export AUTO_PEGS=2 AUTO_MODE=2 AUTO_SPARSE_LOAD=1 AUTO_GESSM_STREAM=1 AUTO_FACTOR_COMMIT=1 AUTO_SHARED_COMMIT=1
export PEG_BOARD_DDR_SOURCE=1 PEG_BOARD_ROW_RAM=1 PEG_BOARD_SOURCE_TRACE=1 M9_PREFETCH=1
for banks in 0 1; do
    PEG_BOARD_SYNC_BANKS=$banks bash "$src/run.sh" "$vectors" "$out/$test_case-$banks"
done
old="$out/$test_case-0"
new="$out/$test_case-1"
for p in 0 1; do
    cmp "$old/issue_$p.csv" "$new/issue_$p.csv"
done
awk -F, '$4 ~ /[1-9a-f]/ {issued++} END {exit !issued}' "$old"/issue_*.csv
cmp "$old/parents.csv" "$new/parents.csv"
diff <(rg '^M9_(WORDS|CLUSTER_PASS)' "$old/console.log") <(rg '^M9_(WORDS|CLUSTER_PASS)' "$new/console.log")
echo "PASS $test_case dispatch, issue, lane masks, scale, ACK and golden output"

# GESSM unit diagonal and closed symbolic columns (NB16 ablation)

For a fresh Git checkout, change into `pangulu_hybrid_salut_ssssm_v1` and
unpack the small frozen NB16 fixture once, without overwriting local data:

```bash
tar --skip-old-files -xzf rtl/target_fabric/fixtures/gessm_nb16_inputs.tar.gz
# Source the local Xilinx 2022.2 settings64.sh first (vitis_hls/xsim in PATH).
PB_GESSM_EXPERIMENT=4 bash run_gessm_empty510.sh
```

The archive contains only input vectors, reference data and the frozen
baseline timing/event tables, not a synthesis project or XSIM snapshot.
The published V4 CSVs are in `rtl/target_fabric/results/gessm_v4/`. To
rerun the V3/V4 comparison on a new machine, run the same command with
`PB_GESSM_EXPERIMENT=3` as well and pass the two new run directories to
`report_gessm_full_columns.py` (V3 first).

The ordinary CSC4 API is unchanged. A GESSM submitted with ordinary DAG kind
1 does **not** claim closure. The full row scan remains available even in the
optimized binary. A nonzero diagonal other than +1 still divides; diagonal
placement and near-zero checks still precede the bypass. The general divider
therefore remains in the synthesized core. The unit branch uses the RHS; the
generic division is a separate conditional HLS call. For the preliminary
mux-after-divider control, set `PB_GESSM_AB_MUX=1`. It produced **no** cycle
reduction on the 104 unit-diagonal transactions.

Before using internal worker command `PB_CMD_GESSM_CLOSED` (not a serialized
DAG task kind), the submitting host must verify the *actual pair* of A and L
structures. Use `pb_gessm_prove_closed` in
`host_adapter/include/pb_gessm_closure.hpp`. Each A column must have strictly
ascending unique in-bounds rows. L must be sorted lower triangular, diagonal
first. For every k in a stored A column, all structural destinations below k
in L(:,k) must also be in the same A column. If any test fails, or there is
no certificate, submit ordinary GESSM. Regenerate certificates when either
structure changes (not for value-only updates). This is a structural proof:
numerical zeros and cancellations are never the reason for dropping a row.
The existing clear, numerical small-value test, packed update and writeback
stay in their original order.

The 510-task validation frontend and HLS testbench exercise this opt-in
command. Existing FPGA software/bitstreams are not upgraded. Full 4+4
performance below the probe level is a fabric RTL replay with calibrated
worker delays; host certificate generation is outside its cycle count.

From the project root:

```bash
PB_GESSM_EXPERIMENT=0 bash run_gessm_empty510.sh   # skip empty RHS only
PB_GESSM_EXPERIMENT=1 bash run_gessm_empty510.sh   # bypass divide by +1
PB_GESSM_EXPERIMENT=2 bash run_gessm_empty510.sh   # additionally use certified rows
python3 rtl/target_fabric/report_gessm_ablation.py V0_RUN V1_RUN V2_RUN
```

Replace the three run arguments with the printed directories. Each run checks
the frozen vector hashes; the testbench compares all 256 output lane words
(including padding) at each of 104 transactions. The other 406 latencies are
copied by task ID. The three-way comparison is in `V2_RUN/ablation.csv` and
`V2_RUN/ablation_tasks.csv`. The `baseline` row in each individual
`summary.csv` refers to the older pre-empty-column version: use **ablation.csv**
for incremental effects.

For directed fallback CSim and RTL, use a fresh working directory:

```bash
project=/output/pangulu_hybrid_salut_ssssm_v1
source /output/xilinx_compat/xilinx_compat.sh
cd "$(mktemp -d "$project/artifacts/target_fabric/gessm_directed.XXXXXXXX")"
PB_TB_GESSM_DIRECTED=1 PB_GESSM_EXPERIMENT=2 vitis_hls -f "$project/rtl/target_fabric/probe.tcl"
```

Expected: `GESSM_POLICY_DIRECTED_PASS` at post-check and a Verilog Pass.
Cases include unit/nonunit/zero diagonal, absent or withheld certificates,
and a triangular chain through an unstored intermediate row. The latter must
fall back: silently dropping that row would produce the wrong stored output.

### Paired NB16 results (processed_circuit_1 top-left 1024)

| Mode | k candidates | GESSM cycles (104) | issue to final commit ack (510) |
|---|---:|---:|---:|
| Empty-column fast path (control) | 4240 | 133084 | 328903 |
| Unit-diagonal bypass | 4240 | 122899 | 327583 |
| Bypass + certified active rows | 1458 | 74546 | 312904 |

The 104 TSTRF transactions remain at 67357 cycles. All 104 GESSM tasks
improve with the divide bypass. Going from the bypass to sparse traversal,
77 improve; in the other 27 every nonempty RHS column stores every row, so
the index lookup removes no iterations and costs 17–34 cycles per task.
The kernel numbers come from numerical RTL transactions; the DAG numbers
are 4+4/4-bank fabric RTL replays, not measured board times. Submodule HLS
estimates change from 4834 to 5239 LUTs, with 6 BRAM_18K and 18 DSPs
unchanged. These are not post-route utilization figures.

Results: `artifacts/target_fabric/gessm_v2_510.bnJWzkD3/ablation.csv`
and its sibling `ablation_tasks.csv`.

### V3: sequential k for full RHS columns

The default kernel policy (V3) makes the choice **per column**. Empty columns
still skip; if closure is certified and `0 < col_nnz < a_rows`, k is read
from CSC4. Otherwise the solve visits `0..a_rows-1`. A certified full
column has strictly sorted unique row IDs, so entry d has row d. This only
eliminates k-index reads in the solve, not CSC4 reads during load/writeback.
The generic command does not assume closure, even for sparse columns.

Run from the project root:

```bash
PB_GESSM_EXPERIMENT=3 bash run_gessm_empty510.sh
python3 rtl/target_fabric/report_gessm_full_columns.py V2_RUN V3_RUN
```

Use the paired V2 directory named above and the newly printed V3 directory.
The comparison writes `paired_full_columns.csv` (groups) and
`paired_full_columns_tasks.csv` (task pairs) in V3_RUN. The frozen fixture
has no task containing both full and sparse nonempty columns. The directed
test adds such a task, both with and without certification; run the directed
command above with `PB_GESSM_EXPERIMENT=3`.

Measured V3 run: `artifacts/target_fabric/gessm_v3_510.ziXf36Eb`.
All 104 numerical transactions have **identical** V2/V3 latency: 36087
cycles for the 27 full-only tasks and 38459 for the 77 sparse-only tasks.
48 full columns bypass 768 logical k-index lookups (not DDR byte savings).
First issue to final commit ack remains 312904 cycles. The synthesized
GESSM controller selects k from the counter in state 8 for unindexed scans,
but its in-loop FSM still visits state 9 before state 10 on both paths.
Submodule estimates: 5239 → 5300 LUT, 3530 → 3531 FF, still 18 DSP and
6 BRAM_18K. Directed C/RTL passed all 14 transactions. No bitstream built.

### V4 (opt-in): separate index controllers, shared numerical update

Run `PB_GESSM_EXPERIMENT=4 bash run_gessm_empty510.sh` and
`python3 rtl/target_fabric/report_gessm_full_columns.py V3_RUN V4_RUN`.
For other synthesis entry points set the compile definition
`PB_GESSM_VARIANT=4`. Closure, unit-diagonal fallback, load/clear/writeback
and arithmetic order are unchanged. The two non-pipelined pivot loops are
controlled separately. In V4 generated Verilog the sequential k counter
directly addresses work_even in state 7. The indexed loop reads the CSC4
row in state 35 and drives work_even in state 36. Both loops call the same
update hierarchy; the report script checks the seven relevant instance counts
in the synthesized Verilog (including exactly one of each lane multiplier).

With `gessm_v3_510.ziXf36Eb` vs `gessm_v4_510.LAqs6XPj` (both in
`artifacts/target_fabric/`), every full-only task improves by 16 or 32
cycles; every sparse-only task is unchanged. Total 74546 → 73778 cycles.
Numerical RTL compared 104 × 256 CSC4 words. The 14 directed tests passed in
`gessm_v4_directed.cQpxeHqi`. HLS GESSM estimate (not post-route):
BRAM_18K 6 → 6, DSP 18 → 22, FF 3530 → 4533, LUT 5300 → 6401.
There is no second panel engine: the shared apply submodule was rebound
from one FP subtractor to four (three DSP-based and one fabric-based).

The 4+4/4-bank RTL replay, with the other 406 latencies held fixed, did
not improve: first issue to last commit ack 312904 → 314335 cycles.
Both runs passed all dependencies and frozen-word checks. The compute-only
critical path was unchanged (177279 cycles); the issue order first differs
at position 34, bank conflicts and panel refill bytes changed. Do not sum
bank conflicts as additional makespan. V3 remains the default; no board
image changed.

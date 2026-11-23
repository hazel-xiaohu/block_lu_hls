set dir [file dirname [file normalize [info script]]]
set src [file normalize "$dir/../../hls/src"]
set flags "-I$src -I$dir -DPB_HLS_MAX_N=32 -DPB_ROLL_FLAT_KERNEL_DATAFLOW"
if {[info exists ::env(PB_DAG_FULL_NB512)] && $::env(PB_DAG_FULL_NB512) eq "1"} {
  set flags "-I$src -I$dir -DPB_HLS_MAX_N=512 -DPB_ROLL_FLAT_KERNEL_DATAFLOW -DPB_SSSSM_COLUMN_TILE_VIEW -DPB_DAG_FULL_NB512"
}
if {[info exists ::env(PB_GESSM_EXPERIMENT)]} {
  if {$::env(PB_GESSM_EXPERIMENT) ni {0 1 2 3 4}} { error "invalid GESSM variant" }
  append flags " -DPB_GESSM_VARIANT=$::env(PB_GESSM_EXPERIMENT)"
}
if {[info exists ::env(PB_GESSM_AB_MUX)] && $::env(PB_GESSM_AB_MUX) eq "1"} {
  append flags " -DPB_GESSM_PREDICATED_DIV"
}
open_project probe
set_top pb_dag_compute_probe
foreach f {pb_csc_kernels hybrid_worker_pool} {add_files "$src/$f.cpp" -cflags $flags}
add_files "$dir/dag_compute_probe.cpp" -cflags $flags
set tbflags "$flags -I[file normalize $dir/../../host_adapter/include]"
if {[info exists ::env(PB_TB_GESSM_ONLY)] && $::env(PB_TB_GESSM_ONLY) eq "1"} {
  append tbflags " -DPB_TB_GESSM_ONLY"
}
if {[info exists ::env(PB_TB_GESSM_DIRECTED)] && $::env(PB_TB_GESSM_DIRECTED) eq "1"} {
  add_files -tb "$dir/test_gessm_policy.cpp" -cflags $tbflags
} else {
  add_files -tb "$dir/tb_dag_compute.cpp" -cflags $tbflags
}
open_solution solution1 -flow_target vivado
set_part xczu15eg-ffvb1156-2-i
create_clock -period 10
set vec [file normalize vectors.bin]
csim_design -argv $vec
csynth_design
cosim_design -rtl verilog -tool xsim -trace_level none -argv $vec
exit

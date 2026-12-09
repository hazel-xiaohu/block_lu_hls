set root [file normalize "[file dirname [info script]]/../../.."]
set src $root/experiments/architecture_v1_1
set artifacts $root/artifacts/architecture_v1_1
set tile $artifacts/auto_residency/gessm50_stream_ab/stream
if {[lindex $argv 0] in {memory worker board}} {set tile [pwd]}
set base $root/baselines/peg_4x4_source64_20261203/rtl
set fixed $artifacts/m9_peg8/build_ip/tstrf_dma/sol/syn/verilog
set ips $root/artifacts/persistent_cmd72/hls.8CWCbzHt/hls/solution1/syn/verilog
set board [expr {[lindex $argv 0] eq "board"}]
if {$board} {
    open_project ./project/peg4_system.xpr
    set bd [get_files p15_shell.bd]
    set_property synth_checkpoint_mode None $bd
    generate_target synthesis $bd
} else {create_project -force tile ./project -part xczu15eg-ffvb1156-2-i}
set_property target_language Verilog [current_project]
set_property include_dirs [list $base] [current_fileset]
foreach wrapper [glob $root/baselines/architecture_v1.0/rtl/ip/*.v] {
    source $ips/[file rootname [file tail $wrapper]].tcl
}
read_verilog -sv $base/block_task_pkg.sv
set factor_rtl $src/peg_factors
set gessm_rtl $src/peg_gessm
set compute_rtl $tile
if {[info exists ::env(PEG_BOARD_SYNC_BANKS)] && $::env(PEG_BOARD_SYNC_BANKS) eq "1"} {
    set factor_rtl [file normalize ./source_banks_rtl]
    set gessm_rtl $factor_rtl
    set compute_rtl $factor_rtl
    read_verilog -sv $src/auto_residency/source_banks/source_banks.sv
}
read_verilog -sv $gessm_rtl/gessm_step.sv
read_verilog -sv $src/peg_gessm/gessm_divider.sv
read_verilog -sv $factor_rtl/panel_step.sv
set_property verilog_define PEG_BOARD_ROW_RAM [current_fileset]
read_verilog -sv $factor_rtl/peg_source_load.sv
read_verilog -sv $src/peg_factors/peg_lane.sv
read_verilog -sv $src/gid284_source_cache44/source_row_cache.sv
read_verilog -sv $compute_rtl/peg.sv
foreach name {ssssm_memory_control ssssm_memory_tile} {read_verilog -sv $tile/$name.sv}
read_verilog -sv $src/auto_residency/factor_commit/factor_stream_writer.sv
foreach path [glob $tile/sparse_dma/*.v] {
    if {[file tail $path] in {csc4_scatter.v sparse_column_load.v}} {read_verilog -sv $path} else {read_verilog $path}
}
read_verilog [glob $fixed/*.v]
if {[lindex $argv 0] in {memory worker board}} {read_verilog [glob $tile/shared_io/*.v]}
foreach path [concat [glob $fixed/*.dat] [glob $tile/sparse_dma/*.dat]] {file copy -force $path .}
set f [open tile.xdc w]
puts $f {create_clock -period 6.667 [get_ports clk]}
close $f
if {!$board} {read_xdc tile.xdc}
set_param general.maxThreads 4
set top ssssm_memory_tile
set flatten rebuilt
if {[lindex $argv 0] in {core memory board}} {
    set defs [list PEG_BOARD_ROW_RAM PEG_BOARD_RUNTIME_DAG]
    set_property verilog_define $defs [current_fileset]
    foreach name {peg_link dag_dispatch} {read_verilog -sv ./$name.sv}
    read_verilog -sv $src/auto_residency/resident_dispatch.sv
    foreach name {shared_pool parent_input_stage} {read_verilog -sv $src/m9_peg8/$name.sv}
    read_verilog -sv ./cluster.sv
    if {[lindex $argv 0] in {memory board}} {
        foreach module {peg_board_control peg_source_ddr} {read_verilog -sv $src/peg_board/$module.sv}
        set top peg_cluster_mem
    } else {
        set top peg_cluster_core
    }
    read_verilog -sv ./$top.sv
    set flatten none
}
if {$board} {
    read_verilog -sv [glob $src/peg_board/p15/descriptor_*.sv]
    read_verilog -sv ./peg4_p15.sv
    set_property top peg4_p15 [current_fileset]
    update_compile_order -fileset sources_1
    source $src/peg_board/p15/implement.tcl
    return
}
set array_args {}
set pegs [lindex $argv 1]
if {$pegs ne ""} {
    if {$top ne "peg_cluster_mem" || $pegs ni {2 4 8}} {error "Invalid array configuration"}
    set array_args [list -generic P=$pegs]
}
if {[lindex $argv 0] eq "worker"} {
    synth_design -mode out_of_context -top $top -flatten_hierarchy none -directive RuntimeOptimized
} else {
    synth_design -mode out_of_context -top $top -flatten_hierarchy $flatten {*}$array_args
}
report_utilization -file tile_area.rpt
report_utilization -hierarchical -file tile_hierarchy.rpt
set unresolved [get_cells -hier -filter {IS_BLACKBOX == 1}]
if {[llength $unresolved]} {error "Unresolved FPGA logic: $unresolved"}
if {$pegs ne ""} {
    set workers [get_cells -hier -filter {REF_NAME =~ ssssm_memory_tile*}]
    if {[llength $workers] != $pegs} {error "Expected $pegs PEGs, found $workers"}
    puts "PEG_ARRAY_SYNTH workers=$workers count=[llength $workers] blackboxes=[llength $unresolved]"
}
write_checkpoint -force tile.dcp
if {$pegs ne ""} {
    report_drc -checks [get_drc_checks UTLZ-*] -file capacity.rpt
    report_timing_summary -delay_type max -file synth_timing.rpt
}

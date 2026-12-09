set_param general.maxThreads 8
synth_design -top peg4_p15 -part xczu15eg-ffvb1156-2-i -flatten_hierarchy rebuilt
set unresolved [get_cells -hier -filter {IS_BLACKBOX==1}]
if {[llength $unresolved]} {error "Unresolved board logic: $unresolved"}
report_utilization -file system_synth_area.rpt
write_checkpoint -force system_synth.dcp
opt_design
report_drc -checks [get_drc_checks UTLZ-*] -file system_capacity.rpt
if {[info exists ::env(PEG_BOARD_REFERENCE_DCP)]} {
    set incr_options {}
    if {[info exists ::env(PEG_BOARD_FORCE_REUSE)] && $::env(PEG_BOARD_FORCE_REUSE) eq "1"} {
        set incr_options {-force_incr}
    }
    read_checkpoint -incremental {*}$incr_options $::env(PEG_BOARD_REFERENCE_DCP)
}
place_design
write_checkpoint -force system_placed.dcp
phys_opt_design
route_design
write_checkpoint -force system_routed.dcp
report_timing_summary -delay_type min_max -file system_timing.rpt
report_route_status -file system_route.rpt
report_drc -file system_drc.rpt
report_utilization -file system_area.rpt
if {![report_route_status -boolean_check ROUTED_FULLY]} {error "Incomplete board route"}
set exporter [file join [file dirname [file normalize [info script]]] export_routed.tcl]
close_project
source $exporter

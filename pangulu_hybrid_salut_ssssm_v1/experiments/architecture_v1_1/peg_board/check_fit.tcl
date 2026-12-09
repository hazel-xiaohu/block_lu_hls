# Apply the real target part's placement capacity checks to the synthesized array.
open_checkpoint tile.dcp
set capacity_checks [get_drc_checks -quiet UTLZ-*]
if {[llength $capacity_checks]} {report_drc -checks $capacity_checks -file initial_capacity.rpt}
opt_design
report_utilization -file post_opt_utilization.rpt
report_utilization -hierarchical -file post_opt_hierarchy.rpt
if {[catch {place_design -directive Quick} why]} {
    puts "PEG_PLACEMENT_FAILED $why"
    exit 2
}
report_utilization -file placed_utilization.rpt
report_timing_summary -file placed_timing.rpt
write_checkpoint -force placed.dcp

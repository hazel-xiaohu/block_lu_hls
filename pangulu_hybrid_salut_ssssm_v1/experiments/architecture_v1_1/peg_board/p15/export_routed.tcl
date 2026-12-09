# Run in the board build directory. Vivado must regenerate the bit from the
# open routed checkpoint when the design was implemented outside launch_runs.
set here [file dirname [file normalize [info script]]]
set work [pwd]
open_checkpoint $work/system_routed.dcp
if {[get_property PART [current_design]] ne "xczu15eg-ffvb1156-2-i" ||
    ![report_route_status -boolean_check ROUTED_FULLY] ||
    [llength [get_cells -quiet -hier -filter {REF_NAME == PS8}]]!=1} {
    error "Expected a fully routed four-PEG P15 system"
}
set_property parent.project_path $work/project/peg4_system.xpr [current_project]
set_param project.isImplRun true
add_files $work/project/peg4_system.srcs/sources_1/bd/p15_shell/p15_shell.bd
set_param project.isImplRun false
set_property top peg4_p15 [current_fileset]
write_hw_platform -fixed -include_bit -force peg4_p15.xsa
validate_hw_platform peg4_p15.xsa
puts [exec python3 $here/extract_bit.py peg4_p15.xsa peg4_p15.bit]

# Run once from a fresh checkout using Vivado 2022.2.
set root [file normalize [file dirname [info script]]/../../../..]
set target_part xczu15eg-ffvb1156-2-i
set recipes $root/artifacts/persistent_cmd72/hls.8CWCbzHt/hls/solution1/syn/verilog
set tmp [file normalize [lindex $argv 0]]
if {[llength $argv]!=1 || [file exists $tmp]} {error "Pass a new scratch project directory"}
create_project fp_wrappers $tmp -part $target_part
set_property target_language Verilog [current_project]
set common $root/baselines/architecture_v1.0/rtl/ip
set peg $root/baselines/peg_4x4_source64_20261203/rtl/ip
file mkdir $common $peg
foreach recipe [lsort [glob $recipes/*_ip.tcl]] {
    source $recipe
    set ip [file rootname [file tail $recipe]]
    set wrapper $tmp/fp_wrappers.gen/sources_1/ip/$ip/sim/$ip.v
    file copy -force $wrapper $common/
    if {![string match *fdiv* $ip]} {file copy -force $wrapper $peg/}
}
close_project

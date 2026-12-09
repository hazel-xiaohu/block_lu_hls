# vivado -mode batch -source create_p15_shell.tcl -tclargs <new project directory>
# The exported AXI ports are internal fabric connections for the PEG board top.
if {[llength $argv] != 1} {error "Expected a new project directory"}
set root [file normalize [file dirname [info script]]/../../..]
set proj [file normalize [lindex $argv 0]]
create_project peg4_system $proj -part xczu15eg-ffvb1156-2-i
create_bd_design p15_shell
create_bd_cell -type ip -vlnv [lindex [get_ipdefs *zynq_ultra_ps_e*] end] ps
# Use the working P15 DDR, MIO, UART and PL0 settings from the 150 MHz release.
set f [open $root/artifacts/compact_lu/gessm_stage3/products8/direct_base/release150.LBz2Tb9G/02_create_bd.tcl]
set recipe [read $f]
close $f
set a [string first "set_property CONFIG.SUBPRESET1" $recipe]
set b [string first "create_bd_cell -type ip -vlnv xilinx.com:ip:proc_sys_reset" $recipe $a]
if {$a<0 || $b<=$a} {error "Could not locate P15 PS settings"}
eval [string range $recipe $a [expr {$b-1}]]
set requested_mhz 150.0
if {[info exists ::env(PEG_BOARD_PL_MHZ)]} {
    set requested_mhz $::env(PEG_BOARD_PL_MHZ)
    if {![string is double -strict $requested_mhz] || $requested_mhz <= 0} {error "Invalid requested PL frequency"}
    set_property CONFIG.PSU__CRL_APB__PL0_REF_CTRL__FREQMHZ $requested_mhz [get_bd_cells ps]
}
set_property -dict [list CONFIG.PSU__USE__S_AXI_GP0 0 CONFIG.PSU__USE__S_AXI_GP1 0 CONFIG.PSU__USE__IRQ0 0] [get_bd_cells ps]
create_bd_cell -type ip -vlnv xilinx.com:ip:proc_sys_reset:5.0 rst
set clk [create_bd_port -dir O -type clk pl_clk]
set resetn [create_bd_port -dir O -type rst pl_resetn]
set_property CONFIG.POLARITY ACTIVE_LOW $resetn
connect_bd_net [get_bd_pins ps/pl_resetn0] [get_bd_pins rst/ext_reset_in]
connect_bd_net [get_bd_pins ps/pl_clk0] $clk [get_bd_pins rst/slowest_sync_clk]
connect_bd_net [get_bd_pins rst/peripheral_aresetn] $resetn
set_property CONFIG.ASSOCIATED_RESET pl_resetn $clk
foreach pin {maxihpm0_fpd_aclk maxihpm0_lpd_aclk saxihp0_fpd_aclk saxihp1_fpd_aclk} {
    set pin [get_bd_pins -quiet ps/$pin]
    if {[llength $pin]} {connect_bd_net $clk $pin}
}
proc fabric_sc {name inputs outputs} {
    set sc [create_bd_cell -type ip -vlnv xilinx.com:ip:smartconnect:1.0 $name]
    set_property -dict [list CONFIG.NUM_SI $inputs CONFIG.NUM_MI $outputs] $sc
    connect_bd_net [get_bd_pins ps/pl_clk0] [get_bd_pins $name/aclk]
    connect_bd_net [get_bd_pins rst/interconnect_aresetn] [get_bd_pins $name/aresetn]
}
fabric_sc ctrl 1 2
connect_bd_intf_net [get_bd_intf_pins ps/M_AXI_HPM0_FPD] [get_bd_intf_pins ctrl/S00_AXI]
foreach {name pin} {core_cfg M00_AXI desc_cfg M01_AXI} {
    set port [create_bd_intf_port -mode Master -vlnv xilinx.com:interface:aximm_rtl:1.0 $name]
    set_property -dict [list CONFIG.PROTOCOL AXI4LITE CONFIG.ADDR_WIDTH 32 CONFIG.DATA_WIDTH 32] $port
    connect_bd_intf_net [get_bd_intf_pins ctrl/$pin] $port
}
foreach {name ps_port mode} {pool S_AXI_HP0_FPD READ_WRITE source_col S_AXI_HP1_FPD READ_ONLY} {
    fabric_sc ${name}_sc [expr {$name eq "source_col" ? 2 : 1}] 1
    set port [create_bd_intf_port -mode Slave -vlnv xilinx.com:interface:aximm_rtl:1.0 $name]
    set_property -dict [list CONFIG.PROTOCOL AXI4 CONFIG.ADDR_WIDTH 64 CONFIG.DATA_WIDTH 256 CONFIG.ID_WIDTH 0 CONFIG.READ_WRITE_MODE $mode] $port
    connect_bd_intf_net $port [get_bd_intf_pins ${name}_sc/S00_AXI]
    connect_bd_intf_net [get_bd_intf_pins ${name}_sc/M00_AXI] [get_bd_intf_pins ps/$ps_port]
}
set port [create_bd_intf_port -mode Slave -vlnv xilinx.com:interface:aximm_rtl:1.0 desc_dma]
set_property -dict [list CONFIG.PROTOCOL AXI4 CONFIG.ADDR_WIDTH 64 CONFIG.DATA_WIDTH 256 CONFIG.ID_WIDTH 0 CONFIG.READ_WRITE_MODE READ_ONLY] $port
connect_bd_intf_net $port [get_bd_intf_pins source_col_sc/S01_AXI]
set_property CONFIG.ASSOCIATED_BUSIF {core_cfg:desc_cfg:pool:source_col:desc_dma} $clk
assign_bd_address -offset 0xA0000000 -range 4K -target_address_space [get_bd_addr_spaces ps/Data] [get_bd_addr_segs core_cfg/Reg]
assign_bd_address -offset 0xA1000000 -range 16M -target_address_space [get_bd_addr_spaces ps/Data] [get_bd_addr_segs desc_cfg/Reg]
assign_bd_address
validate_bd_design
if {[get_property CONFIG.C_EXT_RESET_HIGH [get_bd_cells rst]] != 0} {error "Unexpected PS reset polarity"}
set actual_mhz [get_property CONFIG.PSU__CRL_APB__PL0_REF_CTRL__ACT_FREQMHZ [get_bd_cells ps]]
if {$actual_mhz<=0 || $actual_mhz>$requested_mhz+0.02 ||
    ($requested_mhz==150.0 && abs($actual_mhz-150.0)>0.02)} {
    error "Unexpected P15 PL clock: $actual_mhz MHz for requested $requested_mhz MHz"
}
save_bd_design
set bd [get_files p15_shell.bd]
generate_target all $bd
puts "PEG_P15_SHELL_VALIDATED $actual_mhz MHz"

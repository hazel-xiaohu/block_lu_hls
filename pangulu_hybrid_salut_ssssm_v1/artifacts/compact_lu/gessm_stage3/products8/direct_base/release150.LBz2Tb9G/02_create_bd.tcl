set root [file normalize [file dirname [info script]]]
set proj_dir "$root/project"
set proj_name "pangulu_parallel4x4_zu15eg"
open_project "$proj_dir/$proj_name.xpr"

set bd_name "pangulu_parallel4x4_bd"
create_bd_design $bd_name
set ps_vlnv [lindex [get_ipdefs *zynq_ultra_ps_e*] end]
create_bd_cell -type ip -vlnv $ps_vlnv ps

# MPSoC-P15: PS UART0 MIO42..43, SD1 MIO46..51/CD45, 64-bit DDR4.
# The HLS implementation closes at approximately 75 MHz, so PL0 is frozen at
# 75 MHz instead of inheriting the obsolete single-engine image's 100 MHz.
set_property CONFIG.SUBPRESET1 {DDR4_SAMSUNG_K4A8G165WB_BCRC} [get_bd_cells ps]
set_property -dict [list \
  CONFIG.PSU_BANK_0_IO_STANDARD {LVCMOS18} \
  CONFIG.PSU_BANK_1_IO_STANDARD {LVCMOS33} \
  CONFIG.PSU_BANK_2_IO_STANDARD {LVCMOS18} \
  CONFIG.PSU_BANK_3_IO_STANDARD {LVCMOS33} \
  CONFIG.PSU__DDRC__COMPONENTS {Components} \
  CONFIG.PSU__DDRC__BUS_WIDTH {64 Bit} \
  CONFIG.PSU__DDRC__DEVICE_CAPACITY {8192 MBits} \
  CONFIG.PSU__DDRC__DRAM_WIDTH {16 Bits} \
  CONFIG.PSU__DDRC__ROW_ADDR_COUNT {16} \
  CONFIG.PSU__DDRC__BG_ADDR_COUNT {1} \
  CONFIG.PSU__DDRC__SPEED_BIN {DDR4_2133P} \
  CONFIG.PSU__CRF_APB__DDR_CTRL__FREQMHZ {1066} \
  CONFIG.PSU__DDRC__CL {11} \
  CONFIG.PSU__DDRC__CWL {9} \
  CONFIG.PSU__DDRC__T_RCD {15} \
  CONFIG.PSU__DDRC__T_RP {15} \
  CONFIG.PSU__DDRC__T_RC {47.06} \
  CONFIG.PSU__DDRC__T_RAS_MIN {33} \
  CONFIG.PSU__DDRC__T_FAW {30.0} \
  CONFIG.PSU__CRL_APB__PL0_REF_CTRL__SRCSEL {RPLL} \
  CONFIG.PSU__CRL_APB__PL0_REF_CTRL__FREQMHZ {150} \
  CONFIG.PSU__USE__M_AXI_GP0 {1} \
  CONFIG.PSU__USE__M_AXI_GP1 {0} \
  CONFIG.PSU__USE__S_AXI_GP0 {1} \
  CONFIG.PSU__USE__S_AXI_GP1 {1} \
  CONFIG.PSU__USE__S_AXI_GP2 {1} \
  CONFIG.PSU__USE__S_AXI_GP3 {1} \
  CONFIG.PSU__USE__IRQ0 {1} \
  CONFIG.PSU__UART0__PERIPHERAL__ENABLE {1} \
  CONFIG.PSU__UART0__PERIPHERAL__IO {MIO 42 .. 43} \
  CONFIG.PSU__SD1__PERIPHERAL__ENABLE {1} \
  CONFIG.PSU__SD1__DATA_TRANSFER_MODE {4Bit} \
  CONFIG.PSU__SD1__SLOT_TYPE {SD 2.0} \
  CONFIG.PSU__SD1__PERIPHERAL__IO {MIO 46 .. 51} \
  CONFIG.PSU__SD1__GRP_CD__ENABLE {1} \
  CONFIG.PSU__SD1__GRP_CD__IO {MIO 45} \
] [get_bd_cells ps]

create_bd_cell -type ip -vlnv xilinx.com:ip:proc_sys_reset:5.0 rst
connect_bd_net [get_bd_pins ps/pl_clk0] [get_bd_pins rst/slowest_sync_clk]
connect_bd_net [get_bd_pins ps/pl_resetn0] [get_bd_pins rst/ext_reset_in]

create_bd_cell -type ip -vlnv xilinx.com:ip:smartconnect:1.0 ctrl_sc
set_property CONFIG.NUM_SI {1} [get_bd_cells ctrl_sc]
set_property CONFIG.NUM_MI {1} [get_bd_cells ctrl_sc]
connect_bd_intf_net [get_bd_intf_pins ps/M_AXI_HPM0_FPD] [get_bd_intf_pins ctrl_sc/S00_AXI]

# Seven independent top-level AXI masters: DAG, descriptors/meta and four
# packed CSC lanes. SmartConnect distributes them over HP0/HP1/HPC0/HPC1.
create_bd_cell -type ip -vlnv xilinx.com:ip:smartconnect:1.0 data_sc
set_property CONFIG.NUM_SI {7} [get_bd_cells data_sc]
set_property CONFIG.NUM_MI {4} [get_bd_cells data_sc]
connect_bd_intf_net [get_bd_intf_pins data_sc/M00_AXI] [get_bd_intf_pins ps/S_AXI_HP0_FPD]
connect_bd_intf_net [get_bd_intf_pins data_sc/M01_AXI] [get_bd_intf_pins ps/S_AXI_HP1_FPD]
connect_bd_intf_net [get_bd_intf_pins data_sc/M02_AXI] [get_bd_intf_pins ps/S_AXI_HPC0_FPD]
connect_bd_intf_net [get_bd_intf_pins data_sc/M03_AXI] [get_bd_intf_pins ps/S_AXI_HPC1_FPD]

create_bd_cell -type ip -vlnv hazel-xiaohu:hls:pb_persistent64:1.0 hybrid
connect_bd_intf_net [get_bd_intf_pins ctrl_sc/M00_AXI] [get_bd_intf_pins hybrid/s_axi_control]
set data_ifaces {m_axi_dag m_axi_desc m_axi_meta m_axi_lane0 m_axi_lane1 m_axi_lane2 m_axi_lane3}
set si 0
foreach name $data_ifaces {
    set pin [get_bd_intf_pins hybrid/$name]
    if {[llength $pin] != 1} { error "Missing hybrid interface $name" }
    connect_bd_intf_net [get_bd_intf_pins data_sc/S[format %02d $si]_AXI] $pin
    incr si
}

foreach c [list ctrl_sc data_sc] {
    connect_bd_net [get_bd_pins ps/pl_clk0] [get_bd_pins $c/aclk]
    connect_bd_net [get_bd_pins rst/interconnect_aresetn] [get_bd_pins $c/aresetn]
}
connect_bd_net [get_bd_pins ps/pl_clk0] [get_bd_pins ps/maxihpm0_fpd_aclk]
connect_bd_net [get_bd_pins ps/pl_clk0] [get_bd_pins ps/maxihpm0_lpd_aclk]
foreach p {saxihp0_fpd saxihp1_fpd saxihpc0_fpd saxihpc1_fpd} {
    connect_bd_net [get_bd_pins ps/pl_clk0] [get_bd_pins ps/${p}_aclk]
}
connect_bd_net [get_bd_pins ps/pl_clk0] [get_bd_pins hybrid/ap_clk]
connect_bd_net [get_bd_pins rst/peripheral_aresetn] [get_bd_pins hybrid/ap_rst_n]
connect_bd_net [get_bd_pins hybrid/interrupt] [get_bd_pins ps/pl_ps_irq0]

assign_bd_address
validate_bd_design
set actual [get_property CONFIG.PSU__CRL_APB__PL0_REF_CTRL__ACT_FREQMHZ [get_bd_cells ps]]
if {abs($actual-150)>0.005} {error "PL0 actual frequency $actual"}
puts "PL0_RELEASE_MHZ $actual"
save_bd_design
set bd_file [get_files ${bd_name}.bd]
generate_target all $bd_file
make_wrapper -files $bd_file -top
set wrappers [glob -nocomplain "$proj_dir/${proj_name}.gen/sources_1/bd/${bd_name}/hdl/*wrapper.v"]
if {[llength $wrappers] == 0} { error "BD wrapper was not generated" }
add_files -norecurse [lindex $wrappers 0]
set_property top ${bd_name}_wrapper [current_fileset]
update_compile_order -fileset sources_1
puts "PB_PAR4_BD_PASS data_masters=$si hp_outputs=4 pl_requested_mhz=150"
close_project
exit

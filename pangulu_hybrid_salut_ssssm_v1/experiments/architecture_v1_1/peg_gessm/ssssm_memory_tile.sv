// Target-block memory endpoint. L and U come from the operand lookup ports.
// The dispatcher supplies an SSSSM descriptor and aligned target-buffer addresses.
module ssssm_memory_tile #(parameter P=4, SOURCE_SLOTS=64) (
    input logic clk, rst, task_valid, output logic task_ready,
    input block_task_pkg::Block_Task_Descriptor task_desc,
    input logic identity_certified, input logic [1:0] variant, input logic [63:0] src, dst,
    output logic result_valid, input logic result_ready,
    output logic [31:0] result_status, result_gid,
`include "peg_ports.svh"
    input logic [4:0] extra_tiles, input logic allow_fill,
    output logic [31:0] lookup_tile, value_tile, output logic [5:0] j,k,vcol,
    output logic [7:0][5:0] vr, output logic value_request, values_ready,
    input logic values_valid, input logic [7:0][31:0] values,
    input logic [63:0] l_source_mask,a_target_mask,u_column_mask,
    input logic [31:0] u_coeff,
    output logic add_valid, input logic add_ready, output logic [63:0] added,
    output logic [31:0] nfill, output logic nfill_valid,
    output m_axi_ddr_AWVALID,
    input m_axi_ddr_AWREADY,
    output [63:0] m_axi_ddr_AWADDR,
    output [0:0] m_axi_ddr_AWID,
    output [7:0] m_axi_ddr_AWLEN,
    output [2:0] m_axi_ddr_AWSIZE,
    output [1:0] m_axi_ddr_AWBURST,
    output [1:0] m_axi_ddr_AWLOCK,
    output [3:0] m_axi_ddr_AWCACHE,
    output [2:0] m_axi_ddr_AWPROT,
    output [3:0] m_axi_ddr_AWQOS,
    output [3:0] m_axi_ddr_AWREGION,
    output [0:0] m_axi_ddr_AWUSER,
    output m_axi_ddr_WVALID,
    input m_axi_ddr_WREADY,
    output [255:0] m_axi_ddr_WDATA,
    output [31:0] m_axi_ddr_WSTRB,
    output m_axi_ddr_WLAST,
    output [0:0] m_axi_ddr_WID,
    output [0:0] m_axi_ddr_WUSER,
    output m_axi_ddr_ARVALID,
    input m_axi_ddr_ARREADY,
    output [63:0] m_axi_ddr_ARADDR,
    output [0:0] m_axi_ddr_ARID,
    output [7:0] m_axi_ddr_ARLEN,
    output [2:0] m_axi_ddr_ARSIZE,
    output [1:0] m_axi_ddr_ARBURST,
    output [1:0] m_axi_ddr_ARLOCK,
    output [3:0] m_axi_ddr_ARCACHE,
    output [2:0] m_axi_ddr_ARPROT,
    output [3:0] m_axi_ddr_ARQOS,
    output [3:0] m_axi_ddr_ARREGION,
    output [0:0] m_axi_ddr_ARUSER,
    input m_axi_ddr_RVALID,
    output m_axi_ddr_RREADY,
    input [255:0] m_axi_ddr_RDATA,
    input m_axi_ddr_RLAST,
    input [0:0] m_axi_ddr_RID,
    input [0:0] m_axi_ddr_RUSER,
    input [1:0] m_axi_ddr_RRESP,
    input m_axi_ddr_BVALID,
    output m_axi_ddr_BREADY,
    input [1:0] m_axi_ddr_BRESP,
    input [0:0] m_axi_ddr_BID,
    input [0:0] m_axi_ddr_BUSER
);
    logic pe_task_valid,pe_task_ready,pe_reset,load_valid,load_ready;
    logic store_valid,store_ready,ack_valid,ack_ready,pe_done;
    logic dma_start,dma_done;
    logic [31:0] dma_mode,adapter_status;
    logic response_error;
    wire read_error = m_axi_ddr_RVALID && m_axi_ddr_RREADY && m_axi_ddr_RRESP[1];
    wire write_error = m_axi_ddr_BVALID && m_axi_ddr_BREADY && m_axi_ddr_BRESP[1];
    always_ff @(posedge clk) begin
        if (rst || dma_start) response_error <= 0;
        else if (read_error || write_error) response_error <= 1;
    end
    wire [31:0] dma_status = response_error || read_error || write_error ? 32'd3 : adapter_status;
    wire task_gessm=task_desc.opcode==block_task_pkg::GESSM;
    wire valid_solve=task_gessm && variant==2 && task_desc.rows>=1 && task_desc.rows<=64 &&
                     task_desc.cols>=1 && task_desc.cols<=64 && task_desc.inner_dim==task_desc.rows;
    wire [1:0] task_variant=(task_desc.opcode==block_task_pkg::SSSSM || valid_solve)?variant:2'd3;
    logic factor_error;
    logic [63:0] dma_src,dma_dst;
    logic [255:0] load_data,store_data;
    logic identity_ack;
    wire identity_csc = !task_gessm && identity_certified && !allow_fill && src[4:0]==0 && dst[4:0]==0;
    logic [31:0] dma_nfill;
    logic dma_nfill_valid;
    assign nfill = identity_ack ? 0 : dma_nfill;
    assign nfill_valid = dma_nfill_valid || identity_ack;
    ssssm_memory_control control(.variant(task_variant),.gid(task_desc.gid),.ack_gid(result_gid),.*);
    peg #(.P(P),.SOURCE_SLOTS(SOURCE_SLOTS)) pe(.clk,.task_gessm,.factor_error,.pattern_col(j),.output_pattern(a_target_mask),.source_rst(rst),.rst(pe_reset),.task_valid(pe_task_valid),.task_ready(pe_task_ready),
        .task_gid(task_desc.gid),.ack_gid(result_gid),.done(pe_done),.*);
    tile_io dma(.ap_clk(clk),.ap_rst_n(!rst),.ap_start(dma_start),.ap_done(dma_done),.ap_ready(),.ap_idle(),
        .mode(dma_mode),.src(dma_src),.dst(dma_dst),.ap_return(adapter_status),
        .to_pe_din(load_data),.to_pe_full_n(load_ready),.to_pe_write(load_valid),
        .from_pe_dout(store_data),.from_pe_empty_n(store_valid),.from_pe_read(store_ready),
        .additions_din(added),.additions_full_n(add_ready),.additions_write(add_valid),
        .nfill(dma_nfill),.nfill_ap_vld(dma_nfill_valid),.*);
endmodule

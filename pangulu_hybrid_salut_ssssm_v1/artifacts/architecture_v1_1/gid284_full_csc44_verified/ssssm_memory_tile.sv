// Target-block memory endpoint. L and U come from the operand lookup ports.
// GETRF commits its two symbolic CSC images to distinct destination buffers.
module ssssm_memory_tile #(parameter P=4, SOURCE_SLOTS=64, parameter logic [2:0] TSTRF_OPTIONS=3'b111) (
    input logic clk, rst, task_valid, output logic task_ready,
    output wire background_read_ok,
    input block_task_pkg::Block_Task_Descriptor task_desc,
    input logic [63:0] dst_u,
    input logic [31:0] pivot_eps,
    output wire [5:0] panel_k, output wire [P-1:0][5:0] panel_j,
    input logic [63:0] panel_source_mask,store_l_mask,store_u_mask,
    input logic [P-1:0][63:0] panel_target_mask,
    input logic [P-1:0] panel_u_present, input logic [P-1:0][31:0] panel_u,
    input logic [31:0] panel_u_diag,
    input logic [1:0] full_csc_options, input logic [2:0] chain_step, input logic chain_lookahead, input logic identity_certified, input logic [1:0] variant, input logic [63:0] src, dst,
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
    wire factor_store, factor_ack;
    wire fixed_dma;
    wire [7:0] store_mask;
    wire [31:0] fixed_status,fixed_nfill,normal_nfill;
    wire fixed_nfill_valid,normal_nfill_valid,fixed_add_valid,normal_add_valid;
    wire [63:0] fixed_added,normal_added;
    assign added=fixed_dma?fixed_added:normal_added;
    assign add_valid=fixed_dma?fixed_add_valid:normal_add_valid;
    wire [31:0] fixed_mux_nfill=fixed_dma?fixed_nfill:normal_nfill;
    wire [31:0] dma_status = response_error || read_error || write_error ? 32'd3 : factor_store?0:fixed_dma?fixed_status:adapter_status;
    wire task_gessm=task_desc.opcode==block_task_pkg::GESSM;
    wire task_getrf=task_desc.opcode==block_task_pkg::GETRF;
    wire [2:0] tstrf_options=TSTRF_OPTIONS;
    logic sparse_load,sparse_commit,early_empty;
    assign fixed_dma=sparse_load || sparse_commit;
    wire store_phase,request_valid,request_ready;
    wire [8:0] request_addr,load_addr;
    wire task_tstrf=task_desc.opcode==block_task_pkg::TSTRF;
    always_ff @(posedge clk) begin
        if(rst) {early_empty,sparse_commit,sparse_load}<=0;
        else if(task_valid && task_ready)
            {early_empty,sparse_commit,sparse_load}<=task_tstrf?tstrf_options:3'b0;
    end
    wire valid_factor=(task_gessm && task_desc.inner_dim==task_desc.rows) ||
           (task_tstrf && P==4 && src[4:0]==0 && dst[4:0]==0 && task_desc.inner_dim==task_desc.cols) ||
           (task_getrf && P==4 && src[4:0]==0 && task_desc.cols==task_desc.rows && task_desc.inner_dim==task_desc.rows &&
            dst!=dst_u && dst_u[4:0]==0 && dst[4:0]==0);
    wire valid_solve=valid_factor && variant==2 && task_desc.rows>=1 && task_desc.rows<=64 &&
                     task_desc.cols>=1 && task_desc.cols<=64;
    wire [1:0] task_variant=(task_desc.opcode==block_task_pkg::SSSSM || valid_solve)?variant:2'd3;
    logic factor_error;
    logic [63:0] dma_src,dma_dst;
    logic [255:0] load_data,store_data;
    logic identity_ack;
    logic [1:0] selected_full_io;
    always_ff @(posedge clk) begin
        if(rst)selected_full_io<=0;
        else if(task_valid && task_ready)
            selected_full_io<=task_desc.opcode==block_task_pkg::SSSSM && task_desc.rows==64 &&
                task_desc.cols==64 && chain_step!=0 ? full_csc_options : 0;
    end
    wire [31:0] target_mode=dma_mode==1 && selected_full_io[0] ? 6 :
                            dma_mode==3 && selected_full_io[1] ? 7 : dma_mode;
    wire identity_csc = task_desc.opcode==block_task_pkg::SSSSM && identity_certified && !allow_fill && src[4:0]==0 && dst[4:0]==0;
    wire [31:0] dma_nfill=fixed_mux_nfill;
    wire dma_nfill_valid=fixed_dma?fixed_nfill_valid:normal_nfill_valid;
    assign nfill = identity_ack || factor_ack ? 0 : dma_nfill;
    assign nfill_valid = dma_nfill_valid || identity_ack || factor_ack;
    ssssm_memory_control control(.store_valid(store_valid || (sparse_commit && store_phase)),.variant(task_variant),.gid(task_desc.gid),.ack_gid(result_gid),.*);
    peg #(.P(P),.SOURCE_SLOTS(SOURCE_SLOTS)) pe(.clk,.load_end(dma_done && dma_status==0),.store_end(dma_done),.task_gessm,.task_getrf,.task_tstrf,.task_rows(task_desc.rows),.task_cols(task_desc.cols),.factor_error,.pattern_col(j),.output_pattern(a_target_mask),.source_rst(rst),.rst(pe_reset),.task_valid(pe_task_valid),.task_ready(pe_task_ready),
        .task_gid(task_desc.gid),.ack_gid(result_gid),.done(pe_done),.*);
    wire fixed_done,fixed_read,fixed_load_valid,normal_load_valid;
    wire [272:0] fixed_packet;
    wire [255:0] normal_load_data;
    assign load_addr=fixed_packet[264:256];
    assign load_data=fixed_dma?fixed_packet[255:0]:normal_load_data;
    assign load_valid=fixed_dma?fixed_load_valid:normal_load_valid;
    wire tile_done, factor_done, tile_read, factor_read;
    assign dma_done=factor_store?factor_done:fixed_dma?fixed_done:tile_done;
    assign store_ready=factor_store?factor_read:fixed_dma?fixed_read:tile_read;
    wire  normal_AWVALID,factor_AWVALID,fixed_AWVALID;
    assign m_axi_ddr_AWVALID=factor_store?factor_AWVALID:fixed_dma?fixed_AWVALID:normal_AWVALID;
    wire [63:0] normal_AWADDR,factor_AWADDR,fixed_AWADDR;
    assign m_axi_ddr_AWADDR=factor_store?factor_AWADDR:fixed_dma?fixed_AWADDR:normal_AWADDR;
    wire [0:0] normal_AWID,factor_AWID,fixed_AWID;
    assign m_axi_ddr_AWID=factor_store?factor_AWID:fixed_dma?fixed_AWID:normal_AWID;
    wire [7:0] normal_AWLEN,factor_AWLEN,fixed_AWLEN;
    assign m_axi_ddr_AWLEN=factor_store?factor_AWLEN:fixed_dma?fixed_AWLEN:normal_AWLEN;
    wire [2:0] normal_AWSIZE,factor_AWSIZE,fixed_AWSIZE;
    assign m_axi_ddr_AWSIZE=factor_store?factor_AWSIZE:fixed_dma?fixed_AWSIZE:normal_AWSIZE;
    wire [1:0] normal_AWBURST,factor_AWBURST,fixed_AWBURST;
    assign m_axi_ddr_AWBURST=factor_store?factor_AWBURST:fixed_dma?fixed_AWBURST:normal_AWBURST;
    wire [1:0] normal_AWLOCK,factor_AWLOCK,fixed_AWLOCK;
    assign m_axi_ddr_AWLOCK=factor_store?factor_AWLOCK:fixed_dma?fixed_AWLOCK:normal_AWLOCK;
    wire [3:0] normal_AWCACHE,factor_AWCACHE,fixed_AWCACHE;
    assign m_axi_ddr_AWCACHE=factor_store?factor_AWCACHE:fixed_dma?fixed_AWCACHE:normal_AWCACHE;
    wire [2:0] normal_AWPROT,factor_AWPROT,fixed_AWPROT;
    assign m_axi_ddr_AWPROT=factor_store?factor_AWPROT:fixed_dma?fixed_AWPROT:normal_AWPROT;
    wire [3:0] normal_AWQOS,factor_AWQOS,fixed_AWQOS;
    assign m_axi_ddr_AWQOS=factor_store?factor_AWQOS:fixed_dma?fixed_AWQOS:normal_AWQOS;
    wire [3:0] normal_AWREGION,factor_AWREGION,fixed_AWREGION;
    assign m_axi_ddr_AWREGION=factor_store?factor_AWREGION:fixed_dma?fixed_AWREGION:normal_AWREGION;
    wire [0:0] normal_AWUSER,factor_AWUSER,fixed_AWUSER;
    assign m_axi_ddr_AWUSER=factor_store?factor_AWUSER:fixed_dma?fixed_AWUSER:normal_AWUSER;
    wire  normal_WVALID,factor_WVALID,fixed_WVALID;
    assign m_axi_ddr_WVALID=factor_store?factor_WVALID:fixed_dma?fixed_WVALID:normal_WVALID;
    wire [255:0] normal_WDATA,factor_WDATA,fixed_WDATA;
    assign m_axi_ddr_WDATA=factor_store?factor_WDATA:fixed_dma?fixed_WDATA:normal_WDATA;
    wire [31:0] normal_WSTRB,factor_WSTRB,fixed_WSTRB;
    assign m_axi_ddr_WSTRB=factor_store?factor_WSTRB:fixed_dma?fixed_WSTRB:normal_WSTRB;
    wire  normal_WLAST,factor_WLAST,fixed_WLAST;
    assign m_axi_ddr_WLAST=factor_store?factor_WLAST:fixed_dma?fixed_WLAST:normal_WLAST;
    wire [0:0] normal_WID,factor_WID,fixed_WID;
    assign m_axi_ddr_WID=factor_store?factor_WID:fixed_dma?fixed_WID:normal_WID;
    wire [0:0] normal_WUSER,factor_WUSER,fixed_WUSER;
    assign m_axi_ddr_WUSER=factor_store?factor_WUSER:fixed_dma?fixed_WUSER:normal_WUSER;
    wire  normal_BREADY,factor_BREADY,fixed_BREADY;
    assign m_axi_ddr_BREADY=factor_store?factor_BREADY:fixed_dma?fixed_BREADY:normal_BREADY;
    wire normal_ARVALID,fixed_ARVALID;
    assign m_axi_ddr_ARVALID=fixed_dma?fixed_ARVALID:normal_ARVALID;
    wire [63:0] normal_ARADDR,fixed_ARADDR;
    assign m_axi_ddr_ARADDR=fixed_dma?fixed_ARADDR:normal_ARADDR;
    wire [0:0] normal_ARID,fixed_ARID;
    assign m_axi_ddr_ARID=fixed_dma?fixed_ARID:normal_ARID;
    wire [7:0] normal_ARLEN,fixed_ARLEN;
    assign m_axi_ddr_ARLEN=fixed_dma?fixed_ARLEN:normal_ARLEN;
    wire [2:0] normal_ARSIZE,fixed_ARSIZE;
    assign m_axi_ddr_ARSIZE=fixed_dma?fixed_ARSIZE:normal_ARSIZE;
    wire [1:0] normal_ARBURST,fixed_ARBURST;
    assign m_axi_ddr_ARBURST=fixed_dma?fixed_ARBURST:normal_ARBURST;
    wire [1:0] normal_ARLOCK,fixed_ARLOCK;
    assign m_axi_ddr_ARLOCK=fixed_dma?fixed_ARLOCK:normal_ARLOCK;
    wire [3:0] normal_ARCACHE,fixed_ARCACHE;
    assign m_axi_ddr_ARCACHE=fixed_dma?fixed_ARCACHE:normal_ARCACHE;
    wire [2:0] normal_ARPROT,fixed_ARPROT;
    assign m_axi_ddr_ARPROT=fixed_dma?fixed_ARPROT:normal_ARPROT;
    wire [3:0] normal_ARQOS,fixed_ARQOS;
    assign m_axi_ddr_ARQOS=fixed_dma?fixed_ARQOS:normal_ARQOS;
    wire [3:0] normal_ARREGION,fixed_ARREGION;
    assign m_axi_ddr_ARREGION=fixed_dma?fixed_ARREGION:normal_ARREGION;
    wire [0:0] normal_ARUSER,fixed_ARUSER;
    assign m_axi_ddr_ARUSER=fixed_dma?fixed_ARUSER:normal_ARUSER;
    wire normal_RREADY,fixed_RREADY;
    assign m_axi_ddr_RREADY=fixed_dma?fixed_RREADY:normal_RREADY;
    factor_csc_store factor_writer(.ap_clk(clk),.ap_rst_n(!rst),.ap_start(dma_start && factor_store),
        .ap_done(factor_done),.ap_ready(),.ap_idle(),.dst(dma_dst),
        .stripes_dout({store_mask,store_data}),.stripes_empty_n(store_valid),.stripes_read(factor_read),
        .m_axi_ddr_AWVALID(factor_AWVALID),
        .m_axi_ddr_AWADDR(factor_AWADDR),
        .m_axi_ddr_AWID(factor_AWID),
        .m_axi_ddr_AWLEN(factor_AWLEN),
        .m_axi_ddr_AWSIZE(factor_AWSIZE),
        .m_axi_ddr_AWBURST(factor_AWBURST),
        .m_axi_ddr_AWLOCK(factor_AWLOCK),
        .m_axi_ddr_AWCACHE(factor_AWCACHE),
        .m_axi_ddr_AWPROT(factor_AWPROT),
        .m_axi_ddr_AWQOS(factor_AWQOS),
        .m_axi_ddr_AWREGION(factor_AWREGION),
        .m_axi_ddr_AWUSER(factor_AWUSER),
        .m_axi_ddr_WVALID(factor_WVALID),
        .m_axi_ddr_WDATA(factor_WDATA),
        .m_axi_ddr_WSTRB(factor_WSTRB),
        .m_axi_ddr_WLAST(factor_WLAST),
        .m_axi_ddr_WID(factor_WID),
        .m_axi_ddr_WUSER(factor_WUSER),
        .m_axi_ddr_BREADY(factor_BREADY),
        .m_axi_ddr_ARVALID(),
        .m_axi_ddr_ARADDR(),
        .m_axi_ddr_ARID(),
        .m_axi_ddr_ARLEN(),
        .m_axi_ddr_ARSIZE(),
        .m_axi_ddr_ARBURST(),
        .m_axi_ddr_ARLOCK(),
        .m_axi_ddr_ARCACHE(),
        .m_axi_ddr_ARPROT(),
        .m_axi_ddr_ARQOS(),
        .m_axi_ddr_ARREGION(),
        .m_axi_ddr_ARUSER(),
        .m_axi_ddr_RREADY(),
        .m_axi_ddr_BVALID(factor_store && m_axi_ddr_BVALID),.*);
    tile_io dma(.ap_clk(clk),.ap_rst_n(!rst),.ap_start(dma_start && !factor_store && !fixed_dma),.ap_done(tile_done),.ap_ready(),.ap_idle(),
        .mode(target_mode),.src(dma_src),.dst(dma_dst),.ap_return(adapter_status),
        .to_pe_din(normal_load_data),.to_pe_full_n(load_ready),.to_pe_write(normal_load_valid),
        .from_pe_dout(store_data),.from_pe_empty_n(store_valid),.from_pe_read(tile_read),
        .additions_din(normal_added),.additions_full_n(add_ready),.additions_write(normal_add_valid),
        .m_axi_ddr_AWVALID(normal_AWVALID),
        .m_axi_ddr_AWADDR(normal_AWADDR),
        .m_axi_ddr_AWID(normal_AWID),
        .m_axi_ddr_AWLEN(normal_AWLEN),
        .m_axi_ddr_AWSIZE(normal_AWSIZE),
        .m_axi_ddr_AWBURST(normal_AWBURST),
        .m_axi_ddr_AWLOCK(normal_AWLOCK),
        .m_axi_ddr_AWCACHE(normal_AWCACHE),
        .m_axi_ddr_AWPROT(normal_AWPROT),
        .m_axi_ddr_AWQOS(normal_AWQOS),
        .m_axi_ddr_AWREGION(normal_AWREGION),
        .m_axi_ddr_AWUSER(normal_AWUSER),
        .m_axi_ddr_WVALID(normal_WVALID),
        .m_axi_ddr_WDATA(normal_WDATA),
        .m_axi_ddr_WSTRB(normal_WSTRB),
        .m_axi_ddr_WLAST(normal_WLAST),
        .m_axi_ddr_WID(normal_WID),
        .m_axi_ddr_WUSER(normal_WUSER),
        .m_axi_ddr_BREADY(normal_BREADY),
        .m_axi_ddr_BVALID(!factor_store && !fixed_dma && m_axi_ddr_BVALID),
        .m_axi_ddr_ARVALID(normal_ARVALID),
        .m_axi_ddr_ARADDR(normal_ARADDR),
        .m_axi_ddr_ARID(normal_ARID),
        .m_axi_ddr_ARLEN(normal_ARLEN),
        .m_axi_ddr_ARSIZE(normal_ARSIZE),
        .m_axi_ddr_ARBURST(normal_ARBURST),
        .m_axi_ddr_ARLOCK(normal_ARLOCK),
        .m_axi_ddr_ARCACHE(normal_ARCACHE),
        .m_axi_ddr_ARPROT(normal_ARPROT),
        .m_axi_ddr_ARQOS(normal_ARQOS),
        .m_axi_ddr_ARREGION(normal_ARREGION),
        .m_axi_ddr_ARUSER(normal_ARUSER),
        .m_axi_ddr_RREADY(normal_RREADY),
        .m_axi_ddr_RVALID(!fixed_dma && m_axi_ddr_RVALID),
        .nfill(normal_nfill),.nfill_ap_vld(normal_nfill_valid),.*);
    tstrf_io fixed_io(.ap_clk(clk),.ap_rst_n(!rst),.ap_start(dma_start && fixed_dma),
        .ap_done(fixed_done),.ap_ready(),.ap_idle(),.ap_return(fixed_status),
        .mode(dma_mode),.sparse_load,.sparse_commit,.src(dma_src),.dst(dma_dst),
        .to_pe_din(fixed_packet),.to_pe_full_n(load_ready),.to_pe_write(fixed_load_valid),
        .fetch_din(request_addr),.fetch_full_n(request_ready),.fetch_write(request_valid),
        .from_pe_dout(store_data),.from_pe_empty_n(store_valid),.from_pe_read(fixed_read),
        .additions_din(fixed_added),.additions_full_n(add_ready),.additions_write(fixed_add_valid),
        .nfill(fixed_nfill),.nfill_ap_vld(fixed_nfill_valid),
        .m_axi_ddr_AWVALID(fixed_AWVALID),
        .m_axi_ddr_AWADDR(fixed_AWADDR),
        .m_axi_ddr_AWID(fixed_AWID),
        .m_axi_ddr_AWLEN(fixed_AWLEN),
        .m_axi_ddr_AWSIZE(fixed_AWSIZE),
        .m_axi_ddr_AWBURST(fixed_AWBURST),
        .m_axi_ddr_AWLOCK(fixed_AWLOCK),
        .m_axi_ddr_AWCACHE(fixed_AWCACHE),
        .m_axi_ddr_AWPROT(fixed_AWPROT),
        .m_axi_ddr_AWQOS(fixed_AWQOS),
        .m_axi_ddr_AWREGION(fixed_AWREGION),
        .m_axi_ddr_AWUSER(fixed_AWUSER),
        .m_axi_ddr_WVALID(fixed_WVALID),
        .m_axi_ddr_WDATA(fixed_WDATA),
        .m_axi_ddr_WSTRB(fixed_WSTRB),
        .m_axi_ddr_WLAST(fixed_WLAST),
        .m_axi_ddr_WID(fixed_WID),
        .m_axi_ddr_WUSER(fixed_WUSER),
        .m_axi_ddr_BREADY(fixed_BREADY),
        .m_axi_ddr_ARVALID(fixed_ARVALID),
        .m_axi_ddr_ARADDR(fixed_ARADDR),
        .m_axi_ddr_ARID(fixed_ARID),
        .m_axi_ddr_ARLEN(fixed_ARLEN),
        .m_axi_ddr_ARSIZE(fixed_ARSIZE),
        .m_axi_ddr_ARBURST(fixed_ARBURST),
        .m_axi_ddr_ARLOCK(fixed_ARLOCK),
        .m_axi_ddr_ARCACHE(fixed_ARCACHE),
        .m_axi_ddr_ARPROT(fixed_ARPROT),
        .m_axi_ddr_ARQOS(fixed_ARQOS),
        .m_axi_ddr_ARREGION(fixed_ARREGION),
        .m_axi_ddr_ARUSER(fixed_ARUSER),
        .m_axi_ddr_RREADY(fixed_RREADY),
        .m_axi_ddr_BVALID(fixed_dma && m_axi_ddr_BVALID),
        .m_axi_ddr_RVALID(fixed_dma && m_axi_ddr_RVALID),.*);
endmodule

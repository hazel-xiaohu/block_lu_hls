module m9_peg_cluster #(parameter P=8)(
    input logic clk,rst, peg_link.control link[P], pool_link.master pool,
    output logic [8:0] next_gid,
    input logic [P-1:0] eligible,
    input logic prefetch_enable, descriptor_valid,
    input logic [63:0] descriptor_addr,
    input logic [10:0] descriptor_beats,
    output logic reservation,promote,
    output logic [2:0] reserved_pe,
    output logic [8:0] reserved_gid,
    output logic [P-1:0] busy,
    output logic [P-1:0][8:0] owner_gid,
    output logic done,error
);
    import block_task_pkg::*;
    wire [P-1:0] retire,failed;
    wire [P-1:0][8:0] returned_gid;
    peg_link lanes[P]();
    pool_link shared();
    wire stage_available,stage_loaded,stage_error;
    wire [P-1:0] background_read_ok;
    wire can_start_load=!busy[reserved_pe] || background_read_ok[reserved_pe];
    wire [2:0] staged_owner;
    wire [8:0] staged_gid;
    wire release_parent=retire[staged_owner] && owner_gid[staged_owner]==staged_gid;
    shared_pool #(.P(P)) arbiter(.clk,.rst,.local_port(lanes),.pool(shared));
    parent_input_stage input_stage(.clk,.rst,.reservation,.promote,.descriptor_valid,.can_start_load,
        .descriptor_addr,.descriptor_beats,.release_parent,.reserved_pe,.reserved_gid,
        .owner_gid,.available(stage_available),.loaded(stage_loaded),.fault(stage_error),
        .owner(staged_owner),.tag(staged_gid),.local_bus(shared),.pool);
    dag_dispatch #(.P(P)) scheduler(.*);
    for(genvar p=0;p<P;p++) begin: worker
        Block_Task_Descriptor desc;
        logic result_valid,ready,inflight,fault;
        logic [31:0] result_gid,status;
        always_comb begin
            desc='0;desc.gid=owner_gid[p];desc.opcode=opcode_t'(link[p].kind);
            desc.rows=link[p].rows;desc.cols=link[p].cols;
            desc.inner_dim=link[p].kind==2?link[p].cols:link[p].kind==3?64:link[p].rows;
        end
        wire owns=busy[p] && link[p].parent_tag==owner_gid[p];
        wire admit=owns && !inflight && !error && !link[p].finish;
        assign link[p].tile_ready=admit && ready;
        assign link[p].tile_error=fault;
        assign link[p].tile_done=result_valid && inflight && result_gid==owner_gid[p] && status==0;
        assign returned_gid[p]=link[p].parent_tag;
        assign failed[p]=fault || (result_valid && (!inflight || status!=0 || result_gid!=owner_gid[p])) ||
                         (link[p].finish && (!owns || inflight || link[p].tile_valid));
        assign retire[p]=owns && !inflight && link[p].finish && !error && !failed[p];
        always_ff @(posedge clk) begin
            if(rst) begin inflight<=0;fault<=0;end
            else begin
                if(link[p].tile_ready && link[p].tile_valid) inflight<=1;
                if(result_valid) begin inflight<=0;if(status!=0 || result_gid!=owner_gid[p])fault<=1;end
            end
        end
        ssssm_memory_tile #(.P(4),.SOURCE_SLOTS(64)) peg(
            .clk,.rst,.background_read_ok(background_read_ok[p]),.task_valid(admit && link[p].tile_valid),.task_ready(ready),.task_desc(desc),
            .dst_u(link[p].dst_u),.pivot_eps(link[p].eps),.panel_k(link[p].k),.panel_j(link[p].js),
            .panel_source_mask(link[p].source_mask),.panel_target_mask(link[p].target_mask),
            .panel_u_present(link[p].u_present),.panel_u(link[p].u_value),.panel_u_diag(link[p].diag),
            .store_l_mask(link[p].lmask),.store_u_mask(link[p].umask),
            .full_csc_options(link[p].full_csc_options),.chain_step(link[p].chain_step),.chain_lookahead(link[p].chain_lookahead),.identity_certified(1'b0),.variant(2'd2),.src(link[p].src),.dst(link[p].dst),
            .result_valid,.result_ready(1'b1),.result_status(status),.result_gid,
            .column_map(link[p].column_map),.cmd_index(link[p].cmd_index),.cmd_valid(link[p].cmd_valid),.cmd_key(link[p].cmd_key),
            .cmd_rows(link[p].cmd_rows),.cmd_users(link[p].cmd_users),.op_index(link[p].op_index),.op_valid(link[p].op_valid),
            .op_seq(link[p].op_seq),.op_col(link[p].op_col),.op_scalar(link[p].op_scalar),.op_rows(link[p].op_rows),
            .req_valid(lanes[p].req_valid),.req_ready(lanes[p].req_ready),.req_key(lanes[p].req_key),.req_rows(lanes[p].req_rows),
            .resp_valid(lanes[p].resp_valid),.resp_ready(lanes[p].resp_ready),.resp_last(lanes[p].resp_last),.resp_mask(lanes[p].resp_mask),
            .resp_row(lanes[p].resp_row),.resp_value(lanes[p].resp_value),
            .extra_tiles('0),.allow_fill(1'b0),.lookup_tile(),.value_tile(),.j(link[p].j),.k(),.vcol(),.vr(),
            .value_request(),.values_ready(),.values_valid(1'b0),.values('0),.l_source_mask('0),
            .a_target_mask(link[p].amask),.u_column_mask('0),.u_coeff('0),.add_ready(1'b1),
            .m_axi_ddr_ARADDR(lanes[p].araddr),.m_axi_ddr_ARLEN(lanes[p].arlen),.m_axi_ddr_ARVALID(lanes[p].arvalid),
            .m_axi_ddr_ARREADY(lanes[p].arready),.m_axi_ddr_RDATA(lanes[p].rdata),.m_axi_ddr_RVALID(lanes[p].rvalid),
            .m_axi_ddr_RREADY(lanes[p].rready),.m_axi_ddr_RLAST(lanes[p].rlast),.m_axi_ddr_RRESP(lanes[p].rresp),
            .m_axi_ddr_AWADDR(lanes[p].awaddr),.m_axi_ddr_AWLEN(lanes[p].awlen),.m_axi_ddr_AWVALID(lanes[p].awvalid),
            .m_axi_ddr_AWREADY(lanes[p].awready),.m_axi_ddr_WDATA(lanes[p].wdata),.m_axi_ddr_WSTRB(lanes[p].wstrb),
            .m_axi_ddr_WVALID(lanes[p].wvalid),.m_axi_ddr_WREADY(lanes[p].wready),.m_axi_ddr_WLAST(lanes[p].wlast),
            .m_axi_ddr_BVALID(lanes[p].bvalid),.m_axi_ddr_BREADY(lanes[p].bready),.m_axi_ddr_BRESP(lanes[p].bresp),
            .m_axi_ddr_BID('0),.m_axi_ddr_BUSER('0),.m_axi_ddr_RID('0),.m_axi_ddr_RUSER('0));
    end
endmodule

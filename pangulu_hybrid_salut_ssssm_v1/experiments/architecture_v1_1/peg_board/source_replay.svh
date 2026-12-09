    // Source-side AXI memory model only. The DDR address and returned row
    // stream are produced by the synthesizable board source service.
    wire [P-1:0][63:0] bank_base;
    for(genvar p=0;p<P;p++)assign bank_base[p]=64'(p)<<20;
    wire board_arvalid,board_rready,board_fault;
    wire [63:0] board_araddr;
    bit board_outstanding;
    int board_delay, board_reads;
    logic [255:0] board_data;
    wire board_arready=!board_outstanding && cycle%4!=1;
    wire board_rvalid=board_outstanding && board_delay==0;
    peg_source_ddr #(.P(P)) source_service(.clk,.rst,.base(bank_base),
        .req_valid(pool.req_valid),.req_ready(pool.req_ready),.req_owner(pool.req_owner),
        .req_key(pool.req_key),.req_rows(pool.req_rows),.resp_valid(pool.resp_valid),
        .resp_ready(pool.resp_ready),.resp_last(pool.resp_last),.resp_mask(pool.resp_mask),
        .resp_row(pool.resp_row),.resp_value(pool.resp_value),.fault(board_fault),
        .arvalid(board_arvalid),.arready(board_arready),.araddr(board_araddr),
        .rready(board_rready),.rvalid(board_rvalid),.rlast(1'b1),.rresp(2'b00),.rdata(board_data));
    always @(posedge clk)if(!rst)begin
        if(board_fault)$fatal(1,"board source DDR fault");
        if(board_arvalid && board_arready)begin
            if(board_araddr[4:0]!=0 || board_araddr[63:20]>=P)$fatal;
            for(int i=0;i<8;i++)board_data[32*i+:32]<=m9_value(int'(board_araddr>>20),
                1,int'(board_araddr[18:8]),int'(board_araddr[7:5])*8+i);
            board_delay<=4;board_reads++;board_outstanding<=1;
        end else if(board_delay!=0)board_delay<=board_delay-1;
        else if(board_rvalid && board_rready)board_outstanding<=0;
        if(done)begin
            if(board_outstanding || !pool.req_ready || board_reads==0)$fatal;
            $display("BOARD_SOURCE_REPLAY_PASS ar=%0d",board_reads);
        end
    end

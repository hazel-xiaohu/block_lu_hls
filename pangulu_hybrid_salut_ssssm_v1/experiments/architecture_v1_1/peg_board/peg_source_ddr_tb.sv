module peg_source_ddr_tb;
    bit clk,rst=1,req_valid,resp_ready,arready,rvalid,rlast=1;
    logic req_ready,resp_valid,resp_last,arvalid,rready,fault;
    logic [1:0] rresp=0;
    logic [2:0] req_owner=3;
    logic [10:0] req_key=17;
    logic [7:0][63:0] base='0;
    logic [63:0] req_rows,araddr;
    logic [255:0] rdata;
    logic [3:0] resp_mask;
    logic [3:0][31:0] resp_row,resp_value;
    int reads,outputs;
    always #5 clk=~clk;
    peg_source_ddr dut(.*);
    task check(input logic [63:0] rows);
        logic [63:0] seen;
        int groups,burst_addr;
        seen=0;reads=0;outputs=0;groups=0;
        for(int g=0;g<8;g++)groups+=int'(|rows[8*g+:8]);
        req_valid=1;req_rows=rows;
        @(negedge clk);req_valid=0;
        while(seen!=rows)begin
            if(arvalid)begin
                burst_addr=araddr; repeat(2)@(negedge clk);
                if(!arvalid || araddr!=burst_addr)$fatal;
                arready=1;@(negedge clk);arready=0;reads++;
                for(int w=0;w<8;w++)rdata[32*w+:32]=(burst_addr-32'h11100)/4+w+32'h3f800000;
                repeat(2)@(negedge clk);rvalid=1;@(negedge clk);rvalid=0;
            end else if(resp_valid)begin
                logic [260:0] held;
                held={resp_last,resp_mask,resp_row,resp_value};
                repeat(3)begin
                    @(negedge clk);
                    if(!resp_valid || held!=={resp_last,resp_mask,resp_row,resp_value} || !resp_mask)$fatal;
                end
                for(int l=0;l<4;l++)if(resp_mask[l])begin
                    if(resp_row[l]>=64 || !rows[resp_row[l]] || seen[resp_row[l]] ||
                       resp_value[l]!==32'h3f800000+resp_row[l])$fatal;
                    seen[resp_row[l]]=1;
                end
                if(resp_last!=(seen==rows))$fatal;
                resp_ready=1;@(negedge clk);resp_ready=0;outputs++;
            end else @(negedge clk);
        end
        if(fault || !req_ready || reads!=groups)$fatal;
    endtask
    // One aligned DDR beat supplies two packets. Exercise consecutive
    // transfers both with an always-ready sink and after the FIFO fills.
    task automatic check_pair(input bit stall, input bit interrupt);
        req_valid=1;req_rows=64'hff;
        @(negedge clk);req_valid=0;
        if(!arvalid)$fatal;
        arready=1;@(negedge clk);arready=0;
        for(int i=0;i<8;i++)rdata[32*i+:32]=32'h3f800000+i;
        rvalid=1;resp_ready=!stall;@(negedge clk);rvalid=0;
        while(!resp_valid)@(negedge clk);
        if(stall)begin
            repeat(12)begin
                @(negedge clk);
                if(!resp_valid || resp_last || req_ready || resp_row[0]!==0)$fatal;
            end
            if(dut.count!==2)$fatal(1,"FIFO did not absorb both packets");
        end
        if(interrupt)begin
            rst=1;@(negedge clk);rst=0;#1;
            if(resp_valid || !req_ready || fault)$fatal(1,"reset did not discard both packets");
        end else begin
            resp_ready=1;
            for(int beat=0;beat<2;beat++)begin
                if(!resp_valid || resp_mask!==4'hf || resp_last!==(beat==1) || req_ready)
                    $fatal(1,"missing packet or premature request release");
                for(int i=0;i<4;i++)
                    if(resp_row[i]!==4*beat+i || resp_value[i]!==32'h3f800000+4*beat+i)$fatal;
                @(negedge clk);
            end
            resp_ready=0;
            if(!req_ready || resp_valid || fault)$fatal;
        end
    endtask
    initial begin repeat(3000)@(posedge clk);$fatal(1,"source timeout");end
    initial begin
        @(negedge clk);rst=0;base[3]=64'h10000;
        check(64'hffffffffffffffff);check(64'h8101000080051003);check(64'h8000000000000000);
        check_pair(0,0);check_pair(1,0);check_pair(1,1);check_pair(0,0);
        req_valid=1;req_rows=1;@(negedge clk);req_valid=0;
        arready=1;@(negedge clk);arready=0;rvalid=1;rresp=2;@(negedge clk);rvalid=0;
        if(!fault || resp_valid)$fatal;
        $display("BOARD_SOURCE_DDR_PASS dense=1 sparse=1 tail=1 stalls=1 rresp_error=1 consecutive=2 full_recovery=1 full_reset=1");$finish;
    end
endmodule

module control_tb;
    bit clk,resetn,awvalid,wvalid,arvalid,bready,rready,array_done,array_fault;
    logic [7:0] awaddr,araddr,child_accept=0,child_ack=0;
    logic [31:0] wdata,rdata;
    logic [3:0] wstrb=15;
    logic [1:0] bresp,rresp;
    logic awready,wready,arready,bvalid,rvalid,array_rst,dag_clear,dag_write;
    logic [8:0] dag_index;
    logic [26:0] dag_parents;
    int entries;
    always #5 clk=~clk;
    always @(posedge clk) if(resetn && dag_write)begin
        if(!array_rst || dag_index!=0 || dag_parents!='1)$fatal;
        entries++;
    end
    peg_board_control dut(.*);
    task wr(input int offset,input int value,input bit data_first,input int resp);
        if(data_first)begin
            wvalid=1;wdata=value;@(negedge clk);wvalid=0;
            repeat(2)@(negedge clk);
            awvalid=1;awaddr=offset;@(negedge clk);awvalid=0;
        end else begin
            awvalid=1;awaddr=offset;@(negedge clk);awvalid=0;
            wvalid=1;wdata=value;@(negedge clk);wvalid=0;
        end
        repeat(2)@(negedge clk);
        if(!bvalid || bresp!=resp || awready || wready)$fatal;
        bready=1;@(negedge clk);bready=0;
    endtask
    task rd(input int offset,input int value);
        araddr=offset;arvalid=1;@(negedge clk);arvalid=0;
        repeat(2)@(negedge clk);
        if(!rvalid || rresp!=0 || rdata!=value || arready)$fatal;
        rready=1;@(negedge clk);rready=0;
    endtask
    initial begin
        @(negedge clk);resetn=1;
        wr(0,1,0,0);wr(0,2,1,2);
        wr(4,0,1,0);wr(8,27'h7ffffff,0,0);
        wr(0,2,1,0);
        if(array_rst || entries!=1)$fatal;
        child_accept=4;@(negedge clk);child_accept=0;
        repeat(3)@(negedge clk);child_ack=4;@(negedge clk);child_ack=0;
        wr(0,1,1,2);array_done=1;@(negedge clk);array_done=0;
        rd('h18,4);rd('h0c,(1<<22)|2);
        wr(0,1,0,0);rd('h0c,0);
        $display("BOARD_CONTROL_PASS reload=1 counters=1 independent_axi_channels=1 backpressure=1");
        $finish;
    end
endmodule

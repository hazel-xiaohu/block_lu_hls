`timescale 1ns/1ps
module ownership_tb;
    logic clk=0,rst=1;always #2 clk=~clk;
    logic [7:0] retire=0,failed=0,busy;
    logic [7:0][8:0] returned_gid=0,owner_gid;
    logic done,error;
    wire prefetch_enable=0,stage_available=0,stage_loaded=0,stage_error=0;
    wire [8:0] next_gid;wire [7:0] eligible='1;
    wire reservation,promote;wire [2:0] reserved_pe;wire [8:0] reserved_gid;
    dag_dispatch #(.N(9),.ROM("ownership_test.mem")) dut(.*);
    task automatic fill;
        rst=1;retire=0;failed=0;repeat(2)@(negedge clk);rst=0;
        repeat(8)@(negedge clk);
        if(busy!==8'hff || owner_gid[7]!=7 || dut.issued[8])$fatal(1,"eight owners");
        returned_gid=owner_gid;
    endtask
    initial begin
        fill();
        // GID 8 requires successful commits from GIDs 0 and 7.
        retire=8'h80;@(negedge clk);retire=0;repeat(2)@(negedge clk);
        if(dut.issued[8])$fatal(1,"released after only one parent");
        retire=8'h4f;@(negedge clk);retire=0;@(negedge clk);
        if(owner_gid[0]!=8 || !busy[0] || !dut.issued[8])$fatal(1,"release/redispatch");
        returned_gid=owner_gid;retire=busy;@(negedge clk);retire=0;
        if(!done || error)$fatal(1,"out of order completion");
        fill();returned_gid[0]=7;retire=1;@(negedge clk);retire=0;
        if(!error || dut.committed[0] || dut.issued[8])$fatal(1,"wrong GID");
        fill();failed[0]=1;@(negedge clk);failed=0;
        if(!error || dut.committed[0] || dut.issued[8])$fatal(1,"failed parent");
        $display("M9_OWNER_PASS owners=8 out_of_order=1 wrong_gid=1 error=1");$finish;
    end
endmodule

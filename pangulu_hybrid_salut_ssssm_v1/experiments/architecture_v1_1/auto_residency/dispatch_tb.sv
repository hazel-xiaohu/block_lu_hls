module dispatch_tb;
    bit clk,rst=1,accept,successor_valid;
    logic [8:0] gid=23,successor_gid=23;
    logic [31:0] target_id=19,successor_target=19;
    logic [1:0] kind=3,successor_kind=3;
    wire retained,owner_ok;
    wire [2:0] step;
    always #5 clk=~clk;
    resident_dispatch dut(.*);
    task tick; @(negedge clk); endtask
    task check(input int expected,input bit ok);
        #1;if(step!==expected[2:0] || owner_ok!==ok)$fatal(1,"dispatch mismatch");
    endtask
    initial begin
        tick();rst=0;check(0,1);
        successor_valid=1;successor_gid=24;check(0,1);
        successor_gid=23;successor_target=18;check(0,1);
        successor_target=19;successor_kind=1;check(0,1);
        successor_kind=3;repeat(4)begin check(1,1);tick();end
        accept=1;tick();accept=0;check(2,1);
        target_id=20;check(4,0);gid=24;target_id=19;check(4,0);
        gid=23;kind=1;check(4,0);
        kind=3;check(2,1);accept=1;tick();check(3,1);tick();
        successor_valid=0;check(4,1);tick();accept=0;
        if(retained)$fatal;check(0,1);
        successor_valid=1;accept=1;tick();rst=1;tick();accept=0;rst=0;
        if(retained)$fatal;
        $display("DISPATCH_OWNER_PASS");$finish;
    end
endmodule

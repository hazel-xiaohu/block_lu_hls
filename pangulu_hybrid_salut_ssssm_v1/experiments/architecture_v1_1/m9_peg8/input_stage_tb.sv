`timescale 1ns/1ps
module input_stage_tb;
    logic clk=0,rst=1;
    always #2 clk=~clk;
    logic reservation=0,promote=0,descriptor_valid=0,release_parent=0,can_start_load=0;
    logic [63:0] descriptor_addr=64'hfe0;
    logic [10:0] descriptor_beats=1033;
    logic [2:0] reserved_pe=2;
    logic [8:0] reserved_gid=101;
    logic [7:0][8:0] owner_gid='0;
    wire available,loaded,fault;
    wire [8:0] tag;
    wire [2:0] owner;
    pool_link local_bus(), pool();
    parent_input_stage dut(.*);
    int cycle=0,remaining=0,reads=0,address=0;
    logic inject_error=0;
    function automatic logic [255:0] data_at(input int addr);
        for(int i=0;i<8;i++)data_at[32*i+:32]=addr+i;
    endfunction
    assign pool.arready=remaining==0 && cycle%3!=0;
    assign pool.rvalid=remaining>0 && cycle%4!=0;
    assign pool.rresp=inject_error?2:0;
    assign pool.rlast=remaining==1;
    assign pool.rdata=data_at(address);
    always @(posedge clk) begin
        cycle<=cycle+1;
        if(cycle>30000)$fatal(1,"prefetch test timed out");
        if(rst) begin remaining<=0;reads<=0;end
        else if(pool.arready && pool.arvalid) begin
            if(pool.araddr[11:0]+32*(int'(pool.arlen)+1)>4096)$fatal(1,"4KiB boundary");
            address<=pool.araddr;remaining<=int'(pool.arlen)+1;reads<=reads+1;
        end else if(pool.rvalid && pool.rready)begin remaining<=remaining-1;address<=address+32;end
    end

    task automatic demand(input int addr,beats);
        local_bus.araddr=addr;local_bus.arlen=beats-1;local_bus.arvalid=1;
        do @(posedge clk);while(!local_bus.arready);
        @(negedge clk);local_bus.arvalid=0;
        for(int i=0;i<beats;i++)begin
            local_bus.rready=0;
            repeat(2)@(negedge clk);
            local_bus.rready=1;
            do @(posedge clk);while(!local_bus.rvalid);
            if(local_bus.rdata!==data_at(addr+32*i) || local_bus.rlast!==(i+1==beats) ||
               local_bus.rresp!==0)$fatal(1,"wrong response");
            @(negedge clk);
        end
        local_bus.rready=0;
    endtask

    initial begin
        int before_replay,n;
        local_bus.arvalid=0;local_bus.rready=0;local_bus.read_owner=2;
        repeat(3)@(negedge clk);rst=0;
        reservation=1;descriptor_valid=1;repeat(5)@(negedge clk);
        if(pool.arvalid || reads || loaded)$fatal(1,"prefetch before compute window");
        can_start_load=1;
        // Interleave another PEG's burst with a maximum-size fill.
        repeat(15)@(negedge clk);local_bus.read_owner=3;demand('h30000,8);
        wait(loaded);@(negedge clk);owner_gid[2]=101;promote=1;
        @(negedge clk);promote=0;reservation=0;descriptor_valid=0;
        local_bus.read_owner=3;demand('hfe0,1); // same address, different PEG
        local_bus.read_owner=2;owner_gid[2]=100;
        demand('hfe0,1); // correct PEG, old GID
        owner_gid[2]=101;before_replay=reads;
        for(int offset=0;offset<1033;offset+=n)begin
            n=1033-offset<13?1033-offset:13;
            // AXI bursts cannot cross a page on the local side either.
            if(n>128-((127+offset)%128))n=128-((127+offset)%128);
            demand('hfe0+32*offset,n);
        end
        if(!available || reads!=before_replay || fault)$fatal(1,"cache read/retirement");
        reservation=1;descriptor_valid=1;descriptor_beats=1;inject_error=1;
        wait(fault);@(negedge clk);
        if(loaded || available)$fatal(1,"failed prefetch published");
        rst=1;reservation=0;descriptor_valid=0;inject_error=0;
        repeat(2)@(negedge clk);rst=0;
        reservation=1;descriptor_valid=1;descriptor_beats=0;
        wait(loaded);@(negedge clk);promote=1;
        @(negedge clk);promote=0;reservation=0;descriptor_valid=0;
        if(!available || fault || reads)$fatal(1,"empty input/reset");
        $display("M9_INPUT_STAGE_PASS max_beats=1033 page_split=1 other_reader=1 wrong_gid=1 stalled_replay=1 read_error=1 empty=1");
        $finish;
    end
endmodule

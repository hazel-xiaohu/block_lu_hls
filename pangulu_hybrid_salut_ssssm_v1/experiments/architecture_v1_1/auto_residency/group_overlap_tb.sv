`timescale 1ns/1ps
module group_overlap_tb;
    bit clk,rst,start,run,getrf,skip_numeric;
    always #3 clk=!clk;
    logic [63:0][5:0] mapping, logical_col;
    wire [5:0] k;
    wire [3:0][5:0] j;
    wire [3:0] issue;
    wire [3:0][63:0] remaining;
    logic [3:0][7:0][31:0] workspace;
    logic [7:0] flight;
    wire pending=|flight;
    wire finished;
    always_ff @(posedge clk)
        flight<=rst || start ? 0 : {flight[6:0],|issue};
    always_comb begin
        foreach(workspace[p,r]) workspace[p][r]=skip_numeric && j[p]==2 ? 0 : 32'h3f800000;
    end
    // Only pivot zero produces updates. The test holds writes in flight
    // for eight clocks so even a skipped final group must honor the barrier.
    panel_step #(.SKIP_EMPTY_SCALE(1),.OVERLAP_GROUPS(1)) dut(
        .clk,.rst,.start,.run,.getrf,.early_empty(1'b1),.rows(7'd3),.cols(7'd3),.eps('0),
        .mapping,.logical_col,.k,.target_j(j),.source_pattern(k==0 ? 64'h4 : '0),
        .target_pattern('1),.u_present('1),.u_value('0),.u_diag(32'h3f800000),
        .workspace,.divide(),.grant(1'b1),.div_done(1'b1),.quotient(32'h3f800000),
        .remaining,.issue,.consumed(remaining),.pending,.finished);
    task automatic check(input bit use_getrf, input int first,second, input bit zero_second);
        bit [2:0] issued;
        bit prev_pending;
        int ticks, last_k, overlap, tail_wait;
        @(negedge clk);start=1;run=0;getrf=use_getrf;skip_numeric=zero_second;
        for(int c=0;c<64;c++)mapping[c]=c;
        mapping[1]=first;mapping[first]=1;mapping[2]=second;mapping[second]=2;
        for(int c=0;c<64;c++)logical_col[mapping[c]]=c;
        @(negedge clk);start=0;
        issued=0;ticks=0;last_k=0;prev_pending=0;overlap=0;tail_wait=0;
        while(!finished)begin
            run=ticks%7!=6;
            @(posedge clk);
            if(k!=last_k && (prev_pending || pending))$fatal(1,"cross-pivot hazard");
            if(run && k==0 && dut.state==dut.GROUP_READ && pending)overlap++;
            if(run && dut.state==dut.DRAIN)begin
                if(dut.group_id!=15)$fatal(1,"interior group drain");
                if(pending)tail_wait++;
            end
            for(int p=0;p<4;p++)if(issue[p])begin
                if(k!=0 || j[p]==0 || j[p]>2 || issued[j[p]] ||
                   (j[p]==2 && !issued[1]) || remaining[p]!=64'h4)
                    $fatal(1,"unexpected panel update");
                issued[j[p]]=1;
            end
            prev_pending=pending;last_k=k;
            if(++ticks>250)$fatal(1,"panel timeout");
            @(negedge clk);
        end
        if(issued!=(zero_second ? 3'b010 : 3'b110) || !overlap || !tail_wait || pending)
            $fatal(1,"missing overlap, tail drain or update");
        $display("PANEL_GROUP_PASS getrf=%0d groups=%0d,%0d numeric_skip=%0d overlap=%0d tail_wait=%0d",
                 use_getrf,first/4,second/4,zero_second,overlap,tail_wait);
    endtask
    initial begin
        rst=1;repeat(2)@(negedge clk);rst=0;
        check(0,52,56,0);check(1,52,56,0); // final group structurally empty
        check(0,56,60,0);check(1,56,60,0); // final group issues an update
        check(1,56,60,1);                  // final GETRF coefficient is zero
        $finish;
    end
endmodule

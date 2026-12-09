`timescale 1ns/1ps
// One pivot in both implementations. Pause run independently of read/send
// to check that only a fired send advances the selected slice.
module scale_slice_tb;
    bit clk; always #3 clk=!clk;
    bit rst,start,run,getrf,early_empty;
    logic [6:0] rows;
    logic [63:0] pattern;
    wire [1:0] done,fetch;
    wire [1:0][3:0] slice,mask;
    for(genvar mode=0;mode<2;mode++)begin
        panel_step #(.SKIP_EMPTY_SCALE(mode!=0)) panel(
            .clk,.rst,.start,.run,.getrf,.early_empty,.rows,.cols(7'd1),.eps('0),
            .mapping('0),.logical_col('0),.source_pattern(pattern),.target_pattern('0),
            .u_present('0),.u_value('0),.u_diag(32'h3f800000),.workspace('0),
            .grant(1'b1),.div_done(1'b1),.quotient(32'h3f800000),
            .consumed('0),.pending(1'b0),.finished(done[mode]),
            .read_stripe(fetch[mode]),.slice(slice[mode]),.scale(mask[mode]));
    end
    task automatic check(input bit g,e,input int n,input logic [63:0] source);
        logic [63:0] expected,seen[2];
        int reads[2],prev[2],ticks,live;
        bit checked_read[2];
        @(negedge clk);start=1;run=0;getrf=g;early_empty=e;rows=n;pattern=source;
        expected=source & (64'hffff_ffff_ffff_ffff>>(64-n));
        if(g)expected[0]=0;
        live=0;
        for(int s=0;s<16;s++)live+=(expected[4*s+:4]!=0);
        foreach(seen[i])begin seen[i]=0;reads[i]=0;prev[i]=-1;checked_read[i]=0;end
        @(negedge clk);start=0;ticks=0;
        while(!(&done))begin
            run=ticks%5<3;
            @(posedge clk);
            for(int m=0;m<2;m++)begin
                if(fetch[m])begin
                    if(!run || checked_read[m] || int'(slice[m])<=prev[m])$fatal(1,"scale read order");
                    checked_read[m]=1;reads[m]++;prev[m]=slice[m];
                end
                // Zero lane masks are valid sends only in the full-scan reference.
                if(mask[m]!=0)begin
                    if(!run || !checked_read[m] || prev[m]!=slice[m] ||
                       mask[m]!==expected[4*slice[m]+:4] || seen[m][4*slice[m]+:4]!=0)
                        $fatal(1,"scale send");
                    seen[m][4*slice[m]+:4]=mask[m];checked_read[m]=0;
                end else if(m==0 && run && checked_read[m] && !fetch[m])checked_read[m]=0;
            end
            if(++ticks>200)$fatal(1,"timeout");
            @(negedge clk);
        end
        if(seen[0]!==expected || seen[1]!==expected || reads[1]!=live ||
           reads[0]!=(e && !g && expected==0 ? 0 : (n+3)/4))
            $fatal(1,"slice coverage rows=%0d mask=%h",n,source);
        $display("SCALE_SLICE_PASS getrf=%0d early_empty=%0d rows=%0d mask=%h dense=%0d compact=%0d",g,e,n,source,reads[0],reads[1]);
    endtask
    initial begin
        rst=1;repeat(2)@(negedge clk);rst=0;
        check(1,0,64,64'h1);check(0,0,64,0);check(0,1,64,0);
        check(0,1,64,64'h8000_0000_0000_0000);
        check(1,0,64,64'hffff_ffff_ffff_ffff);
        check(0,1,13,64'hffff_ffff_ffff_1101);
        check(1,0,1,64'hffff_ffff_ffff_ffff);
        check(0,1,64,64'h0010_0002_0000_0508);
        $finish;
    end
endmodule

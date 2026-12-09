// Drive the same request/return handshake as the PEG, with deliberately
// adversarial scatter lanes in addition to board-style single-stripe beats.
module banks_tb;
    bit clk,rst=1,panel,cancel,dispatch,cmd_valid,req_ready,resp_valid,resp_last;
    always #3 clk=~clk;
    logic [5:0] panel_slot;
    logic [3:0] panel_slice,panel_write,resp_mask,cmd_users,final_issue;
    logic [3:0][31:0] panel_data,resp_row,resp_value;
    logic [63:0] cmd_rows='1;
    logic [10:0] cmd_key=0;
    logic [3:0][15:0] op_seq;
    logic [3:0][3:0][5:0] read_row,prefetch_row;
    wire req_valid,resp_ready,drained;
    wire [15:0] cmd_index;
    wire [3:0] allocated,source_ready;
    wire [3:0][3:0][31:0] read_value;
    wire [3:0][3:0] read_hit;
    logic [31:0] model[64][64];
    int reads=0,replays=0;
    peg_source_load dut(.req_key(),.req_rows(),.*);
    task tick;
        @(posedge clk); #1;
    endtask
    task verify(input bit pivot);
        for (int p=0;p<4;p++) for(int b=0;b<4;b++) if(!pivot || b==0) begin
            int slot;
            slot=panel?panel_slot:op_seq[p][5:0];
            if (read_hit[p][b]!==1 || read_value[p][b]!==model[slot][read_row[p][b]])
                $fatal(1,"slot=%0d owner=%0d lane=%0d row=%0d",slot,p,b,read_row[p][b]);
            reads++;
        end
    endtask
    task beat(input bit [3:0][31:0] rr,input bit [31:0] base,input bit last,
              input int slot,input int expected_wait);
        int wait_count;
        resp_row=rr;resp_mask='1;resp_valid=1;resp_last=last; wait_count=0;
        for(int l=0;l<4;l++)resp_value[l]=base+l;
        #1;
        while (!resp_ready) begin
            if(wait_count>=4 || source_ready!='0)$fatal(1,"early completion/timeout");
            tick(); wait_count++; #1;
        end
        if(wait_count!=expected_wait)$fatal(1,"replay count %0d",wait_count);
        for(int l=0;l<4;l++)model[slot][rr[l][5:0]]=base+l;
        tick();resp_valid=0;resp_last=0;replays+=wait_count;
    endtask
    initial begin
        final_issue=0;req_ready=0;panel_write=0;op_seq=0;cmd_users='1;
        read_row=0;prefetch_row=0;resp_mask=0;
        tick();rst=0;panel=1;
        for(int s=0;s<64;s++)for(int g=0;g<16;g++)begin
            panel_slot=s;panel_slice=g;panel_write='1;
            for(int b=0;b<4;b++)begin
                panel_data[b]=32'h41000000+s*64+g*4+b;
                model[s][g*4+b]=panel_data[b];
                for(int p=0;p<4;p++)prefetch_row[p][b]=g*4+b;
            end
            read_row=prefetch_row;
            tick();verify(0); // same-edge write forwarding on every bank
        end
        panel_write=0;panel=0;
        for(int g=0;g<64;g++)begin
            for(int p=0;p<4;p++)begin
                op_seq[p]=(13*p+g)%64;
                for(int b=0;b<4;b++)prefetch_row[p][b]=4*((g+p+b)%16)+b;
            end
            read_row=prefetch_row;tick();verify(0);
            for(int p=0;p<4;p++)prefetch_row[p][0]=(g+11*p)%64;
            read_row=prefetch_row;tick();verify(1);
        end
        dispatch=1;tick();dispatch=0;cmd_valid=1;
        for(int s=0;s<80;s++)begin
            for(int p=0;p<4;p++)op_seq[p]=s;
            req_ready=1;#1;if(!req_valid || cmd_index!=s)$fatal;
            tick();req_ready=0;
            beat({32'd26,32'd18,32'd10,32'd2},32'h40000000+s*16,0,s%64,3);
            for(int p=0;p<4;p++)prefetch_row[p][0]=2;
            read_row=prefetch_row;
            beat({32'd2,32'd2,32'd4,32'd1},32'h40400000+s*16,1,s%64,0);
            if(source_ready!=='1)$fatal;
            verify(1);
            // Every delayed write has reached its addressed row.
            for(int j=0;j<4;j++)begin
                for(int p=0;p<4;p++)prefetch_row[p][0]=2+8*j;
                read_row=prefetch_row;tick();verify(1);
            end
            final_issue='1;tick();final_issue=0;
        end
        // Abort halfway through a conflicting LAST beat. The sender retains
        // the beat until READY and the canceled slot must never become ready.
        req_ready=1;tick();req_ready=0;resp_valid=1;resp_last=1;
        resp_mask='1;resp_row={32'd24,32'd16,32'd8,32'd0};#1;
        if(resp_ready)$fatal;
        tick();cancel=1;#1;if(!resp_ready)$fatal;tick();cancel=0;resp_valid=0;
        if(source_ready!='0 || !drained)$fatal;
        $display("BANKS_PASS reads=%0d pivots=64 slots=64 commands=80 replay_cycles=%0d cancel=1",reads,replays);
        $finish;
    end
endmodule

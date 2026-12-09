module column_tb;
    bit clk,reset=1,start,stripe_ready;
    logic [31:0] begin_idx,end_idx;
    logic [5:0] column=17;
    wire read_enable,stripe_valid,done,success;
    wire [9:0] read_addr;
    wire [8:0] stripe_addr;
    wire [63:0] pattern;
    wire [255:0] stripe_data;
    logic [255:0] ram[1024],read_data;
    always #5 clk=~clk;
    always_ff @(posedge clk)if(read_enable)read_data<=ram[read_addr];
    sparse_column_load dut(.*);
    task check(input int first,count,stride,corrupt);
        logic [63:0] expected;
        logic [31:0] data[64];
        logic [7:0] served;
        bit stalled;
        logic [255:0] held;
        logic [8:0] held_addr;
        int cycles;
        begin
            expected=0;served=0;stalled=0;cycles=0;
            for(int i=0;i<count;i++)begin
                int n,r;logic [31:0] value;
                n=first+i;r=i*stride;
                if(i==4 && corrupt==1)r=(i-1)*stride;
                if(i==0 && corrupt==2)r=67;
                value=i==0?32'h80000000:(i==1?0:32'h3f800000+i);
                ram[n/4][64*(n%4)+:64]={value,32'(r)};
                if(r<64)begin expected[r]=1;data[r]=value;end
            end
            begin_idx=first;end_idx=first+count;start=1;
            @(negedge clk);start=0;
            while(!done)begin
                stripe_ready=(cycles%5)==2;
                #1;
                if(stalled && (!stripe_valid || held!==stripe_data || held_addr!==stripe_addr))$fatal(1,"unstable under backpressure");
                stalled=stripe_valid && !stripe_ready;
                if(stalled)begin held=stripe_data;held_addr=stripe_addr;end
                if(stripe_valid && stripe_ready)begin
                    int g;g=stripe_addr[8:6];
                    if(corrupt || served[g] || stripe_addr[5:0]!=column || expected[8*g+:8]==0)$fatal(1,"address");
                    for(int b=0;b<8;b++)if(stripe_data[32*b+:32] !== (expected[8*g+b]?data[8*g+b]:32'd0))$fatal(1,"value bits");
                    served[g]=1;
                end
                cycles++;if(cycles>100)$fatal(1,"timeout");
                @(negedge clk);
            end
            if(success!=(corrupt==0))$fatal(1,"status");
            if(success)begin
                if(pattern!==expected)$fatal(1,"commit pattern");
                for(int g=0;g<8;g++)if(served[g]!=(|expected[8*g+:8]))$fatal(1,"coverage");
            end
            @(negedge clk);
        end
    endtask
    initial begin
        @(negedge clk);reset=0;
        for(int align=0;align<4;align++)for(int n=1;n<=9;n++)check(align,n,7,0);
        check(4032,64,1,0);check(4095,1,1,0);check(1,8,1,1);check(0,8,1,1);check(0,2,1,2);
        $display("SPARSE_COLUMN_PASS");$finish;
    end
endmodule

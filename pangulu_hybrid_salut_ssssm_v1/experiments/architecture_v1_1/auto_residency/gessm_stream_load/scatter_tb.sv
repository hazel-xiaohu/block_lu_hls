module scatter_tb;
    bit clk=0,reset,start,pointer_write,payload_write,emit,ready;
    always #3 clk=~clk;
    logic [6:0] pointer_index;
    logic [31:0] pointer_data;
    logic [9:0] payload_index;
    logic [255:0] payload;
    wire accepted,fetch,valid,done;
    wire [7:0] bank_write, output_mask;
    wire [7:0][8:0] bank_addr;
    wire [7:0][31:0] bank_data;
    wire [8:0] fetch_addr,output_addr;
    wire [63:0] column_pattern;
    csc4_scatter dut(.*);
    logic [31:0] mem[8][512], q[8];
    always @(posedge clk) for(int b=0;b<8;b++)begin
        if(bank_write[b]) mem[b][bank_addr[b]]<=bank_data[b];
        if(fetch) q[b]<=mem[b][fetch_addr];
    end
    int row[5], col[5], pos, observed, tick, checkmask;
    initial begin
        @(negedge clk); reset=1; @(negedge clk); reset=0;
        // Empty columns, two column boundaries in a beat, masked tail,
        // then bank conflict, invalid row, and cross-beat nonmonotonicity.
        for(int trial=0;trial<5;trial++)begin
            start=1;@(negedge clk);start=0;
            row='{0,1,2,3,12}; col='{0,0,2,5,5};
            if(trial==1) row[1]=8;
            if(trial==2) row[4]=70;
            if(trial==3) row[4]=3;
            pos=0;
            for(int c=0;c<=64;c++)begin
                pointer_write=1;pointer_index=c;pointer_data=pos;
                if(trial!=4) while(pos<5 && col[pos]==c)pos++;
                @(negedge clk);
            end
            pointer_write=0;
            if(trial!=4) for(int w=0;w<2;w++)begin
                payload='1; payload_index=w;
                for(int i=4*w;i<5 && i<4*w+4;i++)
                    payload[64*(i%4)+:64]={32'(32'h12340000+i),32'(row[i])};
                payload_write=1; @(negedge clk);
            end
            payload_write=0; #1;
            if(accepted!==(trial==0))$fatal(1,"eligibility trial %0d",trial);
            if(trial==0)begin
                emit=1;observed=0;tick=0;
                while(observed<512)begin
                    ready=(tick%5!=1 && tick%5!=2);
                    #1;
                    if(valid)begin
                        if(output_addr!=observed)$fatal(1,"output order");
                        checkmask=0;
                        for(int i=0;i<5;i++)
                            if(col[i]==observed%64 && row[i]/8==observed/64)begin
                                checkmask|=1<<(row[i]%8);
                                if(q[row[i]%8]!==32'h12340000+i)$fatal(1,"value");
                            end
                        if(output_mask!==checkmask[7:0])$fatal(1,"mask");
                        if(done!==(observed==511 && ready))$fatal(1,"done handshake");
                        if(ready)observed++;
                    end
                    tick++; @(negedge clk);
                end
                emit=0;@(negedge clk);
            end
        end
        $display("SCATTER_PASS emit=512 stalls=enabled conflict=1 invalid_row=1 unordered=1 empty=1");
        $finish;
    end
endmodule

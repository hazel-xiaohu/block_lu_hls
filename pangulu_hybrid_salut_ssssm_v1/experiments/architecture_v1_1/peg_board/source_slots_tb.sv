module source_slots_tb;
    bit clk, rst=1,panel,cancel,dispatch,cmd_valid,resp_valid,resp_last;
    logic req_ready=1;
    logic [5:0] panel_slot;
    logic [3:0] panel_slice,panel_write,cmd_users,resp_mask,final_issue;
    logic [3:0][31:0] panel_data,resp_row,resp_value;
    logic [63:0] cmd_rows='1;
    logic [10:0] cmd_key=0;
    logic [3:0][15:0] op_seq;
    logic [3:0][3:0][5:0] read_row;
    wire [15:0] cmd_index,ref_index;
    wire req_valid,resp_ready,drained,ref_req,ref_ready,ref_drained;
    wire [3:0] allocated,source_ready,ref_alloc,ref_complete;
    wire [3:0][3:0][31:0] read_value,ref_value;
    always #5 clk=~clk;
    peg_source_load dut(.req_key(),.req_rows(),.*);
    baseline_slots baseline(.cmd_index(ref_index),.req_valid(ref_req),.resp_ready(ref_ready),
        .drained(ref_drained),.allocated(ref_alloc),.source_ready(ref_complete),.read_value(ref_value),
        .req_key(),.req_rows(),.*);
    task tick;
        @(negedge clk);
        if({cmd_index,req_valid,resp_ready,drained,allocated,source_ready,read_value} !==
           {ref_index,ref_req,ref_ready,ref_drained,ref_alloc,ref_complete,ref_value})
            $fatal(1,"source slot differential mismatch");
    endtask
    initial begin
        // Initialize explicitly so X/X cannot hide stale data.
        tick();rst=0;panel=1;
        for(int slot=0;slot<64;slot++)for(int group=0;group<16;group++)begin
            panel_slot=slot;panel_slice=group;panel_write='1;
            for(int i=0;i<4;i++)panel_data[i]=32'h3f000000+(64*slot+4*group+i);
            tick();
        end
        panel_write=0;
        for(int slot=0;slot<64;slot++)for(int group=0;group<16;group++)begin
            panel_slot=slot;
            for(int p=0;p<4;p++)for(int i=0;i<4;i++)read_row[p][i]=(4*group+i+p)%64;
            tick();
            for(int p=0;p<4;p++)for(int i=0;i<4;i++)
                if(read_value[p][i] !== 32'h3f000000+64*slot+read_row[p][i])$fatal;
        end
        panel=0;dispatch=1;tick();dispatch=0;
        for(int seq=0;seq<80;seq++)begin
            cmd_valid=1;cmd_users='1;final_issue=0;
            for(int p=0;p<4;p++)op_seq[p]=seq;
            tick(); // keep the command list live between iterations
            req_ready=0;resp_valid=1;resp_last=1;resp_mask='1;
            for(int i=0;i<4;i++)begin resp_row[i]=(i==3)?2:i;resp_value[i]=seq*4+i;end
            tick();resp_valid=0;resp_last=0;
            for(int p=0;p<4;p++)read_row[p][0]=2;
            tick();if(source_ready!='1 || read_value[0][0]!==32'(seq*4+3))$fatal;
            final_issue='1;tick();final_issue=0;req_ready=1;
        end
        $display("BOARD_SLOT_EQ_PASS slots=64 rows=64 wrapped_commands=80 panel=1 duplicates=1");
        $finish;
    end
endmodule

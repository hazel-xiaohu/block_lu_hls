// Each owner has an independent read replica. On updates lane b only reads
// rows congruent to b modulo L. Lane zero can also request any GESSM pivot.
module peg_source_banks #(parameter P=4,L=16/P,SLOTS=64,SW=$clog2(SLOTS)) (
    input logic clk, reset_transfer, panel, store_enable, receive,
    input logic [SW-1:0] write_slot, panel_slot,
    input logic [3:0] panel_slice, resp_mask,
    input logic [L-1:0] panel_write,
    input logic [L-1:0][31:0] panel_data,
    input logic [3:0][31:0] resp_row,resp_value,
    output wire beat_fits,
    input logic [P-1:0][15:0] op_seq,
    input logic [P-1:0][L-1:0][5:0] read_row,prefetch_row,
    output wire [P-1:0][L-1:0][31:0] read_value,
    output wire [P-1:0][L-1:0] hit
);
    // A sender holds a conflicting beat stable until every distinct row
    // has been written. Equal rows are consumed together, last word wins.
    logic [3:0] written;
    wire [3:0] pending = resp_mask & ~written;
    wire [3:0] served_by[8];
    logic [3:0] served;
    always_comb begin
        served='0;
        for (int b=0;b<8;b++) served |= served_by[b];
    end
    assign beat_fits=(pending & ~served)==0;
    always_ff @(posedge clk) begin
        if (reset_transfer || panel || !store_enable) written<=0;
        else if (receive) written<=beat_fits ? '0 : written | served;
    end
    wire [P-1:0][7:0][31:0] data_q;
    wire [P-1:0][7:0][SW+2:0] addr_q;
    for (genvar b=0;b<8;b++) begin : bank
        logic [2:0] group_idx;
        logic [31:0] word_data;
        logic [3:0] selected;
        always_comb begin
            group_idx=0;
            for (int i=3;i>=0;i--)
                if (pending[i] && resp_row[i][2:0]==b)
                    group_idx=resp_row[i][5:3];
            word_data=0;
            selected=0;
            for (int i=0;i<4;i++)
                if (pending[i] && resp_row[i][5:0]=={group_idx,3'(b)}) begin
                    selected[i]=1;
                    word_data=resp_value[i];
                end
        end
        assign served_by[b]=selected;
        wire [5:0] panel_row=6'(panel_slice*L+b%L);
        wire we=store_enable && (panel ? panel_write[b%L] && panel_row[2:0]==b :
                                         receive && (|selected));
        wire [SW+2:0] wa={write_slot,panel ? panel_row[5:3] : group_idx};
        wire [31:0] wd=panel ? panel_data[b%L] : word_data;
        for(genvar p=0;p<P;p++) begin : replica
            wire [5:0] row_addr=prefetch_row[p][0][2:0]==b ?
                                prefetch_row[p][0] : prefetch_row[p][b%L];
            wire [SW+2:0] ra={panel ? panel_slot : op_seq[p][SW-1:0],row_addr[5:3]};
            (* ram_style="block" *) logic [31:0] mem[SLOTS*8];
            logic [31:0] q;
            logic [SW+2:0] requested;
            logic forward_write;
            always_ff @(posedge clk) begin
                if(we) mem[wa]<=wd;
                q<=mem[ra];
                requested<=ra;
                forward_write<=we && wa==ra;
            end
            // FPGA mixed-port read/write collision data are unspecified.
            // Forward the accepted write for this one clock instead.
            logic [31:0] wd_q;
            always_ff @(posedge clk) wd_q<=wd;
            assign data_q[p][b]=forward_write ? wd_q : q;
            assign addr_q[p][b]=requested;
        end
    end
    for(genvar p=0;p<P;p++) begin : owner_read
        wire [SW-1:0] slot=panel ? panel_slot : op_seq[p][SW-1:0];
        for(genvar l=0;l<L;l++) begin : lane
            wire [2:0] b=l==0 ? read_row[p][l][2:0] : 3'((read_row[p][l][2:0] & ~(L-1)) | l);
            assign read_value[p][l]=data_q[p][b];
            assign hit[p][l]=addr_q[p][b]=={slot,read_row[p][l][5:3]};
        end
    end
endmodule

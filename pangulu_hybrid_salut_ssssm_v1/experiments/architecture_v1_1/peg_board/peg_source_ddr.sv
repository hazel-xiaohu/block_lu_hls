// Read the requested rows from a PS-prepared column buffer in DDR.
// Each PEG has a live base address. Within it, each key occupies 64 FP32
// values in local row order. The request mask selects the valid positions.
// Hold the base and key from request acceptance to the final response.
module peg_source_ddr #(parameter P=8)(
    input logic clk, rst,
    input logic [P-1:0][63:0] base,
    input logic req_valid, output logic req_ready,
    input logic [2:0] req_owner, input logic [10:0] req_key,
    input logic [63:0] req_rows,
    output logic resp_valid, input logic resp_ready,
    output logic resp_last, output logic [3:0] resp_mask,
    output logic [3:0][31:0] resp_row, resp_value,
    output logic arvalid, input logic arready, output logic [63:0] araddr,
    input logic rvalid, output logic rready, input logic rlast,
    input logic [1:0] rresp, input logic [255:0] rdata,
    output logic fault
);
    typedef enum logic [2:0] {IDLE, ADDRESS, RECEIVE, SEND, FAILED} state_t;
    state_t state;
    logic [63:0] pending, column_base;
    logic [255:0] words;
    logic [2:0] group_idx;
    logic [7:0] emitted;
    logic [63:0] remaining;
    // Register both sides of the return path. Input space depends only on
    // registered occupancy, even when the consumer pops a full FIFO.
    typedef struct packed {
        logic last;
        logic [3:0] mask;
        logic [3:0][5:0] row;
        logic [3:0][31:0] value;
    } response_t;
    response_t packet;
    (* ram_style = "registers" *) response_t fifo[2];
    logic rd_slot, wr_slot;
    logic [1:0] count;
    // Capture the first packet on the accepted AXI R edge when space exists.
    // A full FIFO can still accept the DDR beat into words for later packing.
    wire good_read = rready && rvalid && rlast && rresp == 0;
    wire [255:0] packet_words = state == RECEIVE ? rdata : words;
    wire push = (state == SEND || good_read) && count < 2;
    wire pop = resp_valid && resp_ready;
    always_comb begin
        group_idx=0;
        for(int i=7;i>=0;i--)
            if(|pending[8*i+:8]) group_idx=3'(i);
        emitted=0; packet='0;
        for(int lane=0;lane<4;lane++)begin
            int selected;
            selected=-1;
            for(int i=7;i>=0;i--)
                if(pending[8*group_idx+i] && !emitted[i]) selected=i;
            if(selected>=0) begin
                emitted[selected]=1;
                packet.mask[lane]=1;
                packet.row[lane]={group_idx,3'(selected)};
                packet.value[lane]=packet_words[32*selected+:32];
            end
        end
        remaining=pending;
        remaining[8*group_idx+:8]=pending[8*group_idx+:8] & ~emitted;
        packet.last=remaining==0;
    end
    // Keep this column as the sole outstanding request until LAST is consumed.
    assign req_ready=state==IDLE && count==0 && !rst;
    assign arvalid=state==ADDRESS;
    assign araddr=column_base + {56'b0,group_idx,5'b0};
    assign rready=state==RECEIVE;
    assign resp_valid=count!=0;
    assign resp_last=resp_valid && fifo[rd_slot].last;
    assign resp_mask=fifo[rd_slot].mask;
    assign resp_value=fifo[rd_slot].value;
    for(genvar lane=0;lane<4;lane++)
        assign resp_row[lane]={26'd0,fifo[rd_slot].row[lane]};
    assign fault=state==FAILED;
    always_ff @(posedge clk) begin
        if(rst) begin
            rd_slot<=0; wr_slot<=0; count<=0;
        end else begin
            if(push) begin
                fifo[wr_slot]<=packet;
                wr_slot<=~wr_slot;
            end
            if(pop) rd_slot<=~rd_slot;
            case ({push,pop})
                2'b10: count<=count+1'b1;
                2'b01: count<=count-1'b1;
                default: count<=count;
            endcase
        end
    end
    always_ff @(posedge clk) begin
        if(rst) begin state<=IDLE; pending<=0; column_base<=0; words<=0; end
        else begin
            if(good_read) words<=rdata;
            if(push) begin
                pending<=remaining;
                if(!remaining) state<=IDLE;
                else if(!remaining[8*group_idx+:8]) state<=ADDRESS;
                else state<=SEND;
            end else case(state)
                IDLE: if(req_valid && req_ready) begin
                    if(req_owner>=P || base[req_owner][4:0]!=0 || !req_rows)
                        state<=FAILED;
                    else begin
                        pending<=req_rows;
                        column_base<=base[req_owner]+{45'b0,req_key,8'b0};
                        state<=ADDRESS;
                    end
                end
                ADDRESS: if(arready) state<=RECEIVE;
                RECEIVE: if(rvalid) begin
                    if(good_read) state<=SEND;
                    else state<=FAILED;
                end
                SEND: ; // The FIFO is full.
                default: state<=FAILED;
            endcase
        end
    end
endmodule

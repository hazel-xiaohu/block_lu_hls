// Read-only L data. Invalidate at the start of a chain. A sequence slot
// retains its own copy, so replacing a column cannot invalidate an active op.
module source_row_cache #(parameter bit PIPELINED_HITS=0)(
    input logic clk,clear,enable,
    input logic in_req, output logic in_ready,
    input logic [10:0] in_key, input logic [63:0] in_rows,
    output logic out_valid,input logic out_ready,output logic out_last,
    output logic [3:0] out_mask,output logic [3:0][31:0] out_row,out_value,
    output logic req_valid,input logic req_ready,output logic [10:0] req_key,output logic [63:0] req_rows,
    input logic resp_valid,output logic resp_ready,input logic resp_last,
    input logic [3:0] resp_mask,input logic [3:0][31:0] resp_row,resp_value
);
    typedef enum logic [2:0] {IDLE,LOCAL_READ,LOCAL_SEND,FETCH,RECEIVE,FILL} state_t;
    state_t state;
    logic [10:0] key;
    logic [63:0] hits,missing,valid_tag;
    logic [4:0] tag[64];
    logic [63:0] present[64];
    wire [5:0] col=key[5:0],lookup_col=in_key[5:0];
    wire tag_hit=valid_tag[lookup_col] && tag[lookup_col]==in_key[10:6];
    wire [63:0] found=tag_hit ? in_rows & present[lookup_col] : 0;

    logic [3:0] selected,local_mask,pending,use_lane,write_bank;
    logic [3:0][5:0] selected_row,local_row,fill_row,write_row;
    logic [3:0][31:0] local_data,fill_data,write_value;
    logic last_fill;
    logic [63:0] selected_bits,written_bits;
    always_comb begin
        selected=0;selected_row=0;selected_bits=0;
        for(int b=0;b<4;b++)begin
            for(int group_id=15;group_id>=0;group_id--)
                if(hits[4*group_id+b])begin selected[b]=1;selected_row[b]=4*group_id+b;end
            if(selected[b])selected_bits[selected_row[b]]=1;
        end
        write_bank=0;write_row=0;write_value=0;use_lane=0;written_bits=0;
        for(int l=0;l<4;l++)if(pending[l] && !write_bank[fill_row[l][1:0]])begin
            write_bank[fill_row[l][1:0]]=1;
            write_row[fill_row[l][1:0]]=fill_row[l];write_value[fill_row[l][1:0]]=fill_data[l];
            use_lane[l]=1;written_bits[fill_row[l]]=1;
        end
    end
    wire read_batch=state==LOCAL_READ ||
                    (PIPELINED_HITS && state==LOCAL_SEND && out_ready && hits!=0);
    for(genvar b=0;b<4;b++)begin: bank
        (* ram_style="block" *) logic [31:0] data[1024];
        always_ff @(posedge clk)begin
            if(read_batch && selected[b])local_data[b]<=data[{col,selected_row[b][5:2]}];
            if(state==FILL && write_bank[b])data[{col,write_row[b][5:2]}]<=write_value[b];
        end
    end

    always_comb begin
        in_ready=req_ready;req_valid=in_req;req_key=in_key;req_rows=in_rows;
        resp_ready=out_ready;out_valid=resp_valid;out_last=resp_last;
        out_mask=resp_mask;out_row=resp_row;out_value=resp_value;
        if(enable)begin
            in_ready=state==IDLE;req_valid=state==FETCH;req_key=key;req_rows=missing;
            resp_ready=state==RECEIVE && out_ready;
            out_valid=state==LOCAL_SEND || (state==RECEIVE && resp_valid);
            if(state==LOCAL_SEND)begin
                out_mask=local_mask;out_value=local_data;out_last=hits==0 && missing==0;
                for(int b=0;b<4;b++)out_row[b]={26'd0,local_row[b]};
            end
        end
    end
    always_ff @(posedge clk) begin
        if(clear)begin state<=IDLE;valid_tag<=0;pending<=0;end
        else if(enable)begin
            if(read_batch)begin
                local_mask<=selected;local_row<=selected_row;hits<=hits & ~selected_bits;
            end
            case(state)
            IDLE: if(in_req)begin
                key<=in_key;hits<=found;missing<=in_rows & ~found;
                if(!tag_hit)begin valid_tag[lookup_col]<=1;tag[lookup_col]<=in_key[10:6];present[lookup_col]<=0;end
                state<=found!=0?LOCAL_READ:FETCH;
            end
            LOCAL_READ: state<=LOCAL_SEND;
            LOCAL_SEND: if(out_ready)begin
                if(hits!=0)state<=PIPELINED_HITS?LOCAL_SEND:LOCAL_READ;else if(missing!=0)state<=FETCH;else state<=IDLE;
            end
            FETCH: if(req_ready)state<=RECEIVE;
            RECEIVE: if(resp_valid && out_ready)begin
                pending<=resp_mask;fill_data<=resp_value;last_fill<=resp_last;
                for(int b=0;b<4;b++)fill_row[b]<=resp_row[b][5:0];
                state<=FILL;
            end
            FILL: begin
                present[col]<=present[col] | written_bits;pending<=pending & ~use_lane;
                if((pending & ~use_lane)==0)state<=last_fill?IDLE:RECEIVE;
            end
            endcase
        end
    end
endmodule

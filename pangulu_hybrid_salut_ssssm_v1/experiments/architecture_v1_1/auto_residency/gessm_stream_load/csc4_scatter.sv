// Scatter each returned, buffered CSC payload beat into the adapter's existing
// eight value banks. The unmodified reader also retains packed[] for fallback.
module csc4_scatter(
    input logic clk, reset, start, pointer_write,
    input logic [6:0] pointer_index,
    input logic [31:0] pointer_data,
    input logic payload_write,
    input logic [9:0] payload_index,
    input logic [255:0] payload,
    output logic accepted,
    output logic [7:0] bank_write,
    output logic [7:0][8:0] bank_addr,
    output logic [7:0][31:0] bank_data,
    input logic emit, ready,
    output logic fetch, valid, done,
    output logic [8:0] fetch_addr, output_addr,
    output logic [7:0] output_mask,
    output logic [63:0] column_pattern
);
    logic [12:0] ends[65];
    logic [511:0] present[8];
    logic [12:0] consumed;
    logic [31:0] previous_row;
    logic [5:0] previous_column;
    logic rejected;
    logic [31:0] row, prior_row;
    logic [5:0] col, prior_column;
    logic [12:0] position;
    logic [2:0] take;
    logic invalid;

    always_comb begin
        bank_write='0; bank_addr='0; bank_data='0;
        invalid=0; take=0; prior_row=previous_row; prior_column=previous_column;
        for(int i=0;i<4;i++)begin
            position={1'b0,payload_index,2'b00}+13'(i);
            row=payload[64*i+:32];
            col=0;
            // Largest start <= position also skips consecutive empty columns.
            for(int c=1;c<64;c++) if(ends[c]<=position) col=6'(c);
            if(position<ends[64])begin
                invalid |= (row>=64 || (position!=0 && col==prior_column && row<=prior_row)
                            || bank_write[row[2:0]]);
                bank_write[row[2:0]]=1;
                bank_addr[row[2:0]]={row[5:3],col};
                bank_data[row[2:0]]=payload[64*i+32+:32];
                prior_row=row; prior_column=col; take++;
            end
        end
        if (!payload_write || rejected || invalid) bank_write='0;
    end
    always_ff @(posedge clk)begin
        if(pointer_write && pointer_index<=64) ends[pointer_index]<=pointer_data[12:0];
        if(reset || start)begin
            consumed<=0; rejected<=0; previous_column<=0; previous_row<=0;
            for(int b=0;b<8;b++) present[b]<='0;
        end else if(payload_write)begin
            rejected<=rejected || invalid || consumed!={1'b0,payload_index,2'b00};
            consumed<=consumed+take;
            previous_column<=prior_column; previous_row<=prior_row;
            for(int b=0;b<8;b++)
                if(bank_write[b]) present[b][bank_addr[b]]<=1'b1;
        end
    end
    assign accepted=!rejected && consumed!=0 && consumed==ends[64];

    logic [9:0] requested;
    assign fetch=emit && requested<512 && (!valid || ready);
    assign fetch_addr=requested[8:0];
    assign done=emit && valid && ready && (&output_addr);
    always_ff @(posedge clk)begin
        if(reset || !emit)begin requested<=0; valid<=0; output_addr<=0;end
        else if(fetch)begin
            requested<=requested+1'b1; output_addr<=fetch_addr; valid<=1;
        end else if(ready) valid<=0;
    end
    for(genvar b=0;b<8;b++)begin
        assign output_mask[b]=present[b][output_addr];
        for(genvar g=0;g<8;g++)
            assign column_pattern[8*g+b]=present[b][{3'(g),output_addr[5:0]}];
    end
endmodule

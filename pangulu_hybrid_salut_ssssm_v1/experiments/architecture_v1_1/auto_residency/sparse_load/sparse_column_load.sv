// Nonempty canonical CSC columns. The payload RAM returns one registered
// 256-bit beat after each read. Adjacent columns can share either boundary beat.
module sparse_column_load (
    input logic clk, reset, start,
    input logic [31:0] begin_idx, end_idx,
    input logic [5:0] column,
    output logic read_enable, output logic [9:0] read_addr,
    input logic [255:0] read_data,
    output logic stripe_valid, input logic stripe_ready,
    output logic [8:0] stripe_addr, output logic [255:0] stripe_data,
    output logic done, success, output logic [63:0] pattern
);
    typedef enum logic [1:0] {IDLE, DECODE, EMIT, COMPLETE} phase_t;
    phase_t phase;
    logic [9:0] word_index,last_word;
    logic [1:0] first_lane,last_lane;
    logic [5:0] col,prev_row;
    logic first_word,bad;
    logic [7:0] groups;
    logic [31:0] values[64];

    wire [31:0] final_entry=end_idx-1;
    assign read_enable=(phase==IDLE && start) || (phase==DECODE && word_index!=last_word);
    assign read_addr=phase==IDLE ? begin_idx[11:2] : word_index+1'b1;
    logic [3:0] take;
    logic [3:0][5:0] row;
    logic [63:0] beat_mask;
    logic [7:0] beat_groups;
    logic [5:0] last_row;
    logic unordered;
    always_comb begin
        beat_mask=0;beat_groups=0;last_row=prev_row;unordered=0;
        for(int i=0;i<4;i++)begin
            take[i]=(!first_word || i>=first_lane) && (word_index!=last_word || i<=last_lane);
            row[i]=read_data[64*i+:6];
            if(take[i])begin
                if((|read_data[64*i+6+:26]) || ((!first_word || i!=first_lane) && row[i]<=last_row))
                    unordered=1;
                last_row=row[i];beat_mask[row[i]]=1;beat_groups[row[i][5:3]]=1;
            end
        end
    end
    logic [2:0] group_id;
    always_comb begin
        group_id=0;
        for(int i=7;i>=0;i--)if(groups[i])group_id=3'(i);
        for(int i=0;i<8;i++)begin
            stripe_data[32*i+:32]=pattern[{group_id,3'(i)}] ? values[{group_id,3'(i)}] : 0;
        end
    end
    assign stripe_valid=phase==EMIT;
    assign stripe_addr={group_id,col};
    assign done=phase==COMPLETE;
    assign success=!bad;
    always_ff @(posedge clk)begin
        if(reset)begin phase<=IDLE;pattern<=0;groups<=0;bad<=0;end
        else case(phase)
            IDLE:if(start)begin
                word_index<=begin_idx[11:2];last_word<=final_entry[11:2];
                first_lane<=begin_idx[1:0];last_lane<=final_entry[1:0];
                first_word<=1;col<=column;pattern<=0;groups<=0;prev_row<=0;bad<=0;
                phase<=DECODE;
            end
            DECODE:begin
                for(int i=0;i<4;i++)if(take[i])values[row[i]]<=read_data[64*i+32+:32];
                pattern<=pattern|beat_mask;groups<=groups|beat_groups;prev_row<=last_row;
                bad<=bad|unordered;first_word<=0;
                if(word_index==last_word)phase<=(bad || unordered)?COMPLETE:EMIT;
                else word_index<=word_index+1'b1;
            end
            EMIT:if(stripe_ready)begin
                groups[group_id]<=0;
                if((groups & (groups-1'b1))==0)phase<=COMPLETE;
            end
            COMPLETE:phase<=IDLE;
        endcase
    end
endmodule

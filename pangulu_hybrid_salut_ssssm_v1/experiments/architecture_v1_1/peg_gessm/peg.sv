module peg #(parameter P=4, L=16/P, SOURCE_SLOTS=64) (
`include "peg_ports.svh"
    input logic task_gessm, output logic factor_error,
    output logic [5:0] pattern_col, input logic [63:0] output_pattern,
    input logic clk,rst,source_rst,task_valid,output logic task_ready,
    input logic [31:0] task_gid,ack_gid,input logic ack_valid,output logic ack_ready,done,
    input logic load_valid,output logic load_ready,input logic [255:0] load_data,
    output logic store_valid,input logic store_ready,output logic [255:0] store_data
);
    typedef enum logic [2:0] {IDLE,LOAD,RUN,STORE,ACK} phase_t;
    phase_t phase;
    logic [31:0] gid;
    logic [8:0] stripe;
    logic [63:0][5:0] active_map;
    wire [8:0] physical_stripe={stripe[8:6],active_map[stripe[5:0]]};
    logic last_fetched;
    logic [$clog2(P)-1:0] store_owner;
    wire fetch=phase==STORE && !last_fetched && (!store_valid || store_ready);
    wire source_drained;
    assign task_ready=phase==IDLE && source_drained;
    assign load_ready=phase==LOAD;
    assign ack_ready=phase==ACK && ack_gid==gid;
    wire start=task_ready && task_valid;
    always_ff @(posedge clk) if(start) active_map<=column_map;

    logic [P-1:0] issue,finish_op,wait_src,wait_unrequested;
    logic [P-1:0][L-1:0] lane_active,inflight;
    wire [P-1:0][7:0][31:0] stripe_out;
    logic gessm;
    logic [7:0] output_mask;
    assign pattern_col=stripe[5:0];
    always_ff @(posedge clk) begin
        if(start) gessm<=task_gessm;
        if(fetch) output_mask<=output_pattern[8*stripe[8:6]+:8];
    end
    for(genvar b=0;b<8;b++)
        assign store_data[32*b+:32]=gessm && !output_mask[b]?32'b0:stripe_out[store_owner][b];
    logic [P-1:0] div_request,div_grant,div_done,skip_op,fault,retire_source;
    logic [P-1:0][31:0] coefficient,diagonal;
    logic [31:0] quotient;
    assign factor_error=gessm && |fault;
    gessm_divider #(.P(P)) divider(.clk,.rst,.request(div_request),.grant(div_grant),
        .done(div_done),.numerator(coefficient),.denominator(diagonal),.quotient);
    wire [P-1:0] allocated,source_ready;
    wire [P-1:0][L-1:0][5:0] source_row;
    wire [P-1:0][L-1:0][31:0] source_value;
    peg_source_load #(.P(P),.L(L),.SLOTS(SOURCE_SLOTS)) source_load (
        .clk,.rst(source_rst),.cancel(rst),.dispatch(start),
        .cmd_index,.cmd_valid,.cmd_key,.cmd_rows,.cmd_users,
        .req_valid,.req_ready,.req_key,.req_rows,
        .resp_valid,.resp_ready,.resp_last,.resp_mask,.resp_row,.resp_value,
        .op_seq,.read_row(source_row),.final_issue(retire_source),.allocated,.source_ready,
        .read_value(source_value),.drained(source_drained)
    );
    for(genvar p=0;p<P;p++) begin: engine
        logic partial,drain;
        logic [63:0] remaining;
        wire [63:0] rows=partial?remaining:op_rows[p];
        // GESSM reuses the descriptor scalar word for pivot row and diagonal presence.
        wire [5:0] pivot_row=op_scalar[p][5:0];
        wire has_diag=op_scalar[p][6];
        wire needs_slot=has_diag || (|op_rows[p]);
        wire aux_read,aux_write,apply_update,waiting_source;
        assign diagonal[p]=source_value[p][0];
        gessm_step step(.clk,.reset(rst || start),.valid(gessm && phase==RUN && op_valid[p]),
            .prior_retired(inflight[p]==0),.source_ready(source_ready[p]),.needs_slot,.has_diag,
            .has_rows(|op_rows[p]),.workspace_value(stripe_out[p][pivot_row[2:0]]),
            .diag(diagonal[p]),.quotient,.grant(div_grant[p]),.div_done(div_done[p]),
            .last_packet(finish_op[p]),.read_workspace(aux_read),.write_workspace(aux_write),
            .divide(div_request[p]),.apply_update,.waiting_source,.skip(skip_op[p]),.error(fault[p]),.coeff(coefficient[p]));
        assign retire_source[p]=finish_op[p] || (skip_op[p] && needs_slot);
        wire can_issue=phase==RUN && op_valid[p] && (!gessm || apply_update) && (!drain || inflight[p]==0);
        assign wait_src[p]=gessm?waiting_source:(can_issue && !source_ready[p]);
        assign wait_unrequested[p]=wait_src[p] && !allocated[p];
        assign issue[p]=can_issue && source_ready[p];
        wire [L-1:0][63:0] consumed;
        logic [63:0] issued_rows;
        always_comb begin
            issued_rows=0;
            for(int b=0;b<L;b++) issued_rows |= consumed[b];
        end
        assign finish_op[p]=issue[p] && (rows & ~issued_rows)==0;
        always_ff @(posedge clk) begin
            if(rst || start) begin op_index[p]<=0;partial<=0;drain<=0;end
            else if(skip_op[p]) op_index[p]<=op_index[p]+1'b1;
            else if(issue[p]) begin
                remaining<=rows & ~issued_rows;
                partial<=!finish_op[p]; drain<=finish_op[p];
                if(finish_op[p]) op_index[p]<=op_index[p]+1'b1;
            end
        end
        for(genvar b=0;b<L;b++) begin: bank
            logic [5:0] selected;
            logic found;
            always_comb begin
                selected=b; found=0;
                for(int g=64/L-1;g>=0;g--) if(rows[g*L+b]) begin selected=g*L+b;found=1;end
            end
            assign source_row[p][b]=(b==0 && gessm && !apply_update)?pivot_row:selected;
            assign consumed[b]=found?(64'h1<<selected):0;
            assign lane_active[p][b]=issue[p] && found;
            wire [8/L-1:0][31:0] half_words;
            for(genvar h=0;h<8/L;h++) assign stripe_out[p][h*L+b]=half_words[h];
            peg_lane #(.P(P),.B(b)) lane(.clk,.rst,
                .load(load_valid && load_ready && physical_stripe[$clog2(P)-1:0]==p),
                .fetch(fetch && physical_stripe[$clog2(P)-1:0]==p),.fire(lane_active[p][b]),
                .stripe(physical_stripe),.load_words(load_data),.store_words(half_words),.row(selected),.col(op_col[p]),
                .aux_read(aux_read && pivot_row[$clog2(L)-1:0]==b),
                .aux_write(aux_write && pivot_row[$clog2(L)-1:0]==b),.aux_value(quotient),.aux_row(pivot_row),
                .value(source_value[p][b]),.scalar(gessm?coefficient[p]:op_scalar[p]),.pending(inflight[p][b]));
        end
    end
    always_ff @(posedge clk) begin
        done<=0;
        if(rst) begin phase<=IDLE;store_valid<=0;stripe<=0;last_fetched<=0;end
        else case(phase)
          IDLE: if(start) begin gid<=task_gid;stripe<=0;phase<=LOAD;end
          LOAD: if(load_valid) begin stripe<=stripe+1'b1;if(&stripe) phase<=RUN;end
          RUN: if(source_drained && op_valid==0 && inflight==0) begin
              phase<=STORE;stripe<=0;store_valid<=0;last_fetched<=0;
          end
          STORE: if(fetch) begin
              store_owner<=physical_stripe[$clog2(P)-1:0];stripe<=stripe+1'b1;store_valid<=1; last_fetched<=&stripe;
          end else if(store_valid && store_ready) begin store_valid<=0;phase<=ACK;end
          ACK: if(ack_valid && ack_ready) begin done<=1;phase<=IDLE;end
        endcase
    end
endmodule

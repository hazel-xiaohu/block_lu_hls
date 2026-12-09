module peg #(parameter P=4, L=16/P, SOURCE_SLOTS=64) (
`include "peg_ports.svh"
    input logic [2:0] chain_step, input logic chain_lookahead, input logic sparse_load,sparse_commit,early_empty,load_end,store_end,
    input logic [8:0] load_addr,request_addr,
    input logic request_valid, output wire request_ready,store_phase,background_read_ok,
    input logic task_getrf,task_tstrf,
    input logic [6:0] task_rows,task_cols, input logic [31:0] pivot_eps,
    output wire [5:0] panel_k, output wire [P-1:0][5:0] panel_j,
    input logic [63:0] panel_source_mask,store_l_mask,store_u_mask,
    input logic [P-1:0][63:0] panel_target_mask,
    input logic [P-1:0] panel_u_present, input logic [P-1:0][31:0] panel_u,
    input logic [31:0] panel_u_diag, output logic [7:0] store_mask,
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
    logic getrf,tstrf,pass_u,keep_target;
    wire panel=getrf || tstrf;
    logic [6:0] nrows,ncols;
    logic [31:0] epsilon;
    logic [63:0][5:0] logical_col;
    always_ff @(posedge clk) if(task_ready && task_valid) begin
        keep_target<=chain_step>=1 && chain_step<=3;getrf<=task_getrf;tstrf<=task_tstrf;nrows<=task_rows;ncols<=task_cols;epsilon<=pivot_eps;
        for(int c=0;c<64;c++) logical_col[column_map[c]]<=c;
    end
    wire factor_store=getrf && phase==STORE;
    wire [8:0] addressed_stripe=phase==LOAD && sparse_load?load_addr:
                                 phase==STORE && sparse_commit?request_addr:stripe;
    wire [5:0] stream_col=factor_store?stripe[8:3]:addressed_stripe[5:0];
    wire [2:0] stream_group=factor_store?stripe[2:0]:addressed_stripe[8:6];
    wire [8:0] physical_stripe={stream_group,active_map[stream_col]};
    logic last_fetched;
    logic [$clog2(P)-1:0] store_owner;
    assign store_phase=phase==STORE;
    assign background_read_ok=phase==RUN || phase==STORE || phase==ACK;
    assign request_ready=store_phase && sparse_commit && (!store_valid || store_ready);
    wire fetch=store_phase && (!store_valid || store_ready) &&
               (sparse_commit?request_valid:!last_fetched);
    wire source_drained,source_wants_req;
    logic [2:0] active_step;
    logic chain_live;
    wire resume_sources=chain_live && chain_lookahead && chain_step>=2 && chain_step<=4 && task_gid==gid;
    wire within_window=!chain_live || {1'b0,cmd_key[7:6]}<=active_step;
    wire cache_ready,cache_valid,cache_last,loader_ready;
    wire [3:0] cache_mask;
    wire [3:0][31:0] cache_row,cache_value;
    source_row_cache #(.PIPELINED_HITS(1)) lcache(.clk,.clear(source_rst || rst || (task_valid && task_ready && !resume_sources)),
        .enable(chain_live),.in_req(source_wants_req && within_window),.in_ready(cache_ready),
        .in_key(cmd_key),.in_rows(cmd_rows),.out_ready(loader_ready),
        .out_valid(cache_valid),.out_last(cache_last),.out_mask(cache_mask),.out_row(cache_row),.out_value(cache_value),
        .req_valid,.req_ready,.req_key,.req_rows,.resp_valid,.resp_ready,.resp_last,.resp_mask,.resp_row,.resp_value);
    always_ff @(posedge clk)begin
        if(rst)begin chain_live<=0;active_step<=0;end
        else if(task_ready && task_valid)begin
            chain_live<=chain_lookahead && chain_step!=0;active_step<=chain_step;
        end else if(phase==ACK && ack_valid && ack_ready)chain_live<=0;
    end
    assign task_ready=phase==IDLE && (source_drained || resume_sources);
    assign load_ready=phase==LOAD;
    assign ack_ready=phase==ACK && ack_gid==gid;
    wire start=task_ready && task_valid;
    always_ff @(posedge clk) if(start) active_map<=column_map;

    logic [P-1:0] issue,finish_op,wait_src,wait_unrequested;
    logic [P-1:0][L-1:0] lane_active,inflight;
    wire [P-1:0][7:0][31:0] stripe_out;
    logic gessm;
    logic [7:0] output_mask;
    assign pattern_col=stream_col;
    logic [7:0] force_one;
    assign store_mask=output_mask;
    always_ff @(posedge clk) begin
        if(start) gessm<=task_gessm;
        if(fetch) begin
            for(int b=0;b<8;b++) begin
                output_mask[b]<=getrf?(pass_u?store_u_mask[8*stream_group+b]:store_l_mask[8*stream_group+b]):output_pattern[8*stream_group+b];
                force_one[b]<=getrf && !pass_u && 8*stream_group+b==stream_col;
            end
        end
    end
    for(genvar b=0;b<8;b++)
        assign store_data[32*b+:32]=(gessm || panel) && !output_mask[b]?32'b0:
            getrf && force_one[b]?32'h3f800000:stripe_out[store_owner][b];
    logic [P-1:0] div_request,div_grant,div_done,skip_op,fault,retire_source;
    logic [P-1:0][31:0] coefficient,diagonal;
    logic [31:0] quotient;
    assign factor_error=gessm && |fault;
    wire [P-1:0] gs_request;
    wire [P-1:0][31:0] gs_denominator;
    wire panel_divide, panel_finished,panel_fetch;
    wire [31:0] panel_denom,inverse;
    wire [3:0] slice;
    wire [8:0] panel_stripe;
    wire [P-1:0][63:0] panel_rows,used;
    wire [P-1:0][5:0] panel_col;
    wire [P-1:0][31:0] panel_scalar;
    wire [P-1:0] panel_issue,panel_read;
    wire [L-1:0] scale_mask;
    wire [5:0] pivot_physical=active_map[panel_k];
    wire [$clog2(P)-1:0] owner=pivot_physical[$clog2(P)-1:0];
    wire [P-1:0][L-1:0] scale_retired;
    wire [P-1:0][L-1:0][31:0] products;
    logic [3:0] retired_slice;
    always_ff @(posedge clk) retired_slice<=slice;
    panel_step #(.P(P),.L(L)) panel_control(.clk,.early_empty,.rst,.start,.run(panel && phase==RUN),.getrf,
        .rows(nrows),.cols(ncols),.eps(epsilon),.mapping(active_map),.logical_col,
        .k(panel_k),.target_j(panel_j),.work_col(panel_col),.source_pattern(panel_source_mask),
        .target_pattern(panel_target_mask),.u_present(panel_u_present),.u_value(panel_u),
        .u_diag(panel_u_diag),.workspace(stripe_out),.coeff_read(panel_read),
        .read_stripe(panel_fetch),.stripe_addr(panel_stripe),.slice,.scale(scale_mask),
        .inverse,.denominator(panel_denom),.divide(panel_divide),.grant(div_grant[0]),
        .div_done(div_done[0]),.quotient,.remaining(panel_rows),.scalar(panel_scalar),
        .issue(panel_issue),.consumed(used),.pending(|inflight),.finished(panel_finished));
    assign div_request=panel?{{(P-1){1'b0}},panel_divide}:gs_request;
    wire [P-1:0][31:0] div_num=panel?{{(32*(P-1)){1'b0}},32'h3f800000}:coefficient;
    assign diagonal=panel?{{(32*(P-1)){1'b0}},panel_denom}:gs_denominator;
    gessm_divider #(.P(P)) divider(.clk,.rst,.request(div_request),.grant(div_grant),
        .done(div_done),.numerator(div_num),.denominator(diagonal),.quotient);
    wire [P-1:0] allocated,source_ready;
    wire [P-1:0][L-1:0][5:0] source_row;
    wire [P-1:0][L-1:0][31:0] source_value;
    peg_source_load #(.P(P),.L(L),.SLOTS(SOURCE_SLOTS)) source_load (
        .clk,.rst(source_rst),.cancel(rst),.dispatch(start && !resume_sources),
        .panel,.panel_slot(panel_k),.panel_slice(retired_slice),
        .panel_write(scale_retired[owner]),.panel_data(products[owner]),
        .cmd_index,.cmd_valid(cmd_valid && !panel),.cmd_key,.cmd_rows,.cmd_users,
        .req_valid(source_wants_req),.req_ready(cache_ready && within_window),.req_key(),.req_rows(),
        .resp_valid(cache_valid),.resp_ready(loader_ready),.resp_last(cache_last),.resp_mask(cache_mask),.resp_row(cache_row),.resp_value(cache_value),
        .op_seq,.read_row(source_row),.final_issue(retire_source),.allocated,.source_ready,
        .read_value(source_value),.drained(source_drained)
    );
    for(genvar p=0;p<P;p++) begin: engine
        logic partial,drain;
        logic [63:0] remaining;
        wire [63:0] rows=panel?panel_rows[p]:partial?remaining:op_rows[p];
        // GESSM reuses the descriptor scalar word for pivot row and diagonal presence.
        wire [5:0] pivot_row=op_scalar[p][5:0];
        wire has_diag=op_scalar[p][6];
        wire needs_slot=has_diag || (|op_rows[p]);
        wire aux_read,aux_write,apply_update,waiting_source;
        assign gs_denominator[p]=source_value[p][0];
        gessm_step step(.clk,.reset(rst || start),.valid(gessm && phase==RUN && op_valid[p]),
            .prior_retired(inflight[p]==0),.source_ready(source_ready[p]),.needs_slot,.has_diag,
            .has_rows(|op_rows[p]),.workspace_value(stripe_out[p][pivot_row[2:0]]),
            .diag(diagonal[p]),.quotient,.grant(div_grant[p]),.div_done(div_done[p]),
            .last_packet(finish_op[p]),.read_workspace(aux_read),.write_workspace(aux_write),
            .divide(gs_request[p]),.apply_update,.waiting_source,.skip(skip_op[p]),.error(fault[p]),.coeff(coefficient[p]));
        assign retire_source[p]=finish_op[p] || (skip_op[p] && needs_slot);
        wire can_issue=phase==RUN && op_valid[p] && (!gessm || apply_update) && (!drain || inflight[p]==0);
        assign wait_src[p]=gessm?waiting_source:(can_issue && !source_ready[p]);
        assign wait_unrequested[p]=wait_src[p] && !allocated[p];
        assign issue[p]=panel?panel_issue[p]:(can_issue && source_ready[p]);
        wire [L-1:0][63:0] consumed;
        logic [63:0] issued_rows;
        always_comb begin
            issued_rows=0;
            for(int b=0;b<L;b++) issued_rows |= consumed[b];
        end
        assign used[p]=issued_rows;
        assign finish_op[p]=!panel && issue[p] && (rows & ~issued_rows)==0;
        always_ff @(posedge clk) begin
            if(rst || start) begin op_index[p]<=0;partial<=0;drain<=0;end
            else if(skip_op[p]) op_index[p]<=op_index[p]+1'b1;
            else if(!panel && issue[p]) begin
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
            wire scaling=panel && owner==p && scale_mask[b];
            wire [5:0] read_aux=panel?panel_k:pivot_row;
            peg_lane #(.P(P),.B(b)) lane(.clk,.rst,
                .load(load_valid && load_ready && physical_stripe[$clog2(P)-1:0]==p),
                .fetch((fetch && physical_stripe[$clog2(P)-1:0]==p) || (panel_fetch && owner==p)),.fire(lane_active[p][b]),
                .stripe(panel_fetch?panel_stripe:physical_stripe),.load_words(load_data),.store_words(half_words),.row(scaling?6'(slice*L+b):selected),.col(panel?panel_col[p]:op_col[p]),
                .scale_fire(scaling),.scale_retired(scale_retired[p][b]),.product(products[p][b]),
                .aux_read((panel?panel_read[p]:aux_read) && read_aux[$clog2(L)-1:0]==b),
                .aux_write(aux_write && pivot_row[$clog2(L)-1:0]==b),.aux_value(quotient),.aux_row(read_aux),
                .value(scaling?stripe_out[p][(slice[0]?L:0)+b]:source_value[p][b]),
                .scalar(scaling?inverse:panel?panel_scalar[p]:gessm?coefficient[p]:op_scalar[p]),.pending(inflight[p][b]));
        end
    end
    always_ff @(posedge clk) begin
        done<=0;
        if(rst) begin phase<=IDLE;store_valid<=0;stripe<=0;last_fetched<=0;end
        else case(phase)
          IDLE: if(start) begin pass_u<=0;gid<=task_gid;stripe<=0;phase<=chain_step>=2?RUN:LOAD;end
          LOAD: if(sparse_load) begin if(load_end) phase<=RUN;end
                else if(load_valid) begin stripe<=stripe+1'b1;if(&stripe) phase<=RUN;end
          RUN: if((source_drained || (chain_live && keep_target)) && (panel?panel_finished:op_valid==0) && inflight==0) begin
              if(keep_target)begin done<=1;phase<=IDLE;end
              else phase<=STORE;
              stripe<=0;store_valid<=0;last_fetched<=0;
          end
          STORE: if(sparse_commit && store_end) begin store_valid<=0;phase<=ACK;end
                 else if(fetch) begin
              store_owner<=physical_stripe[$clog2(P)-1:0];stripe<=stripe+1'b1;store_valid<=1; last_fetched<=&stripe;
          end else if(store_valid && store_ready) begin
              store_valid<=0;
              if(getrf && !pass_u) begin pass_u<=1;last_fetched<=0;stripe<=0;end
              else if(!sparse_commit) phase<=ACK;
          end
          ACK: if(ack_valid && ack_ready) begin done<=1;phase<=IDLE;end
        endcase
    end
endmodule

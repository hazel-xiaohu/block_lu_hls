// One solved column k at a time. Later columns in each physical group belong
// to distinct owners. Each destination observes k in strictly increasing order.
module panel_step #(parameter P=4,L=16/P, parameter bit SKIP_EMPTY_SCALE=0, OVERLAP_GROUPS=0)(
    input logic clk,rst,start,run,getrf,early_empty,
    input logic [6:0] rows,cols, input logic [31:0] eps,
    input logic [63:0][5:0] mapping, logical_col,
    output logic [5:0] k,
    output logic [P-1:0][5:0] target_j, work_col,
    input logic [63:0] source_pattern,
    input logic [P-1:0][63:0] target_pattern,
    input logic [P-1:0] u_present,
    input logic [P-1:0][31:0] u_value,
    input logic [31:0] u_diag,
    input logic [P-1:0][7:0][31:0] workspace,
    output logic [P-1:0] coeff_read,
    output logic read_stripe,
    output logic [8:0] stripe_addr,
    output logic [3:0] slice,
    output logic [L-1:0] scale,
    output logic [31:0] inverse,denominator,
    output logic divide,
    input logic grant,div_done, input logic [31:0] quotient,
    output logic [P-1:0][63:0] remaining,
    output logic [P-1:0][31:0] scalar,
    output logic [P-1:0] issue,
    input logic [P-1:0][63:0] consumed,
    input logic pending,
    output logic finished
);
    localparam PB=$clog2(P);
    typedef enum logic [3:0] {PIVOT_READ,PIVOT_CAPTURE,DIVIDE,DIV_WAIT,SCALE_READ,
        SCALE_SEND,PUBLISH,GROUP_READ,GROUP_CAPTURE,UPDATE,DRAIN,COMPLETE} state_t;
    state_t state;
    logic [5-PB:0] group_id;
    wire [5:0] owner_col=mapping[k];
    wire [PB-1:0] owner=owner_col[PB-1:0];
    wire [63:0] extent=64'hffff_ffff_ffff_ffff >> (7'd64-rows);
    wire [63:0] solved_rows=source_pattern & extent &
                    (getrf ? ~(64'hffff_ffff_ffff_ffff >> (6'd63-k)) : ~64'b0);
    // A four-lane owner scales one group of four rows per send. Latch
    // the eligible slices at divide completion; only a send consumes one.
    localparam SLICES=64/L;
    wire [SLICES-1:0] eligible_slices;
    logic [SLICES-1:0] pending_slices;
    wire [SLICES-1:0] after_send=pending_slices & (pending_slices-1'b1);
    for(genvar s=0;s<SLICES;s++)
        assign eligible_slices[s]=SKIP_EMPTY_SCALE ? (|solved_rows[s*L+:L]) : s*L<rows;
    always_comb begin
        slice='0;
        for(int s=SLICES-1;s>=0;s--)
            if(pending_slices[s]) slice=4'(s);
    end
    wire group_phase=state==GROUP_READ || state==GROUP_CAPTURE || state==UPDATE || state==DRAIN;
    wire [31:0] pivot=getrf ? workspace[owner][k[2:0]] : u_diag;
    logic [P-1:0][63:0] candidate;
    logic [P-1:0] enabled;
    wire last_column = k + 7'd1 == cols;
    wire skip_empty_column = early_empty && !getrf && state == PIVOT_READ && solved_rows == 0;
    wire skip_all_groups = state == PUBLISH && !pending && (last_column || solved_rows == 0);
    wire skip_structural = state == GROUP_READ && candidate == '0;
    wire skip_numeric = state == GROUP_CAPTURE && enabled == '0;
    wire group_finished = skip_structural || skip_numeric || (state == DRAIN && !pending);
    for(genvar p=0;p<P;p++) begin
        wire [5:0] physical={group_id,p[PB-1:0]};
        assign target_j[p]=logical_col[physical];
        assign work_col[p]=group_phase?physical:owner_col;
        assign candidate[p]=(target_j[p]>k && target_j[p]<cols && (getrf || u_present[p])) ?
                         (getrf?solved_rows:solved_rows & target_pattern[p]):0;
        // A stored zero coefficient of U still participates in TSTRF.
        assign enabled[p] = candidate[p] != 0 &&
                            (!getrf || workspace[p][k[2:0]][30:0] >= 31'h0da24260);
        assign coeff_read[p]=run && getrf && ((state==PIVOT_READ && owner==p) ||
                             (state==GROUP_READ && candidate[p]!=0));
        assign issue[p]=run && state==UPDATE && remaining[p]!=0;
    end
    assign stripe_addr={slice[3:1],owner_col};
    assign read_stripe=run && state==SCALE_READ;
    assign scale=(run && state==SCALE_SEND)?solved_rows[L*slice+:L]:'0;
    assign divide=run && state==DIVIDE;
    assign finished=state==COMPLETE;
    always_ff @(posedge clk) begin
        if(rst || start) begin state<=PIVOT_READ;k<=0;pending_slices<=0;group_id<=0;remaining<='0;end
        else if(run && (skip_empty_column || skip_all_groups || group_finished)) begin
            // A skipped final group can still have writes in flight from
            // an earlier group. Drain them before changing k or finishing.
            if (&group_id && group_finished && pending) state<=DRAIN;
            else if(skip_empty_column || skip_all_groups || &group_id) begin
                if(last_column) state<=COMPLETE;
                else begin k<=k+1'b1;state<=PIVOT_READ;end
            end else begin group_id<=group_id+1'b1;state<=GROUP_READ;end
        end else if(run) case(state)
            PIVOT_READ: state<=PIVOT_CAPTURE;
            PIVOT_CAPTURE: begin denominator<=pivot[30:0]<=eps[30:0]?eps:pivot;state<=DIVIDE;end
            DIVIDE: if(grant) state<=DIV_WAIT;
            DIV_WAIT: if(div_done) begin
                inverse<=quotient;
                pending_slices<=eligible_slices;
                state<=eligible_slices!=0 ? SCALE_READ : PUBLISH;
            end
            SCALE_READ: state<=SCALE_SEND;
            SCALE_SEND: begin
                pending_slices<=after_send;
                state<=after_send!=0 ? SCALE_READ : PUBLISH;
            end
            PUBLISH: if(!pending) begin group_id<=0;state<=GROUP_READ;end
            GROUP_READ: state<=GROUP_CAPTURE;
            GROUP_CAPTURE: begin
                for(int p=0;p<P;p++) begin
                    scalar[p]<=getrf?workspace[p][k[2:0]]:u_value[p];
                    remaining[p]<=enabled[p] ? candidate[p] : 0;
                end
                state<=UPDATE;
            end
            UPDATE: begin
                for(int p=0;p<P;p++) remaining[p]<=remaining[p] & ~consumed[p];
                if((remaining & ~consumed)=='0) begin
                    // The next physical group has disjoint destination columns.
                    // Its synchronous coefficient read starts on the next cycle.
                    if(OVERLAP_GROUPS && !(&group_id)) begin
                        group_id<=group_id+1'b1;
                        state<=GROUP_READ;
                    end else state<=DRAIN;
                end
            end
            COMPLETE: ;
        endcase
    end
endmodule

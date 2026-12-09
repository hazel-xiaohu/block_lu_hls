// One executing GID per PEG, plus one dependency-ready input reservation.
module dag_dispatch #(parameter N=285, P=8, ROM="m9_parents.mem")(
    input logic clk,rst,
`ifdef PEG_BOARD_RUNTIME_DAG
    // PS holds the array in reset, clears the table, writes one entry per GID,
    // and then releases reset. A reset alone replays the loaded matrix.
    input logic dag_clear,dag_write,
    input logic [8:0] dag_index,
    input logic [26:0] dag_parents,
`endif
    input logic [P-1:0] retire,failed,
    input logic [P-1:0][8:0] returned_gid,
    output logic [P-1:0] busy,
    output logic [P-1:0][8:0] owner_gid,
    input logic prefetch_enable,stage_available,stage_loaded,stage_error,
    output logic [8:0] next_gid,
    input logic [P-1:0] eligible,
    output logic reservation,
    output logic [$clog2(P)-1:0] reserved_pe,
    output logic [8:0] reserved_gid,
    output logic promote,
    output logic done,error
);
    logic [26:0] parent[N];
    wire [N-1:0] enabled_gid;
`ifdef PEG_BOARD_RUNTIME_DAG
    logic [N-1:0] loaded;
    always_ff @(posedge clk) if (rst) begin
        if (dag_clear) loaded <= '0;
        else if (dag_write && dag_index < N) begin
            parent[dag_index] <= dag_parents;
            loaded[dag_index] <= 1'b1;
        end
    end
    assign enabled_gid = loaded;
`else
    initial $readmemh(ROM,parent);
    assign enabled_gid = '1;
`endif
    logic [N-1:0] issued,committed;
    logic [$clog2(P)-1:0] rotation,chosen,load_target;
    logic found,idle;
`ifdef PEG_BOARD_RUNTIME_DAG
    // A dependency becomes visible on the same edge as a valid retirement.
    // Each of the three parent entries can be satisfied independently.
    wire [P-1:0] accepted_retire;
    for (genvar p=0; p<P; p++) begin : ack_check
        assign accepted_retire[p] = retire[p] && !failed[p] && busy[p] &&
                                    returned_gid[p] == owner_gid[p];
    end
    // Only one owner can receive a new task per clock (including promotion).
    // Record which edges that GID will satisfy when this owner retires.
    wire dispatch_now = !error && !stage_error && !(|failed) && found && idle;
    wire [8:0] admitted_gid = promote ? reserved_gid : next_gid;
    wire [P-1:0] assign_owner;
    for (genvar p=0; p<P; p++) begin : match_enable
        assign assign_owner[p] = promote ? reserved_pe == p : dispatch_now && chosen == p;
    end
    wire [N-1:0] dependencies_ready;
    for (genvar g=0; g<N; g++) begin : task_edges
        wire [2:0] ready;
        for (genvar d=0; d<3; d++) begin : dependency
            wire [8:0] predecessor = parent[g][9*d+:9];
            logic [P-1:0] edge_matches;
            wire match_admission = predecessor == admitted_gid;
            for (genvar p=0; p<P; p++) begin : owner_match
                // busy and accepted_retire invalidate uncaptured masks after reset.
                always_ff @(posedge clk)
                    if (assign_owner[p]) edge_matches[p] <= match_admission;
            end
            logic satisfied;
            always_ff @(posedge clk) begin
                if (rst) satisfied <= 1'b0;
                else if (|(edge_matches & accepted_retire)) satisfied <= 1'b1;
            end
            assign ready[d] = predecessor == 9'd511 || satisfied;
        end
        assign dependencies_ready[g] = &ready;
    end
    always_comb begin
        found=0;next_gid=0;
        for(int g=N-1;g>=0;g--)
            if (enabled_gid[g] && !issued[g] && dependencies_ready[g]) begin
                found=1;next_gid=g;
            end
    end
`else
    function automatic logic ready_parent(input logic [8:0] id);
        return id==511 || (id<N && committed[id]);
    endfunction
    always_comb begin
        found=0;next_gid=0;
        for(int g=N-1;g>=0;g--) if(enabled_gid[g] && !issued[g] && ready_parent(parent[g][8:0]) &&
            ready_parent(parent[g][17:9]) && ready_parent(parent[g][26:18])) begin found=1;next_gid=g;end
    end
`endif
    always_comb begin
        idle=0;chosen=0;load_target=0;
        for(int i=P-1;i>=0;i--) if(eligible[(rotation+i)%P]) begin
            load_target=(rotation+i)%P;
            if(!busy[(rotation+i)%P] && (!reservation || reserved_pe!=(rotation+i)%P)) begin
                chosen=(rotation+i)%P;idle=1;
            end
        end
    end
    wire fatal_now=stage_error || (|failed);
    assign done=(|enabled_gid) && (&(committed | ~enabled_gid));
    assign promote=reservation && stage_loaded && !busy[reserved_pe] && !error && !fatal_now;
    always_ff @(posedge clk) begin
        if(rst) begin
            reservation<=0;reserved_pe<=0;reserved_gid<=0;issued<=0;committed<=0;
            busy<=0;owner_gid<=0;rotation<=0;error<=0;
        end else begin
            for(int p=0;p<P;p++) if(retire[p] || failed[p]) begin
                if(failed[p] || !busy[p] || returned_gid[p]!=owner_gid[p]) error<=1;
                else begin committed[owner_gid[p]]<=1;busy[p]<=0;end
            end
            if(stage_error) error<=1;
            if(promote) begin
                owner_gid[reserved_pe]<=reserved_gid;busy[reserved_pe]<=1;
                reservation<=0;rotation<=(reserved_pe+1)%P;
            end else if(!error && !fatal_now && found) begin
                if(idle) begin
                    owner_gid[chosen]<=next_gid;issued[next_gid]<=1;busy[chosen]<=1;
                    rotation<=(chosen+1)%P;
                end else if(prefetch_enable && !reservation && stage_available && (|eligible)) begin
                    reserved_pe<=load_target;reserved_gid<=next_gid;
                    issued[next_gid]<=1;reservation<=1;
                end
            end
        end
    end
endmodule

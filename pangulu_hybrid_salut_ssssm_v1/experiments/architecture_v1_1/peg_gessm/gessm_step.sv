// Per-owner forward substitution. The descriptor stays at the queue head
// until its last issued packet, or until a dynamically skipped subscription retires.
module gessm_step(
    input logic clk,reset,valid,prior_retired,source_ready,needs_slot,has_diag,has_rows,
    input logic [31:0] workspace_value,diag,quotient,
    input logic grant,div_done,last_packet,
    output logic read_workspace,write_workspace,divide,apply_update,skip,error,waiting_source,
    output logic [31:0] coeff
);
    typedef enum logic [2:0] {READ_W,TAKE_W,WAIT_SOURCE,REQUEST_DIV,WAIT_DIV,APPLY,SKIP,FAILED} state_t;
    state_t state;
    function automatic logic tiny(input logic [31:0] x);
        return x[30:0]<31'h0da24260;
    endfunction
    assign read_workspace=state==READ_W && valid && prior_retired;
    assign write_workspace=state==WAIT_DIV && div_done;
    assign divide=state==REQUEST_DIV;
    assign apply_update=state==APPLY;
    assign waiting_source=(state==WAIT_SOURCE || state==SKIP) && needs_slot && !source_ready;
    assign skip=state==SKIP && (!needs_slot || source_ready);
    assign error=state==FAILED;
    always_ff @(posedge clk) begin
        if(reset) state<=READ_W;
        else case(state)
            READ_W: if(read_workspace) state<=TAKE_W;
            TAKE_W: begin
                coeff<=workspace_value;
                state<=tiny(workspace_value)?SKIP:WAIT_SOURCE;
            end
            WAIT_SOURCE: if(!needs_slot || source_ready) begin
                if(!has_diag || tiny(diag)) state<=FAILED;
                else if(diag!=32'h3f800000) state<=REQUEST_DIV;
                else state<=has_rows?APPLY:SKIP;
            end
            REQUEST_DIV: if(grant) state<=WAIT_DIV;
            WAIT_DIV: if(div_done) begin
                coeff<=quotient;
                state<=tiny(quotient) || !has_rows ? SKIP : APPLY;
            end
            APPLY: if(last_packet) state<=READ_W;
            SKIP: if(skip) state<=READ_W;
            FAILED: state<=FAILED;
        endcase
    end
endmodule

// One instance per PEG. A successor is advertised only after the subtask DAG
// allows direct handoff. Last-step completion still passes through Store ACK.
module resident_dispatch(
    input logic clk,rst,accept,
    input logic [8:0] gid,successor_gid,
    input logic [31:0] target_id,successor_target,
    input logic [1:0] kind,successor_kind,
    input logic successor_valid,
    output logic retained,owner_ok,
    output logic [2:0] step
);
    logic [8:0] owner;
    logic [31:0] target;
    logic passed_first_middle;
    always_comb begin
        logic keep;
        owner_ok=!retained || (kind==3 && gid==owner && target_id==target);
        keep=kind==3 && successor_valid && successor_kind==3 &&
             gid==successor_gid && target_id==successor_target;
        if(retained) step=keep ? (passed_first_middle ? 3 : 2) : 4;
        else step=keep ? 1 : 0;
    end
    always_ff @(posedge clk) begin
        if(rst) begin retained<=0;owner<=0;target<=0;passed_first_middle<=0;end
        else if(accept && owner_ok) begin
            retained<=step inside {1,2,3};
            passed_first_middle<=step inside {2,3};
            owner<=gid;target<=target_id;
        end
    end
endmodule

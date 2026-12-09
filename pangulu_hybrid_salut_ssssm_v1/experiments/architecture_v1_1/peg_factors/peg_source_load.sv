// One ordered resident command list per task; valid goes low at end of list.
// SLOTS is a power of two (4, 16 and 64 are regression configurations).
module peg_source_load #(
    parameter int P = 4, L = 16/P, SLOTS = 64
) (
    input logic panel, input logic [5:0] panel_slot, input logic [3:0] panel_slice,
    input logic [L-1:0] panel_write, input logic [L-1:0][31:0] panel_data,
    input logic clk, rst, cancel, dispatch,
    output logic [15:0] cmd_index,
    input logic cmd_valid,
    input logic [10:0] cmd_key,
    input logic [63:0] cmd_rows,
    input logic [P-1:0] cmd_users,
    output logic req_valid,
    input logic req_ready,
    output logic [10:0] req_key,
    output logic [63:0] req_rows,
    input logic resp_valid, resp_last,
    output logic resp_ready,
    input logic [3:0] resp_mask,
    input logic [3:0][31:0] resp_row, resp_value,
    input logic [P-1:0][15:0] op_seq,
    input logic [P-1:0][L-1:0][5:0] read_row,
    input logic [P-1:0] final_issue,
    output logic [P-1:0] allocated, source_ready,
    output logic [P-1:0][L-1:0][31:0] read_value,
    output logic drained
);
    localparam int SLOT_BITS = $clog2(SLOTS);
    logic running, outstanding;
    logic [SLOT_BITS-1:0] filling;
    logic [SLOTS-1:0][P-1:0] users_left;
    logic [SLOTS-1:0] complete;
    logic [15:0] sequence_tag[SLOTS];
`ifdef PEG_BOARD_ROW_RAM
    // One write per row. Repeated rows in a response take the last
    // enabled word, as in the original sequential assignment loop.
    wire [31:0] read_by_row[P][64];
    wire storing = !rst && !cancel && !dispatch;
    wire receive = resp_valid && resp_ready && (|users_left[filling]);
    wire [SLOT_BITS-1:0] write_slot = panel ? panel_slot[SLOT_BITS-1:0] : filling;
    for (genvar r=0; r<64; r++) begin : row_memory
        (* ram_style="distributed" *) logic [31:0] entry[SLOTS];
        logic enable;
        logic [31:0] data;
        always_comb begin
            enable = 0;
            data = 0;
            if (panel) begin
                enable = (panel_slice == r/L) && panel_write[r%L];
                data = panel_data[r%L];
            end else if (receive) begin
                for (int i=0; i<4; i++) begin
                    if (resp_mask[i] && resp_row[i][5:0] == r) begin
                        enable = 1;
                        data = resp_value[i];
                    end
                end
            end
        end
        always_ff @(posedge clk)
            if (storing && enable) entry[write_slot] <= data;
        for (genvar owner=0; owner<P; owner++)
            assign read_by_row[owner][r] = entry[panel ? panel_slot[SLOT_BITS-1:0] :
                                                        op_seq[owner][SLOT_BITS-1:0]];
    end
`else
    logic [31:0] values[SLOTS][64];
`endif
    wire [SLOT_BITS-1:0] next_slot = cmd_index[SLOT_BITS-1:0];

    assign req_valid = !rst && !cancel && running && cmd_valid &&
                       !outstanding && users_left[next_slot] == 0;
    assign req_key = cmd_key;
    assign req_rows = cmd_rows;
    assign resp_ready = outstanding && !rst;
    assign drained = (!running || !cmd_valid) && !outstanding && users_left == '0;

    for (genvar p=0; p<P; p++) begin : reader
        wire [SLOT_BITS-1:0] slot = op_seq[p][SLOT_BITS-1:0];
        assign allocated[p] = users_left[slot][p] && sequence_tag[slot] == op_seq[p];
        assign source_ready[p] = allocated[p] && complete[slot];
        for (genvar lane=0; lane<L; lane++) begin : lane_read
`ifdef PEG_BOARD_ROW_RAM
            assign read_value[p][lane] = read_by_row[p][read_row[p][lane]];
`else
            assign read_value[p][lane] = values[panel?panel_slot[SLOT_BITS-1:0]:slot][read_row[p][lane]];
`endif
        end
    end

    // A local task abort may leave a response on the external source channel.
    // Keep accepting it up to LAST before admitting a new task. A global reset
    // resets the source service as well as this unit.
    always_ff @(posedge clk) begin
        if (rst) outstanding <= 0;
        else if (req_valid && req_ready) outstanding <= 1;
        else if (resp_valid && resp_ready && resp_last) outstanding <= 0;
    end

    always_ff @(posedge clk) begin
        if (rst || cancel || dispatch) begin
            running <= dispatch && !rst && !cancel;
            cmd_index <= 0;
            users_left <= '0;
            complete <= '0;
        end else begin
            if (running && !cmd_valid) running <= 0;
            for (int p=0; p<P; p++) begin
                if (final_issue[p] && source_ready[p])
                    users_left[op_seq[p][SLOT_BITS-1:0]][p] <= 0;
            end
            if (req_valid && req_ready) begin
                sequence_tag[next_slot] <= cmd_index;
                users_left[next_slot] <= cmd_users;
                complete[next_slot] <= 0;
                filling <= next_slot;
                cmd_index <= cmd_index + 1'b1;
            end
`ifdef PEG_BOARD_ROW_RAM
            if (!panel && resp_valid && resp_ready && users_left[filling] != 0) begin
`else
            if(panel) begin
                for(int b=0;b<L;b++) if(panel_write[b]) values[panel_slot[SLOT_BITS-1:0]][L*panel_slice+b]<=panel_data[b];
            end else if (resp_valid && resp_ready && users_left[filling] != 0) begin
                for (int i=0; i<4; i++)
                    if (resp_mask[i]) values[filling][resp_row[i][5:0]] <= resp_value[i];
`endif
                if (resp_last) complete[filling] <= 1;
            end
        end
    end
endmodule

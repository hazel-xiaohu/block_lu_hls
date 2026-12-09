// Connect one frozen SSSSM tile to one private tile_io adapter.
// Gate the PE task handshake with this controller. Descriptor and memory
// arguments come from the same dispatch. The result channel may be stalled.
module ssssm_memory_control (
    input logic clk, rst, input logic [2:0] chain_step,
    input logic task_getrf, input logic [63:0] dst_u, output logic factor_store, factor_ack,
    input logic factor_error,identity_csc, output logic identity_ack,
    input logic task_valid, pe_task_ready, output logic task_ready, pe_task_valid,
    input logic [1:0] variant,   // 0 dense/dense, 1 CSC/dense, 2 CSC/CSC
    input logic [63:0] src, dst, input logic [31:0] gid,
    output logic [63:0] dma_src, dma_dst, output logic [31:0] dma_mode,
    output logic dma_start, input logic dma_done, input logic [31:0] dma_status,
    input logic store_valid, ack_ready, pe_done,
    output logic ack_valid, output logic [31:0] ack_gid,
    output logic pe_reset, result_valid, input logic result_ready,
    output logic [31:0] result_status
);
    typedef enum logic [3:0] {IDLE, LOAD_START, LOAD_WAIT, COMPUTE,
        COMMIT_START, COMMIT_WAIT, ACK, RETIRE, ABORT_PE, RESULT, COPY_READ, COPY_READ_WAIT, COPY_WRITE, COPY_WRITE_WAIT, IDENTITY_ACK} state_t;
    state_t state;
    logic early_step_done;
    always_ff @(posedge clk) begin
        if (rst || state == IDLE) early_step_done <= 0;
        else if (state == LOAD_WAIT && pe_done) early_step_done <= 1;
    end
    logic [1:0] selected;
    logic two_results,writing_u;
    logic [2:0] expected_step,accepted_step;
    wire accepts_step=expected_step==0 ? chain_step<=1 :
                      chain_step==expected_step && gid==ack_gid;
    logic [63:0] saved_u;
    assign factor_store=two_results && (state==COMMIT_START || state==COMMIT_WAIT);
    wire bypass = variant == 2 && identity_csc;
    assign task_ready = !rst && state == IDLE && accepts_step && (variant == 3 || pe_task_ready);
    assign pe_task_valid = !rst && state == IDLE && accepts_step && task_valid && variant != 3 && !bypass;
    assign dma_start = state == LOAD_START || state == COMMIT_START || state == COPY_READ || state == COPY_WRITE;
    assign dma_mode = (state == COPY_READ || state == COPY_READ_WAIT) ? 32'd4 :
                      (state == COPY_WRITE || state == COPY_WRITE_WAIT) ? 32'd5 :
                      (state == COMMIT_START || state == COMMIT_WAIT)
                    ? (selected == 2 ? 32'd3 : 32'd2)
                    : (selected == 0 ? 32'd0 : 32'd1);
    assign factor_ack = two_results && state == ACK;
    assign identity_ack = state == IDENTITY_ACK;
    assign ack_valid = state == ACK;
    assign pe_reset = rst || state == ABORT_PE;
    assign result_valid = state == RESULT;
    always_ff @(posedge clk) begin
        if (rst) begin
            state <= IDLE;
            expected_step<=0;accepted_step<=0;selected <= 0;
            two_results <= 0;
            writing_u <= 0;
            saved_u <= 0;
            ack_gid <= 0;
            dma_src <= 0;
            dma_dst <= 0;
            result_status <= 0;
        end else case (state)
            IDLE: if (task_valid && task_ready) begin
                accepted_step<=chain_step;selected <= variant;two_results<=task_getrf;writing_u<=0;saved_u<=dst_u;
                ack_gid <= gid;
                dma_src <= src;
                dma_dst <= dst;
                result_status <= variant == 3 ? 32'd2 : 32'd0;
                if (variant == 3) state <= RESULT;
                else if (bypass) state <= src == dst ? IDENTITY_ACK : COPY_READ;
                else state <= chain_step>=2 ? COMPUTE : LOAD_START;
            end
            COPY_READ: state <= COPY_READ_WAIT;
            COPY_READ_WAIT: if (dma_done) begin
                result_status <= dma_status;
                state <= dma_status == 0 ? COPY_WRITE : RESULT;
            end
            COPY_WRITE: state <= COPY_WRITE_WAIT;
            COPY_WRITE_WAIT: if (dma_done) begin
                result_status <= dma_status;
                state <= dma_status == 0 ? IDENTITY_ACK : RESULT;
            end
            IDENTITY_ACK: state <= RESULT;
            LOAD_START: state <= LOAD_WAIT;
            LOAD_WAIT: if (dma_done) begin
                result_status <= dma_status;
                state <= dma_status == 0 ? COMPUTE : ABORT_PE;
            end
            COMPUTE: if (factor_error) begin result_status<=32'd4;state<=ABORT_PE;end
                     else if((pe_done || early_step_done) && accepted_step>=1 && accepted_step<=3)begin
                         expected_step<=accepted_step+1'b1;state<=RESULT;
                     end else if (store_valid) state <= COMMIT_START;
            COMMIT_START: state <= COMMIT_WAIT;
            COMMIT_WAIT: if (dma_done) begin
                result_status <= dma_status;
                if(dma_status!=0) state<=ABORT_PE;
                else if(two_results && !writing_u) begin
                    dma_dst<=saved_u;writing_u<=1;state<=COMMIT_START;
                end else state<=ACK;
            end
            ACK: if (ack_ready)begin expected_step<=0;state<=RETIRE;end
            RETIRE: if (pe_done) state <= RESULT;
            ABORT_PE: begin expected_step<=0;state<=RESULT;end
            RESULT: if (result_ready) state <= IDLE;
            default: state <= IDLE;
        endcase
    end
endmodule

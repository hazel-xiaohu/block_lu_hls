`timescale 1ns/1ps
// One outstanding single-beat AXI4-Lite transfer. The response register
// is a one-entry elastic FIFO; held responses never block another bank.
module pb_target_axi_bank (
  input logic clk, rst_n,
  input logic cmd_valid, output logic cmd_ready,
  input logic [2:0] client, input logic wr,
  input logic [63:0] addr, input logic [31:0] value,
  output logic rsp_valid, input logic rsp_ready,
  output logic [2:0] tag, output logic [63:0] data, output logic error,
  output logic arvalid, input logic arready, output logic [63:0] araddr,
  input logic rvalid, output logic rready, input logic [63:0] rdata,
  input logic [1:0] rresp,
  output logic awvalid, input logic awready, output logic [63:0] awaddr,
  output logic wvalid, input logic wready, output logic [63:0] wdata,
  output logic [7:0] wstrb, input logic bvalid, output logic bready,
  input logic [1:0] bresp
);
  typedef enum logic [2:0] {FREE,AR,R,AW_W,B,RSP} state_t;
  state_t s;
  logic aw_left,w_left;
  assign cmd_ready=s==FREE;
  assign rsp_valid=s==RSP;
  assign arvalid=s==AR;
  assign rready=s==R;
  assign awvalid=s==AW_W && aw_left;
  assign wvalid=s==AW_W && w_left;
  assign bready=s==B;
  assign awaddr=araddr;
  assign wstrb=8'hf0; // preserve row metadata (low word)
  always_ff @(posedge clk) begin
    if (!rst_n) s<=FREE;
    else case(s)
      FREE: if(cmd_valid) begin
        tag<=client; araddr<=addr; wdata<={value,32'b0};
        aw_left<=1; w_left<=1; s<=wr?AW_W:AR;
      end
      AR: if(arready) s<=R;
      R: if(rvalid) begin data<=rdata; error<=|rresp; s<=RSP; end
      AW_W: begin
        if(awready) aw_left<=0;
        if(wready) w_left<=0;
        if((!aw_left || awready) && (!w_left || wready)) s<=B;
      end
      B: if(bvalid) begin error<=|bresp; data<=0; s<=RSP; end
      RSP: if(rsp_ready) s<=FREE;
      default: s<=FREE;
    endcase
  end
endmodule

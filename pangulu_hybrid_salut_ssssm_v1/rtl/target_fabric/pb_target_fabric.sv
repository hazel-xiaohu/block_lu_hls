`timescale 1ns/1ps
// Target service for one tile/worker/epoch (same contract as
// pb_p4x4_target_server_ip). AXIS struct field 0 occupies the low word.
module pb_target_fabric #(
  parameter integer BANKS=4, STRIPE_LOG2=3, TILE_ROWS=256,
  parameter integer TARGET_CAP=8*TILE_ROWS, ROLLING=0, PARTIAL_COMMIT=0
) (
  input logic clk,rst_n,
  // Rolling: 1=stage, 2=final commit, 3=continuation write (opt-in).
  // Continuations get an AXI-B-backed ACK, never publish a panel. The client
  // must not retire on this ACK: send mode 2 for the final chunk of each output.
  input logic [7:0][1:0] access_mode,
  input logic [BANKS-1:0][63:0] bank_base,
  input logic [7:0] req_valid, output logic [7:0] req_ready,
  input logic [7:0][223:0] req_data,
  output logic [7:0] stage_valid, input logic [7:0] stage_ready,
  output logic [7:0][127:0] stage_data,
  input logic [7:0] out_valid, output logic [7:0] out_ready,
  input logic [7:0][127:0] out_data,
  output logic [7:0] ack_valid, input logic [7:0] ack_ready,
  output logic [7:0][31:0] ack_data,
  output logic [3:0] inv_valid, input logic [3:0] inv_ready,
  output logic [3:0][191:0] inv_data,
  input logic [3:0] ia_valid, output logic [3:0] ia_ready,
  input logic [3:0][63:0] ia_data,
  output logic [BANKS-1:0] arvalid,input logic [BANKS-1:0] arready,
  output logic [BANKS-1:0][63:0] araddr,
  input logic [BANKS-1:0] rvalid, output logic [BANKS-1:0] rready,
  input logic [BANKS-1:0][63:0] rdata,input logic [BANKS-1:0][1:0] rresp,
  output logic [BANKS-1:0] awvalid,input logic [BANKS-1:0] awready,
  output logic [BANKS-1:0][63:0] awaddr,
  output logic [BANKS-1:0] wvalid,input logic [BANKS-1:0] wready,
  output logic [BANKS-1:0][63:0] wdata, output logic [BANKS-1:0][7:0] wstrb,
  input logic [BANKS-1:0] bvalid,output logic [BANKS-1:0] bready,
  input logic [BANKS-1:0][1:0] bresp,
  output logic epoch_done, protocol_error,
  output logic [BANKS-1:0][31:0] reads,writes,conflict_cycles
);
  localparam BL=$clog2(BANKS);
  typedef enum logic [3:0] {IDLE,R_ISSUE,R_WAIT,STAGED,W_ISSUE,W_WAIT,
                           INV,INV_WAIT,ACK,RETIRED} state_t;
  state_t state[8];
  logic [7:0][31:0] start_idx,count,idx,err;
  logic [7:0][127:0] keydata; // matrix_id, column, word_base, word_count
  logic [7:0][1:0] panel;
  logic [7:0] final_word;
  logic [7:0] stage_only,partial_write;
  // HLS submodule (before its exported AXIS regslice) gates TVALID on
  // TREADY. Never make upstream READY depend on a grant requiring VALID.
  logic [7:0] buffered;
  logic [7:0][127:0] output_slot;
  logic [BANKS-1:0][7:0] candidates;
  logic [BANKS-1:0] cv,cr,rv,rrdy,memerr,writing;
  logic [BANKS-1:0][2:0] grant,rr,tag;
  logic [BANKS-1:0][63:0] rd;
  logic [3:0][2:0] inv_rr,inv_owner;
  logic [3:0] stop_sent;
  logic all_retired;

  for(genvar p=0;p<8;p++) begin
    assign req_ready[p]=state[p]==IDLE;
    assign stage_valid[p]=state[p]==STAGED;
    assign ack_valid[p]=state[p]==ACK;
    assign ack_data[p]=err[p];
    assign out_ready[p]=state[p]==W_ISSUE && !buffered[p];
    assign final_word[p]=(idx[p]-start_idx[p]==count[p]-1);
  end
  always_comb begin
    all_retired=1;
    for(int p=0;p<8;p++) if(state[p]!=RETIRED) all_retired=0;
  end
  for(genvar b=0;b<BANKS;b++) begin: banks
    for(genvar p=0;p<8;p++)
      assign candidates[b][p]=(((idx[p]>>STRIPE_LOG2)&(BANKS-1))==b) &&
                  (state[p]==R_ISSUE || (state[p]==W_ISSUE && buffered[p]));
    always_comb begin
      grant[b]=0;
      for(int k=7;k>=0;k--)
        if(candidates[b][(rr[b]+k)&7]) grant[b]=(rr[b]+k)&7;
    end
    assign cv[b]=|candidates[b];
    assign writing[b]=state[grant[b]]==W_ISSUE;
    wire [31:0] i=idx[grant[b]];
    wire [31:0] local_word=((i>>(STRIPE_LOG2+BL))<<STRIPE_LOG2) |
                           (i&((1<<STRIPE_LOG2)-1));
    assign rrdy[b]=1; // destination has a reserved registered slot
    pb_target_axi_bank mem(.clk,.rst_n,.cmd_valid(cv[b]),.cmd_ready(cr[b]),
      .client(grant[b]),.wr(writing[b]),.addr(bank_base[b]+{29'b0,local_word,3'b0}),
      .value(output_slot[grant[b]][63:32]),.rsp_valid(rv[b]),.rsp_ready(rrdy[b]),
      .tag(tag[b]),.data(rd[b]),.error(memerr[b]),
      .arvalid(arvalid[b]),.arready(arready[b]),.araddr(araddr[b]),
      .rvalid(rvalid[b]),.rready(rready[b]),.rdata(rdata[b]),.rresp(rresp[b]),
      .awvalid(awvalid[b]),.awready(awready[b]),.awaddr(awaddr[b]),
      .wvalid(wvalid[b]),.wready(wready[b]),.wdata(wdata[b]),.wstrb(wstrb[b]),
      .bvalid(bvalid[b]),.bready(bready[b]),.bresp(bresp[b]));
  end
  always_comb begin
    // Drain unexpected/stale ACKs and flag them, never release their client.
    ia_ready='1;
  end
  always_ff @(posedge clk) begin
    if(!rst_n) begin
      for(int p=0;p<8;p++) state[p]<=IDLE;
      rr<=0;inv_rr<=0;inv_owner<=0;inv_valid<=0;stop_sent<=0;buffered<=0;
      epoch_done<=0;protocol_error<=0;reads<=0;writes<=0;conflict_cycles<=0;
    end else begin
      epoch_done<=0;
      for(int p=0;p<8;p++) begin
        if(out_valid[p] && out_ready[p]) begin buffered[p]<=1; output_slot[p]<=out_data[p]; end
        if(req_ready[p] && req_valid[p]) begin
          partial_write[p]<=ROLLING && PARTIAL_COMMIT && access_mode[p]==3;
          stage_only[p]<=ROLLING && access_mode[p]==1;
          start_idx[p]<=req_data[p][191:160]; idx[p]<=req_data[p][191:160];
          count[p]<=req_data[p][223:192]; keydata[p]<=req_data[p][159:32];
          panel[p]<=req_data[p][33:32]+(req_data[p][65:64]<<1)+req_data[p][35:34];
          if(req_data[p][31:0]!=p || (ROLLING && !PARTIAL_COMMIT && access_mode[p]==3) || req_data[p][223:192]==0 ||
             req_data[p][223:192]>TILE_ROWS ||
             {1'b0,req_data[p][223:192]}+{1'b0,req_data[p][191:160]}>TARGET_CAP) begin
            err[p]<=1; state[p]<=ACK; protocol_error<=1;
          end else begin err[p]<=0; state[p]<=(ROLLING && access_mode[p]>=2)?W_ISSUE:R_ISSUE; end
        end
        if(stage_valid[p] && stage_ready[p]) begin
          idx[p]<=final_word[p]?start_idx[p]:idx[p]+1;
          state[p]<=final_word[p]?(stage_only[p]?ACK:W_ISSUE):R_ISSUE;
        end
        if(ack_valid[p] && ack_ready[p]) state[p]<=ROLLING?IDLE:RETIRED;
      end
      for(int b=0;b<BANKS;b++) begin
        if((candidates[b] & (candidates[b]-1'b1))!=0)
          conflict_cycles[b]<=conflict_cycles[b]+1;
        if(cv[b] && cr[b]) begin
          rr[b]<=grant[b]+1'b1;
          if(writing[b]) begin
            writes[b]<=writes[b]+1;
            state[grant[b]]<=W_WAIT; buffered[grant[b]]<=0;
            // Never use a worker-supplied index to address unrelated data.
            if(output_slot[grant[b]][31:0]!=idx[grant[b]] ||
               output_slot[grant[b]][127:96]!={31'b0,final_word[grant[b]]}) begin
              err[grant[b]]<=1; protocol_error<=1;
            end else if(output_slot[grant[b]][95:64]!=0) err[grant[b]]<=output_slot[grant[b]][95:64];
          end else begin reads[b]<=reads[b]+1; state[grant[b]]<=R_WAIT; end
        end
        if(rv[b]) begin
          if(memerr[b]) err[tag[b]]<=1;
          if(state[tag[b]]==R_WAIT) begin
            stage_data[tag[b]]<={31'b0,final_word[tag[b]],idx[tag[b]],rd[b]};
            state[tag[b]]<=STAGED;
          end else if(state[tag[b]]==W_WAIT) begin
            idx[tag[b]]<=idx[tag[b]]+1;
            state[tag[b]]<=final_word[tag[b]]?(partial_write[tag[b]]?ACK:INV):W_ISSUE;
          end else protocol_error<=1;
        end
      end
      for(int b=0;b<4;b++) begin
        if(!inv_valid[b]) begin
          if(all_retired && !stop_sent[b]) begin
            inv_data[b]<={32'd1,160'd0}; inv_valid[b]<=1;
          end else for(int k=7;k>=0;k--) begin
            if(state[(inv_rr[b]+k)&7]==INV && panel[(inv_rr[b]+k)&7]==b) begin
              inv_owner[b]<=(inv_rr[b]+k)&7;
              inv_data[b]<={32'd0,keydata[(inv_rr[b]+k)&7],32'((inv_rr[b]+k)&7)};
              inv_valid[b]<=1;
            end
          end
        end else if(inv_ready[b]) begin
          inv_valid[b]<=0;
          if(inv_data[b][191:160]!=0) stop_sent[b]<=1;
          else begin state[inv_owner[b]]<=INV_WAIT; inv_rr[b]<=inv_owner[b]+1'b1; end
        end
        if(ia_valid[b]) begin
          if(ia_data[b][31:0]<8 && panel[ia_data[b][2:0]]==b &&
             (state[ia_data[b][2:0]]==INV_WAIT ||
              (state[ia_data[b][2:0]]==INV && inv_valid[b] && inv_ready[b] &&
               inv_owner[b]==ia_data[b][2:0]))) begin
            if(ia_data[b][63:32]!=0) err[ia_data[b][2:0]]<=ia_data[b][63:32];
            state[ia_data[b][2:0]]<=ACK;
          end else protocol_error<=1;
        end
      end
      if(&stop_sent) begin
        epoch_done<=1; stop_sent<=0;
        for(int p=0;p<8;p++) state[p]<=IDLE;
      end
    end
  end
endmodule

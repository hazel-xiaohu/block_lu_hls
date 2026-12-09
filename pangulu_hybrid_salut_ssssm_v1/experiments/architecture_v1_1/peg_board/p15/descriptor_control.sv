// Four independent child lifecycles, one DDR fill at a time. A single owner
// holds the AXI read port until every beat of its descriptor is retired.
module peg_descriptor_control(
    input logic clk,resetn,
    input logic [31:0] awaddr,araddr,wdata, input logic [3:0] wstrb,
    input logic awvalid,wvalid,bready,arvalid,rready,
    output wire awready,wready,arready,output logic bvalid,rvalid,
    output logic [1:0] bresp,rresp,output logic [31:0] rdata,
    output wire dma_arvalid,input logic dma_arready,output logic [63:0] dma_araddr,
    output wire [7:0] dma_arlen,input logic dma_rvalid,output wire dma_rready,
    input logic dma_rlast,input logic [1:0] dma_rresp,
    input logic [3:0] busy, tile_ready,tile_done,tile_error,
    input logic [3:0][8:0] owner_gid,desc_gid,
    input logic [3:0] bad_header,input logic [3:0][13:0] expected_beats,
    output wire [3:0] load, output logic [13:0] idx,
    output logic [3:0][8:0] parent_tag, output logic [3:0] finish,
    output wire [3:0] tile_valid
);
    typedef enum logic [2:0] {IDLE,FILL,LAUNCH,RUN,ACK,FAULT} child_t;
    child_t child[4];
    typedef enum logic [2:0] {FREE,PLAN,ADDR,DATA,CHECK} dma_t;
    dma_t dma;
    logic [1:0] dest;
    logic [3:0][63:0] ptr;
    logic [3:0][13:0] length;
    logic [13:0] left;
    logic [4:0] burst,remaining;
    logic dma_error;
    wire [7:0] page_left=8'd128-{1'b0,dma_araddr[11:5]};
    wire [4:0] limited=left>16 ? 5'd16 : left[4:0];
    assign dma_arvalid=dma==ADDR;
    assign dma_arlen={3'b0,burst}-1'b1;
    assign dma_rready=dma==DATA;
    wire received=dma_rvalid && dma_rready;
    for(genvar p=0;p<4;p++) begin
        assign load[p]=received && dest==p && !dma_error && dma_rresp==0;
        assign tile_valid[p]=child[p]==LAUNCH;
    end
    logic got_addr,got_data;
    logic [31:0] wa,wd;
    logic [3:0] strobe;
    assign awready=resetn && !got_addr && !bvalid;
    assign wready=resetn && !got_data && !bvalid;
    assign arready=resetn && !rvalid;
    wire [1:0] wp=wa[9:8], rp=araddr[9:8];
    wire writable=child[wp]==IDLE || child[wp]==ACK;
    always_ff @(posedge clk) begin
        if(!resetn) begin
            dma<=FREE;got_addr<=0;got_data<=0;bvalid<=0;rvalid<=0;bresp<=0;rresp<=0;
            finish<=0;parent_tag<=0;ptr<=0;length<=0;idx<=0;dma_error<=0;
            for(int p=0;p<4;p++) child[p]<=IDLE;
        end else begin
            finish<=0;
            for(int p=0;p<4;p++) begin
                if(tile_valid[p] && tile_ready[p]) child[p]<=RUN;
                if(child[p]==RUN && tile_done[p]) child[p]<=ACK;
                if(tile_error[p]) child[p]<=FAULT;
            end
            case(dma)
                PLAN: begin burst<=page_left<limited ? page_left[4:0] : limited;dma<=ADDR;end
                ADDR: if(dma_arready) begin remaining<=burst;dma<=DATA;end
                DATA: if(received) begin
                    idx<=idx+1'b1;left<=left-1'b1;remaining<=remaining-1'b1;
                    dma_araddr<=dma_araddr+32;
                    if(dma_rresp!=0 || dma_rlast!=(remaining==1)) dma_error<=1;
                    if(dma_rlast) begin
                        if(left==1 || dma_error || dma_rresp!=0 || remaining!=1) dma<=CHECK;
                        else dma<=PLAN;
                    end
                end
                CHECK: begin
                    if(dma_error || bad_header[dest] || expected_beats[dest]!=idx ||
                       desc_gid[dest]!=owner_gid[dest] || parent_tag[dest]!=owner_gid[dest] ||
                       !busy[dest] || tile_error[dest]) child[dest]<=FAULT;
                    else child[dest]<=LAUNCH;
                    dma<=FREE;
                end
                default: ;
            endcase
            if(awvalid && awready)begin wa<=awaddr;got_addr<=1;end
            if(wvalid && wready)begin wd<=wdata;strobe<=wstrb;got_data<=1;end
            if(bvalid && bready)bvalid<=0;
            if(rvalid && rready)rvalid<=0;
            if(got_addr && got_data)begin
                got_addr<=0;got_data<=0;bvalid<=1;bresp<=0;
                if(strobe!=15 || wa[23:10]!=0 || !writable)bresp<=2;
                else case(wa[7:0])
                    4: ptr[wp][31:0]<=wd;
                    8: ptr[wp][63:32]<=wd;
                    12: if(wd>=67 && wd<=6723) length[wp]<=wd[13:0];else bresp<=2;
                    16: if(wd<285) parent_tag[wp]<=wd[8:0];else bresp<=2;
                    20: if(!busy[wp] || parent_tag[wp]!=owner_gid[wp]) bresp<=2;
                        else if(wd==1 && dma==FREE && length[wp]>=67 && ptr[wp][4:0]==0)begin
                            dma<=PLAN;dest<=wp;idx<=0;left<=length[wp];dma_araddr<=ptr[wp];
                            dma_error<=0;child[wp]<=FILL;
                        end else if(wd==2)begin finish[wp]<=1;child[wp]<=IDLE;end
                        else bresp<=2;
                    default:bresp<=2;
                endcase
            end
            if(arvalid && arready)begin
                rvalid<=1;rresp<=0;rdata<=0;
                if(araddr[23:10]!=0)rresp<=2;
                else case(araddr[7:0])
                    0:rdata<={7'd0,owner_gid[rp],6'd0,(dma!=FREE),busy[rp],5'd0,child[rp]};
                    4:rdata<=ptr[rp][31:0];
                    8:rdata<=ptr[rp][63:32];
                    12:rdata<={18'd0,length[rp]};
                    16:rdata<={23'd0,parent_tag[rp]};
                    24:rdata<=32'h50454734;
                    default:rresp<=2;
                endcase
            end
        end
    end
endmodule

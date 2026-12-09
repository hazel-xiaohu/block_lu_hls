// One immutable first-tile CSC input shared by the PEG array. Addresses and
// lengths are supplied after the DAG reservation. All sizes are in 32 B beats.
module parent_input_stage (
    input logic clk,rst,reservation,promote,descriptor_valid,release_parent,can_start_load,
    input logic [63:0] descriptor_addr,
    input logic [10:0] descriptor_beats,
    input logic [2:0] reserved_pe,
    input logic [8:0] reserved_gid,
    input logic [7:0][8:0] owner_gid,
    output logic available,loaded,fault,
    output logic [2:0] owner,
    output logic [8:0] tag,
    pool_link local_bus,pool_link.master pool
);
    localparam MAX_BEATS=9+4096/4;
    typedef enum logic [1:0] {EMPTY,FILL,READY,ACTIVE} slot_state_t;
    typedef enum logic [2:0] {IDLE,FETCH_ADDR,FETCH_DATA,PASS_ADDR,PASS_DATA,LOCAL_DATA} read_state_t;
    slot_state_t slot;
    read_state_t state;
    (* ram_style="block" *) logic [255:0] ram[MAX_BEATS];
    logic [63:0] base;
    logic [10:0] size,written,served,ram_index;
    logic [8:0] burst_left;
    logic fetch_turn;
    logic [255:0] buffered;
    wire [63:0] fetch_addr=base+({53'd0,written}<<5);
    wire [10:0] remaining=size-written;
    wire [7:0] page_left=8'd128-{1'b0,fetch_addr[11:5]};
    wire [8:0] fetch_count=(remaining<16 && remaining<page_left) ? remaining :
                           (page_left<16 ? page_left : 16);
    wire [63:0] offset=local_bus.araddr-base;
    wire [8:0] demand_count={1'b0,local_bus.arlen}+1'b1;
    wire hit=slot==ACTIVE && local_bus.read_owner==owner && owner_gid[owner]==tag &&
             local_bus.araddr>=base && offset[4:0]==0 &&
             (offset>>5)+demand_count<=size;
    wire choose_fetch=slot==FILL && !fault && (!local_bus.arvalid || fetch_turn);
    assign available=slot==EMPTY && !fault;
    assign loaded=slot==READY && !fault;

    // The shared pool grants one stable demand address until ARREADY. Fetch
    // and demand alternate at burst boundaries when both are pending.
    wire pass_address=state==PASS_ADDR || (state==IDLE && !choose_fetch && !hit);
    assign pool.arvalid=state==FETCH_ADDR || (pass_address && local_bus.arvalid);
    assign pool.araddr=state==FETCH_ADDR ? fetch_addr : local_bus.araddr;
    assign pool.arlen=state==FETCH_ADDR ? fetch_count-1'b1 : local_bus.arlen;
    assign pool.arsize=5;
    assign pool.arburst=1;
    assign pool.read_owner=state==FETCH_ADDR || state==FETCH_DATA ? owner : local_bus.read_owner;
    assign local_bus.arready=(pass_address && pool.arready) ||
                              (state==IDLE && !choose_fetch && hit);
    assign pool.rready=state==FETCH_DATA || (state==PASS_DATA && local_bus.rready);
    assign local_bus.rvalid=state==LOCAL_DATA || (state==PASS_DATA && pool.rvalid);
    assign local_bus.rdata=state==LOCAL_DATA ? buffered : pool.rdata;
    assign local_bus.rresp=state==LOCAL_DATA ? 0 : pool.rresp;
    assign local_bus.rlast=state==LOCAL_DATA ? burst_left==1 : pool.rlast;

    always_ff @(posedge clk) begin
        if(rst) begin
            slot<=EMPTY;state<=IDLE;fault<=0;fetch_turn<=0;
            base<=0;size<=0;written<=0;served<=0;tag<=0;owner<=0;burst_left<=0;ram_index<=0;
        end else begin
            if(slot==EMPTY && reservation && descriptor_valid && (can_start_load || descriptor_beats==0) && !fault) begin
                if(descriptor_beats>MAX_BEATS || descriptor_addr[4:0]!=0) fault<=1;
                else begin
                    base<=descriptor_addr;size<=descriptor_beats;written<=0;served<=0;
                    tag<=reserved_gid;owner<=reserved_pe;
                    slot<=descriptor_beats==0 ? READY : FILL;
                end
            end
            if(promote) slot<=size==0 ? EMPTY : ACTIVE;
            if(slot==ACTIVE && release_parent) slot<=EMPTY;
            case(state)
                IDLE: if(choose_fetch) state<=FETCH_ADDR;
                      else if(local_bus.arvalid) begin
                          if(hit) begin
                              ram_index<=offset>>5;
                              buffered<=ram[offset[15:5]];
                              burst_left<=demand_count;
                              state<=LOCAL_DATA;
                          end else if(pool.arready) begin state<=PASS_DATA;fetch_turn<=1;end
                          else state<=PASS_ADDR;
                      end
                FETCH_ADDR: if(pool.arready) begin
                    burst_left<=fetch_count;state<=FETCH_DATA;fetch_turn<=0;
                end
                FETCH_DATA: if(pool.rvalid) begin
                    if(pool.rresp!=0 || pool.rlast!=(burst_left==1)) fault<=1;
                    if(!fault && written<size) ram[written]<=pool.rdata;
                    written<=written+1'b1;burst_left<=burst_left-1'b1;
                    if(pool.rlast) begin
                        state<=IDLE;
                        if(written+1'b1==size) slot<=READY;
                    end
                end
                PASS_ADDR: if(local_bus.arvalid && pool.arready) begin state<=PASS_DATA;fetch_turn<=1;end
                PASS_DATA: if(pool.rvalid && local_bus.rready && pool.rlast) state<=IDLE;
                LOCAL_DATA: if(local_bus.rready) begin
                    served<=served+1'b1;
                    if(served+1'b1==size) slot<=EMPTY;
                    if(burst_left==1) state<=IDLE;
                    else begin
                        ram_index<=ram_index+1'b1;buffered<=ram[ram_index+1'b1];burst_left<=burst_left-1'b1;
                    end
                end
            endcase
        end
    end
    // AXI writes and the source-column stream retain their independent grants.
    assign pool.awvalid=local_bus.awvalid;assign pool.awaddr=local_bus.awaddr;
    assign pool.awlen=local_bus.awlen;assign pool.awsize=local_bus.awsize;assign pool.awburst=local_bus.awburst;
    assign local_bus.awready=pool.awready;assign pool.wvalid=local_bus.wvalid;assign pool.wdata=local_bus.wdata;
    assign pool.wstrb=local_bus.wstrb;assign pool.wlast=local_bus.wlast;assign local_bus.wready=pool.wready;
    assign local_bus.bvalid=pool.bvalid;assign local_bus.bresp=pool.bresp;assign pool.bready=local_bus.bready;
    assign pool.req_valid=local_bus.req_valid;assign pool.req_key=local_bus.req_key;assign pool.req_rows=local_bus.req_rows;
    assign pool.req_owner=local_bus.req_owner;assign local_bus.req_ready=pool.req_ready;
    assign local_bus.resp_valid=pool.resp_valid;assign local_bus.resp_last=pool.resp_last;
    assign local_bus.resp_row=pool.resp_row;assign local_bus.resp_mask=pool.resp_mask;
    assign local_bus.resp_value=pool.resp_value;assign pool.resp_ready=local_bus.resp_ready;
endmodule

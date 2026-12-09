// One sorted 64-column CSC image per start. Payload location is fixed by
// the ABI, so records can reach DDR before the column pointers are complete.
module factor_stream_writer(
    input logic ap_clk, ap_rst_n, ap_start,
    output logic ap_done, ap_ready, ap_idle,
    input logic [63:0] dst,
    input logic [263:0] stripes_dout,
    input logic stripes_empty_n,
    output logic stripes_read,
    output logic m_axi_ddr_AWVALID, input logic m_axi_ddr_AWREADY,
    output logic [63:0] m_axi_ddr_AWADDR,
    output logic [7:0] m_axi_ddr_AWLEN, output logic [2:0] m_axi_ddr_AWSIZE,
    output logic [1:0] m_axi_ddr_AWBURST, m_axi_ddr_AWLOCK,
    output logic [3:0] m_axi_ddr_AWCACHE, m_axi_ddr_AWQOS, m_axi_ddr_AWREGION,
    output logic [2:0] m_axi_ddr_AWPROT, output logic m_axi_ddr_AWID, m_axi_ddr_AWUSER,
    output logic m_axi_ddr_WVALID, input logic m_axi_ddr_WREADY,
    output logic [255:0] m_axi_ddr_WDATA, output logic [31:0] m_axi_ddr_WSTRB,
    output logic m_axi_ddr_WLAST, m_axi_ddr_WID, m_axi_ddr_WUSER,
    input logic m_axi_ddr_BVALID, output logic m_axi_ddr_BREADY
);
    typedef enum logic [2:0] {IDLE, SELECT_BURST, ADDRESS, DATA, RESPONSE, DONE} state_t;
    state_t state;
    logic [63:0] base, next_addr;
    logic [9:0] stripes;
    logic [12:0] nnz, colptr[0:63];
    logic [3:0] pending_count, header_index;
    logic [703:0] pending, next_pending; // up to 3 previous + 8 new records
    logic [3:0] append_count;
    logic [255:0] fifo[0:31];
    logic [4:0] tail, head;
    logic [5:0] used;
    logic [10:0] payload_sent;
    logic header, writing_header;
    logic [4:0] burst_len, left, limit_beats;
    logic [7:0] to_boundary;
    wire pop = state==DATA && !writing_header && m_axi_ddr_WREADY;
    wire push = (pending_count>=4 || (stripes==512 && pending_count!=0)) && used<32;
    wire [3:0] carry = !push ? pending_count : pending_count>=4 ? pending_count-4'd4 : 4'd0;
    assign stripes_read = state!=IDLE && state!=DONE && stripes<512 && carry<4 && stripes_empty_n;
    wire packed_all = stripes==512 && pending_count==0;
    always_comb begin
        next_pending = push ? pending >> 256 : pending;
        append_count = 0;
        if(stripes_read)begin
            for(int lane=0;lane<8;lane++)begin
                if(stripes_dout[256+lane])begin
                    next_pending[64*(int'(carry)+int'(append_count))+:64] =
                        {stripes_dout[32*lane+:32],26'd0,stripes[2:0],3'(lane)};
                    append_count = append_count+1'b1;
                end
            end
        end
    end
    // Send complete bursts as they form. Flush the last partial burst after
    // the last stripe. Write the nine pointer beats only after payload B.
    always_comb begin
        header = packed_all && used==0;
        next_addr = header ? base+32*header_index : base+288+32*payload_sent;
        to_boundary = 8'd128-{1'b0,next_addr[11:5]};
        limit_beats = to_boundary<16 ? to_boundary[4:0] : 5'd16;
        if(header && limit_beats>9-header_index) limit_beats=9-header_index;
        if(!header && packed_all && used<limit_beats) limit_beats=used[4:0];
    end
    assign ap_done=state==DONE;
    assign ap_ready=ap_done;
    assign ap_idle=state==IDLE;
    assign m_axi_ddr_AWVALID=state==ADDRESS;
    assign m_axi_ddr_AWLEN=burst_len-8'd1;
    assign m_axi_ddr_AWSIZE=3'd5;
    assign m_axi_ddr_AWBURST=2'b01;
    assign m_axi_ddr_AWCACHE=4'b0011;
    assign {m_axi_ddr_AWID,m_axi_ddr_AWLOCK,m_axi_ddr_AWQOS,m_axi_ddr_AWREGION,m_axi_ddr_AWPROT,m_axi_ddr_AWUSER}='0;
    assign m_axi_ddr_WVALID=state==DATA;
    assign m_axi_ddr_WLAST=state==DATA && left==1;
    assign m_axi_ddr_WSTRB='1;
    assign {m_axi_ddr_WID,m_axi_ddr_WUSER}='0;
    assign m_axi_ddr_BREADY=state==RESPONSE;
    always_comb begin
        m_axi_ddr_WDATA=fifo[head];
        if(writing_header)begin
            m_axi_ddr_WDATA='0;
            if(header_index<8)
                for(int i=0;i<8;i++) m_axi_ddr_WDATA[32*i+:32]={19'd0,colptr[8*header_index+i]};
            else m_axi_ddr_WDATA[12:0]=nnz;
        end
    end
    always_ff @(posedge ap_clk)begin
        if(!ap_rst_n || (state==IDLE && ap_start))begin
            state<=ap_rst_n ? SELECT_BURST : IDLE;
            stripes<=0; nnz<=0; pending_count<=0; pending<='0;
            used<=0; tail<=0; head<=0; payload_sent<=0; header_index<=0;
            writing_header<=0; left<=0; burst_len<=0; m_axi_ddr_AWADDR<=0; base<=dst;
        end else begin
            if(push || stripes_read)begin
                pending<=next_pending;
                pending_count<=carry+append_count;
            end
            if(stripes_read)begin
                if(stripes[2:0]==0) colptr[stripes[8:3]]<=nnz;
                stripes<=stripes+1'b1;
                nnz<=nnz+append_count;
            end
            if(push)begin fifo[tail]<=pending[255:0]; tail<=tail+1'b1; end
            if(pop)begin head<=head+1'b1; payload_sent<=payload_sent+1'b1; end
            case({push,pop})
                2'b10: used<=used+1'b1;
                2'b01: used<=used-1'b1;
                default: ;
            endcase
            case(state)
                SELECT_BURST: if(header || (limit_beats!=0 && used>=limit_beats))begin
                    m_axi_ddr_AWADDR<=next_addr; burst_len<=limit_beats; left<=limit_beats;
                    writing_header<=header; state<=ADDRESS;
                end
                ADDRESS: if(m_axi_ddr_AWREADY)state<=DATA;
                DATA: if(m_axi_ddr_WREADY)begin
                    if(writing_header)header_index<=header_index+1'b1;
                    left<=left-1'b1;
                    if(left==1)state<=RESPONSE;
                end
                RESPONSE: if(m_axi_ddr_BVALID)state<=writing_header && header_index==9 ? DONE : SELECT_BURST;
                DONE: state<=IDLE;
                default: ;
            endcase
        end
    end
endmodule

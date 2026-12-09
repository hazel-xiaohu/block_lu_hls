// AXI4-Lite control page for loading a new graph and timing a board run.
// 0x00 command (1 clear for programming, 2 start), 0x04 GID, 0x08 parents
// (three 9-bit tags, 511 for no predecessor), 0x0c status, 0x10/14 elapsed
// cycles, 0x18/1c first child dispatch through last successful child ACK.
// Counters are stable for multi-word PS reads once DONE is set.
module peg_board_control #(parameter P=8, MAX_TASKS=285)(
    input logic clk, resetn,
    input logic [7:0] awaddr, araddr, input logic awvalid, wvalid, arvalid,
    output logic awready, wready, arready, bvalid, rvalid,
    input logic bready, rready, input logic [31:0] wdata,
    input logic [3:0] wstrb, output logic [1:0] bresp, rresp,
    output logic [31:0] rdata,
    output logic array_rst, dag_clear, dag_write,
    output logic [8:0] dag_index, output logic [26:0] dag_parents,
    input logic [P-1:0] child_accept, child_ack,
    input logic array_done, array_fault
);
    typedef enum logic [1:0] {CONFIGURE, RUN, COMPLETE, FAILED} state_t;
    state_t state;
    logic got_addr,got_data,has_first;
    logic [7:0] addr;
    logic [31:0] data;
    logic [3:0] strobes;
    logic [8:0] selected;
    logic [9:0] count;
    logic [63:0] ticks,first_child,span;
    assign array_rst=!resetn || state==CONFIGURE;
    assign awready=resetn && !got_addr && !bvalid;
    assign wready=resetn && !got_data && !bvalid;
    assign arready=resetn && !rvalid;
    always_ff @(posedge clk) begin
        if(!resetn)begin
            state<=CONFIGURE;got_addr<=0;got_data<=0;bvalid<=0;rvalid<=0;
            bresp<=0;rresp<=0;rdata<=0;dag_clear<=1;dag_write<=0;
            selected<=0;dag_index<=0;dag_parents<=0;count<=0;
            ticks<=0;first_child<=0;span<=0;has_first<=0;
        end else begin
            dag_clear<=0;dag_write<=0;
            if(awvalid && awready)begin addr<=awaddr;got_addr<=1;end
            if(wvalid && wready)begin data<=wdata;strobes<=wstrb;got_data<=1;end
            if(bvalid && bready)bvalid<=0;
            if(rvalid && rready)rvalid<=0;
            if(state==RUN)begin
                ticks<=ticks+1'b1;
                if(!has_first && |child_accept)begin first_child<=ticks;has_first<=1;end
                if(has_first && |child_ack)span<=ticks-first_child;
                if(array_fault)state<=FAILED;
                else if(array_done)state<=COMPLETE;
            end
            if(got_addr && got_data)begin
                bvalid<=1;bresp<=0;got_addr<=0;got_data<=0;
                if(strobes!=4'hf || state==RUN)bresp<=2;
                else case(addr)
                    8'h00: if(data==1)begin
                        state<=CONFIGURE;dag_clear<=1;count<=0;selected<=0;
                        ticks<=0;first_child<=0;span<=0;has_first<=0;
                    end else if(data==2 && state==CONFIGURE && count!=0)state<=RUN;
                    else bresp<=2;
                    8'h04: if(state==CONFIGURE && data<MAX_TASKS)selected<=data[8:0];
                           else bresp<=2;
                    8'h08: if(state==CONFIGURE && count==selected && !data[31:27] &&
                                 count<MAX_TASKS)begin
                        dag_index<=selected;dag_parents<=data[26:0];dag_write<=1;count<=count+1'b1;
                    end else bresp<=2;
                    default:bresp<=2;
                endcase
            end
            if(arvalid && arready)begin
                rvalid<=1;rresp<=0;
                case(araddr)
                    8'h04:rdata<=selected;
                    8'h0c:rdata<={count,20'b0,state};
                    8'h10:rdata<=ticks[31:0];
                    8'h14:rdata<=ticks[63:32];
                    8'h18:rdata<=span[31:0];
                    8'h1c:rdata<=span[63:32];
                    default:begin rdata<=0;rresp<=2;end
                endcase
            end
        end
    end
endmodule

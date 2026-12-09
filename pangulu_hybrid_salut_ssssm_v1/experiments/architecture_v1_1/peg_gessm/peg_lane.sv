// One FP32 multiply/subtract lane. A four-lane PE stripes each bank across
// two word memories so the common 8-word Load/Store port maintains its width.
module peg_lane #(parameter P=2, B=0, L=16/P, CW=6-$clog2(P)) (
    input logic clk,rst,load,fetch,fire,
    input logic [8:0] stripe,
    input logic [7:0][31:0] load_words,
    output wire [8/L-1:0][31:0] store_words,
    input logic [5:0] row,col,
    input logic [31:0] value,scalar,aux_value,
    input logic aux_read,aux_write, input logic [5:0] aux_row,
    output wire pending
);
    localparam H=8/L;
    logic [2:0] active;
    logic [CW+2:0] addr_q[3];
    logic [2:0] half_q;
    wire [CW+2:0] addr={row[5:3],col[5:$clog2(P)]};
    wire [CW+2:0] stripe_addr={stripe[8:6],stripe[5:$clog2(P)]};
    wire [CW+2:0] aux_addr={aux_row[5:3],col[5:$clog2(P)]};
    wire [31:0] prod,updated;
    wire pv,uv;
    assign pending=|active;
    always_ff @(posedge clk) begin
        active<=rst?0:{active[1:0],fire};
        half_q<={half_q[1:0],row[2]};
        addr_q[0]<=addr; addr_q[1]<=addr_q[0]; addr_q[2]<=addr_q[1];
    end
    for(genvar h=0;h<H;h++) begin: half
        logic [31:0] mem[8*(64/P)];
        logic [31:0] q;
        always_ff @(posedge clk) begin
            if(fetch) q<=mem[stripe_addr];
            else if(aux_read && (H==1 || aux_row[2]==h)) q<=mem[aux_addr];
            else if(fire && (H==1 || row[2]==h)) q<=mem[addr];
            if(load) mem[stripe_addr]<=load_words[B+h*L];
            else if(aux_write && (H==1 || aux_row[2]==h)) mem[aux_addr]<=aux_value;
            else if(active[2] && uv && (H==1 || half_q[2]==h)) mem[addr_q[2]]<=updated;
        end
        assign store_words[h]=q;
    end
    wire [31:0] old=store_words[H==1?0:half_q[0]];
    pb_persistent64_fmul_32ns_32ns_32_3_max_dsp_0_ip mul(.aclk(clk),.aclken(1'b1),
        .s_axis_a_tvalid(fire),.s_axis_a_tdata(value),.s_axis_b_tvalid(fire),.s_axis_b_tdata(scalar),
        .m_axis_result_tvalid(pv),.m_axis_result_tdata(prod));
    pb_persistent64_fsub_32ns_32ns_32_4_full_dsp_1_ip sub(.aclk(clk),.aclken(1'b1),
        .s_axis_a_tvalid(pv),.s_axis_a_tdata(old),.s_axis_b_tvalid(pv),.s_axis_b_tdata(prod),
        .m_axis_result_tvalid(uv),.m_axis_result_tdata(updated));
endmodule

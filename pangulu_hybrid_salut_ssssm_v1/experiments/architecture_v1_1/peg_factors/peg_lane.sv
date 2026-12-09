// One FP32 multiply/subtract lane. A four-lane PE stripes each bank across
// two word memories so the common 8-word Load/Store port maintains its width.
module peg_lane #(parameter P=2, B=0, L=16/P, CW=6-$clog2(P)) (
    input logic clk,rst,load,fetch,fire,
    input logic [8:0] stripe,
    input logic [7:0][31:0] load_words,
    output wire [8/L-1:0][31:0] store_words,
    input logic [5:0] row,col,
    input logic [31:0] value,scalar,aux_value,
    input logic scale_fire, output wire scale_retired, output wire [31:0] product,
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
    logic scale_q;
    always_ff @(posedge clk) scale_q<=!rst && scale_fire;
    assign scale_retired=scale_q && pv;
    assign product=prod;
    assign pending=(|active) || scale_q;
    always_ff @(posedge clk) begin
        active<=rst?0:{active[1:0],fire};
        half_q<={half_q[1:0],row[2]};
        addr_q[0]<=addr; addr_q[1]<=addr_q[0]; addr_q[2]<=addr_q[1];
    end
    for(genvar h=0;h<H;h++) begin: half
        (* ram_style="block" *) logic [31:0] mem[8*(64/P)];
        logic [31:0] q;
        wire aux_rd = aux_read && (H==1 || aux_row[2]==h);
        wire aux_wr = aux_write && (H==1 || aux_row[2]==h);
        wire scale_wr = scale_retired && (H==1 || half_q[0]==h);
        wire update_wr = active[2] && uv && (H==1 || half_q[2]==h);
        wire read_en = fetch || aux_rd || (fire && (H==1 || row[2]==h));
        wire [CW+2:0] read_addr = fetch ? stripe_addr : aux_rd ? aux_addr : addr;
        wire [CW+2:0] write_addr = load ? stripe_addr : aux_wr ? aux_addr :
                                   scale_wr ? addr_q[0] : addr_q[2];
        wire [31:0] write_data = load ? load_words[B+h*L] : aux_wr ? aux_value :
                                 scale_wr ? prod : updated;
        always_ff @(posedge clk) begin
            if (read_en) q <= mem[read_addr];
            if (load || aux_wr || scale_wr || update_wr) mem[write_addr] <= write_data;
        end
        assign store_words[h]=q;
    end
    wire [31:0] old=store_words[H==1?0:half_q[0]];
    pb_persistent64_fmul_32ns_32ns_32_3_max_dsp_0_ip mul(.aclk(clk),.aclken(1'b1),
        .s_axis_a_tvalid(fire || scale_fire),.s_axis_a_tdata(value),.s_axis_b_tvalid(fire || scale_fire),.s_axis_b_tdata(scalar),
        .m_axis_result_tvalid(pv),.m_axis_result_tdata(prod));
    pb_persistent64_fsub_32ns_32ns_32_4_full_dsp_1_ip sub(.aclk(clk),.aclken(1'b1),
        .s_axis_a_tvalid(pv && !scale_q),.s_axis_a_tdata(old),.s_axis_b_tvalid(pv && !scale_q),.s_axis_b_tdata(prod),
        .m_axis_result_tvalid(uv),.m_axis_result_tdata(updated));
endmodule

// One outstanding normalization. A result is routed to the PE that requested it.
module gessm_divider #(parameter P=4)(
    input logic clk,rst,
    input logic [P-1:0] request,
    input logic [P-1:0][31:0] numerator,denominator,
    output logic [P-1:0] grant,done,
    output logic [31:0] quotient
);
    logic busy,valid;
    logic [$clog2(P)-1:0] selected,owner;
    always_comb begin
        selected=0;
        for(int i=P-1;i>=0;i--) if(request[i]) selected=i;
        grant='0;
        if(!rst && !busy && |request) grant[selected]=1;
        done='0;
        if(busy && valid && !rst) done[owner]=1;
    end
    always_ff @(posedge clk) begin
        if(rst) busy<=0;
        else if(|grant) begin busy<=1;owner<=selected;end
        else if(valid) busy<=0;
    end
    pb_persistent64_fdiv_32ns_32ns_32_9_no_dsp_1_ip ip(
        .aclk(clk),.aclken(1'b1),.s_axis_a_tvalid(|grant),.s_axis_b_tvalid(|grant),
        .s_axis_a_tdata(numerator[selected]),.s_axis_b_tdata(denominator[selected]),
        .m_axis_result_tvalid(valid),.m_axis_result_tdata(quotient));
endmodule

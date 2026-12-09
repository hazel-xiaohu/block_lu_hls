// The PE consumes commands and engine steps in strictly increasing index
// order. Prime entry zero during DMA. A synchronous BRAM read then looks one
// entry ahead; retain the exposed word for arbitrary stalls at the same index.
module peg_sequence_table #(parameter AW=10, W=128)(
    input logic clk, wr, input logic [AW-1:0] wa,
    input logic [W-1:0] wd, input logic [AW-1:0] index,
    output wire [W-1:0] value
);
    (* ram_style="block" *) logic [W-1:0] mem[0:(1<<AW)-1];
    logic [W-1:0] first, ahead, held;
    logic [AW-1:0] prev;
    always_ff @(posedge clk) begin
        if(wr) begin mem[wa]<=wd; if(wa==0) first<=wd; end
        ahead<=mem[index+1'b1];
        prev<=index;
        if(index!=prev) held<=ahead;
    end
    assign value=index==0 ? first : (index!=prev ? ahead : held);
endmodule

// A descriptor beat is 32 bytes (little endian). Three header beats are
// followed by 64 column records, optional TSTRF U values, commands, then the
// four independent step lists. One table set belongs to one active PEG.
module peg_descriptor_tables(
    input logic clk, load, input logic [13:0] idx, input logic [255:0] data,
    input logic [15:0] cmd_index, input logic [3:0][15:0] op_index,
    input logic [5:0] j,k, input logic [3:0][5:0] js,
    output logic [1:0] kind, output logic [8:0] gid,
    output logic [6:0] rows,cols, output logic [31:0] target_id,eps,
    output logic [63:0] src,dst,dst_u,source_base,
    output logic [63:0][5:0] column_map,
    output wire cmd_valid, output wire [10:0] cmd_key,
    output wire [3:0] cmd_users, output wire [63:0] cmd_rows,
    output wire [3:0] op_valid, output wire [3:0][15:0] op_seq,
    output wire [3:0][5:0] op_col, output wire [3:0][31:0] op_scalar,
    output wire [3:0][63:0] op_rows,
    output wire [63:0] amask,lmask,umask,source_mask,
    output wire [3:0][63:0] target_mask, output wire [3:0] u_present,
    output wire [3:0][31:0] u_value,output wire [31:0] diag,
    output logic successor_valid,chain_lookahead, output logic [31:0] successor_target,
    output logic [1:0] successor_kind,output logic [8:0] successor_gid,
    output logic bad_header, output wire [13:0] expected_beats
);
    logic [11:0] ncmd;
    logic [3:0][10:0] nops;
    logic [13:0] cmd_start;
    logic [13:0] step_start[0:4];
    assign step_start[0]=cmd_start+ncmd;
    for(genvar p=0;p<4;p++)assign step_start[p+1]=step_start[p]+nops[p];
    assign expected_beats=step_start[4];
    wire [13:0] col_offset=idx-14'd3;
    wire [13:0] u_offset=idx-14'd67;
    wire col_write=load && idx>=3 && idx<67;
    (* ram_style="distributed" *) logic [63:0] a[64],l[64],u[64];
    (* ram_style="distributed" *) logic [31:0] diagonal[64];
    assign {amask,lmask,umask}={a[j],l[j],u[j]};
    assign source_mask=kind==0 ? l[k] : a[k];
    assign diag=diagonal[k];
    always_ff @(posedge clk) if(load) begin
        case(idx)
            0: begin
                kind<=data[33:32]; gid<=data[72:64]; target_id<=data[127:96];
                rows<=data[134:128]; cols<=data[142:136]; eps<=data[191:160];
                ncmd<=data[203:192]; cmd_start<=data[33:32]==2 ? 579 : 67;
                bad_header<=data[31:0]!=32'h34474550 || data[63:32]>3 || data[95:64]>284 ||
                     data[135:128]==0 || data[135:128]>64 || data[143:136]==0 ||
                     data[143:136]>64 || data[223:192]>2048;
            end
            1: {source_base,dst_u,dst,src}<=data;
            2: begin
                for(int p=0;p<4;p++) nops[p]<=data[32*p+:11];
                successor_valid<=data[128];chain_lookahead<=data[129];
                successor_kind<=data[131:130];successor_gid<=data[144:136];
                successor_target<=data[191:160];
                if(data[31:0]>1024 || data[63:32]>1024 || data[95:64]>1024 || data[127:96]>1024 ||
                    |{source_base[4:0],src[4:0],dst[4:0],dst_u[4:0]}) bad_header<=1;
            end
            default: ;
        endcase
        if(col_write) begin
            a[col_offset[5:0]]<=data[63:0];l[col_offset[5:0]]<=data[127:64];
            u[col_offset[5:0]]<=data[191:128];diagonal[col_offset[5:0]]<=data[223:192];
            column_map[col_offset[5:0]]<=data[229:224];
        end
    end
    wire [13:0] ci=idx-cmd_start;
    wire cmd_wr=load && idx>=cmd_start && idx<step_start[0];
    peg_sequence_table #(.AW(11),.W(79)) ct(.clk,.wr(cmd_wr),.wa(ci[10:0]),
        .wd({data[127:64],data[35:32],data[10:0]}),.index(cmd_index[10:0]),.value({cmd_rows,cmd_users,cmd_key}));
    assign cmd_valid=cmd_index<ncmd;
    for(genvar p=0;p<4;p++)begin: engine
        assign target_mask[p]=a[js[p]];
        assign u_present[p]=u[js[p]][k];
        // The panel's GROUP_READ edge fetches the operands that GROUP_CAPTURE
        // consumes on the following edge. Each engine has an independent read.
        (* ram_style="block" *) logic [255:0] uv[512];
        logic [255:0] q;
        logic [2:0] lane;
        always_ff @(posedge clk)begin
            if(load && idx>=67 && idx<cmd_start) uv[u_offset[8:0]]<=data;
            q<=uv[{js[p],k[5:3]}];lane<=k[2:0];
        end
        assign u_value[p]=q[32*lane+:32];
        wire [13:0] si=idx-step_start[p];
        wire step_wr=load && idx>=step_start[p] && idx<step_start[p+1];
        peg_sequence_table #(.AW(10),.W(118)) st(.clk,.wr(step_wr),.wa(si[9:0]),
            .wd({data[191:128],data[95:64],data[37:32],data[15:0]}),.index(op_index[p][9:0]),
            .value({op_rows[p],op_scalar[p],op_col[p],op_seq[p]}));
        assign op_valid[p]=op_index[p]<nops[p];
    end
endmodule

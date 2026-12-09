interface peg_link;
    logic tile_valid,tile_ready,tile_done,tile_error,finish;
    logic [8:0] parent_tag;
    logic [1:0] kind; logic [2:0] chain_step; logic chain_lookahead; logic [1:0] full_csc_options;
    logic [6:0] rows,cols;
    logic [31:0] eps;
    logic [63:0][5:0] column_map;
    logic [15:0] cmd_index; logic cmd_valid;
    logic [10:0] cmd_key,req_key;
    logic [63:0] cmd_rows,req_rows;
    logic [3:0] cmd_users,op_valid;
    logic [3:0][15:0] op_index,op_seq;
    logic [3:0][5:0] op_col;
    logic [3:0][31:0] op_scalar,resp_row,resp_value;
    logic [3:0][63:0] op_rows;
    logic req_valid,req_ready,resp_valid,resp_ready,resp_last;
    logic [3:0] resp_mask;
    logic [5:0] k,j;
    logic [3:0][5:0] js;
    logic [63:0] source_mask,amask,lmask,umask;
    logic [3:0][63:0] target_mask;
    logic [3:0] u_present; logic [3:0][31:0] u_value;logic [31:0] diag;
    logic [63:0] src,dst,dst_u,araddr,awaddr;
    logic arvalid,arready,rvalid,rready,rlast,awvalid,awready,wvalid,wready,wlast,bvalid,bready;
    logic [1:0] rresp,bresp;
    logic [7:0] arlen,awlen; logic [255:0] rdata,wdata;logic [31:0] wstrb;
    modport control(input tile_valid,finish,parent_tag,kind,chain_step,chain_lookahead,full_csc_options,rows,cols,eps,column_map,
                    cmd_valid,cmd_key,cmd_rows,cmd_users,op_valid,op_seq,op_col,op_scalar,op_rows,
                    source_mask,amask,lmask,umask,target_mask,u_present,u_value,diag,src,dst,dst_u,
                    output tile_ready,tile_done,tile_error,cmd_index,op_index,k,j,js);
endinterface

interface pool_link;
    logic arvalid,arready,rvalid,rready,rlast,awvalid,awready,wvalid,wready,wlast,bvalid,bready;
    logic [63:0] araddr,awaddr;logic [7:0] arlen,awlen;logic [1:0] rresp,bresp;
    logic [255:0] rdata,wdata;logic [31:0] wstrb;
    logic [2:0] arsize,awsize;logic [1:0] arburst,awburst;
    logic req_valid,req_ready,resp_valid,resp_ready,resp_last;
    logic [2:0] read_owner,req_owner;logic [10:0] req_key;logic [63:0] req_rows;
    logic [3:0] resp_mask;logic [3:0][31:0] resp_row,resp_value;
    modport master(output read_owner,arvalid,araddr,arlen,arsize,arburst,rready,awvalid,awaddr,awlen,awsize,awburst,
                   wvalid,wdata,wstrb,wlast,bready,req_valid,req_owner,req_key,req_rows,resp_ready,
                   input arready,rvalid,rdata,rresp,rlast,awready,wready,bvalid,bresp,
                   req_ready,resp_valid,resp_last,resp_mask,resp_row,resp_value);
endinterface

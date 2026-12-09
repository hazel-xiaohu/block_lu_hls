// One ordered burst per direction, one shared source-column response at a
// time. Hold the grant across backpressure, through RLAST, B, or source LAST.
module shared_pool #(parameter P=8)(input logic clk,rst,peg_link local_port[P],pool_link.master pool);
    typedef enum logic [1:0] {FREE,ADDRESS,DATA,RESPONSE} state_t;
    state_t rs,ws,ss;
    logic [2:0] reader,writer,source,rr,wr,sr;
    wire [P-1:0] ar,aw,req,rrdy,brdy,srdy,wv,wl;
    wire [P-1:0][63:0] ra,wa,rows;
    wire [P-1:0][7:0] rl,al;wire [P-1:0][255:0] wd;
    wire [P-1:0][31:0] strb;wire [P-1:0][10:0] key;
    function automatic logic [2:0] select_owner(input logic [P-1:0] v,input logic [2:0] rot);
        logic [2:0] pick;pick=0;
        for(int i=P-1;i>=0;i--)if(v[(rot+i)%P])pick=(rot+i)%P;
        return pick;
    endfunction
    for(genvar p=0;p<P;p++)begin
        assign ar[p]=local_port[p].arvalid;assign aw[p]=local_port[p].awvalid;assign req[p]=local_port[p].req_valid;
        assign ra[p]=local_port[p].araddr;assign wa[p]=local_port[p].awaddr;assign rl[p]=local_port[p].arlen;assign al[p]=local_port[p].awlen;
        assign wd[p]=local_port[p].wdata;assign wl[p]=local_port[p].wlast;assign wv[p]=local_port[p].wvalid;assign strb[p]=local_port[p].wstrb;
        assign rrdy[p]=local_port[p].rready;assign brdy[p]=local_port[p].bready;
        assign key[p]=local_port[p].req_key;assign rows[p]=local_port[p].req_rows;assign srdy[p]=local_port[p].resp_ready;
        assign local_port[p].arready=rs==ADDRESS && reader==p && pool.arready;
        assign local_port[p].rvalid=rs==DATA && reader==p && pool.rvalid;
        assign local_port[p].rlast=pool.rlast;assign local_port[p].rdata=pool.rdata;assign local_port[p].rresp=pool.rresp;
        assign local_port[p].awready=ws==ADDRESS && writer==p && pool.awready;
        assign local_port[p].wready=ws==DATA && writer==p && pool.wready;
        assign local_port[p].bvalid=ws==RESPONSE && writer==p && pool.bvalid;assign local_port[p].bresp=pool.bresp;
        assign local_port[p].req_ready=ss==ADDRESS && source==p && pool.req_ready;
        assign local_port[p].resp_valid=ss==DATA && source==p && pool.resp_valid;
        assign local_port[p].resp_last=pool.resp_last;assign local_port[p].resp_mask=pool.resp_mask;
        assign local_port[p].resp_row=pool.resp_row;assign local_port[p].resp_value=pool.resp_value;
    end
    assign pool.read_owner=reader;
    assign pool.arvalid=rs==ADDRESS && ar[reader];assign pool.araddr=ra[reader];assign pool.arlen=rl[reader];
    assign pool.rready=rs==DATA && rrdy[reader];assign pool.awvalid=ws==ADDRESS && aw[writer];
    assign pool.awaddr=wa[writer];assign pool.awlen=al[writer];assign pool.wvalid=ws==DATA && wv[writer];
    assign pool.wdata=wd[writer];assign pool.wstrb=strb[writer];assign pool.wlast=wl[writer];
    assign pool.bready=ws==RESPONSE && brdy[writer];
    assign pool.req_owner=source;assign pool.req_valid=ss==ADDRESS && req[source];
    assign pool.req_key=key[source];assign pool.req_rows=rows[source];assign pool.resp_ready=ss==DATA && srdy[source];
    assign pool.arburst=2'b01;assign pool.awburst=2'b01;assign pool.arsize=5;assign pool.awsize=5;
    always_ff @(posedge clk)begin
        if(rst)begin rs<=FREE;ws<=FREE;ss<=FREE;rr<=0;wr<=0;sr<=0;reader<=0;writer<=0;source<=0;end
        else begin
            case(rs)
                FREE: if(|ar)begin reader<=select_owner(ar,rr);rs<=ADDRESS;end
                ADDRESS: if(pool.arvalid && pool.arready)rs<=DATA;
                DATA: if(pool.rvalid && pool.rready && pool.rlast)begin rr<=reader+1'b1;rs<=FREE;end
            endcase
            case(ws)
                FREE: if(|aw)begin writer<=select_owner(aw,wr);ws<=ADDRESS;end
                ADDRESS: if(pool.awvalid && pool.awready)ws<=DATA;
                DATA: if(pool.wvalid && pool.wready && pool.wlast)ws<=RESPONSE;
                RESPONSE: if(pool.bvalid && pool.bready)begin wr<=writer+1'b1;ws<=FREE;end
            endcase
            case(ss)
                FREE: if(|req)begin source<=select_owner(req,sr);ss<=ADDRESS;end
                ADDRESS: if(pool.req_valid && pool.req_ready)ss<=DATA;
                DATA: if(pool.resp_valid && pool.resp_ready && pool.resp_last)begin sr<=source+1'b1;ss<=FREE;end
            endcase
        end
    end
endmodule

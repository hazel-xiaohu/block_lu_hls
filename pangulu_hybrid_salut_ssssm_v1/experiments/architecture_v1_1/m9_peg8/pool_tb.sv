`timescale 1ns/1ps
module pool_tb;
    logic clk=0,rst=1;always #2 clk=~clk;
    peg_link local_port[8]();pool_link pool();
    shared_pool arb(.*);
    int cycle=0,rd=-1,wr=-1,src=-1,rb=0,wb=0,sb=0;
    bit [7:0] reads,writes,sources;
    for(genvar p=0;p<8;p++)begin
        logic ar=1,aw=1,s=1;int received=0,sreceived=0,sent=0;
        assign local_port[p].arvalid=ar;assign local_port[p].awvalid=aw;
        assign local_port[p].araddr=p*4096;assign local_port[p].awaddr=p*4096;
        assign local_port[p].arlen=2;assign local_port[p].awlen=2;
        assign local_port[p].rready=(cycle+p)%3!=0;assign local_port[p].bready=(cycle+p)%4!=0;
        assign local_port[p].wvalid=sent<3;assign local_port[p].wlast=sent==2;
        assign local_port[p].wdata=p*16+sent;assign local_port[p].wstrb='1;
        assign local_port[p].req_valid=s;assign local_port[p].req_key=p;assign local_port[p].req_rows=3;
        assign local_port[p].resp_ready=(cycle+p)%4!=0;
        always @(posedge clk)if(!rst)begin
            if(ar && local_port[p].arready)ar<=0;if(aw && local_port[p].awready)aw<=0;
            if(s && local_port[p].req_ready)s<=0;
            if(local_port[p].rvalid && local_port[p].rready)begin
                if(local_port[p].rdata!==p*16+received || local_port[p].rlast!==(received==2))$fatal;
                received<=received+1;if(received==2)reads[p]<=1;
            end
            if(local_port[p].wvalid && local_port[p].wready)sent<=sent+1;
            if(local_port[p].bvalid && local_port[p].bready)begin if(sent!=3 || writes[p])$fatal;writes[p]<=1;end
            if(local_port[p].resp_valid && local_port[p].resp_ready)begin
                if(local_port[p].resp_value!==p*16+sreceived || local_port[p].resp_last!==(sreceived==1))$fatal;
                sreceived<=sreceived+1;if(sreceived==1)sources[p]<=1;
            end
        end
    end
    assign pool.arready=rd<0 && cycle%3==0;assign pool.awready=wr<0 && cycle%4==0;
    assign pool.rvalid=rd>=0;assign pool.rdata=rd*16+rb;assign pool.rlast=rb==2;assign pool.rresp=0;
    assign pool.wready=wr>=0 && wb<3 && cycle%3!=0;assign pool.bvalid=wr>=0 && wb==3;assign pool.bresp=0;
    assign pool.req_ready=src<0 && cycle%4==0;assign pool.resp_valid=src>=0;assign pool.resp_value=src*16+sb;
    assign pool.resp_row=sb;assign pool.resp_last=sb==1;assign pool.resp_mask=1;
    always @(posedge clk)if(!rst)begin
        cycle<=cycle+1;if(cycle>500)$fatal;
        if(pool.arvalid && pool.arready)begin rd<=pool.araddr/4096;rb<=0;end
        if(pool.rvalid && pool.rready)begin rb<=rb+1;if(pool.rlast)rd<=-1;end
        if(pool.awvalid && pool.awready)begin wr<=pool.awaddr/4096;wb<=0;end
        if(pool.wvalid && pool.wready)begin if(pool.wdata!==wr*16+wb || pool.wlast!==(wb==2))$fatal;wb<=wb+1;end
        if(pool.bvalid && pool.bready)wr<=-1;
        if(pool.req_valid && pool.req_ready)begin if(pool.req_key!=pool.req_owner)$fatal;src<=pool.req_owner;sb<=0;end
        if(pool.resp_valid && pool.resp_ready)begin sb<=sb+1;if(pool.resp_last)src<=-1;end
        if(&reads && &writes && &sources)begin $display("M9_POOL_PASS requesters=8 read_bursts=8 write_bursts=8 source_columns=8");$finish;end
    end
    initial begin repeat(4)@(negedge clk);rst=0;end
endmodule

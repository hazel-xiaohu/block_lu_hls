`timescale 1ns/1ps
module tb;
    import "DPI-C" function void m9_init(string path,int mode);
    import "DPI-C" function void m9_start(int p,int gid);
    import "DPI-C" function int m9_next(int p);
    import "DPI-C" function void m9_ack(int p);
    import "DPI-C" function int m9_field(int p,int key);
    import "DPI-C" function int m9_map(int p,int c);
    import "DPI-C" function longint unsigned m9_mask(int p,int role,int c);
    import "DPI-C" function int m9_value(int p,int role,int c,int r);
    import "DPI-C" function int m9_size(int p,int engine);
    import "DPI-C" function longint unsigned m9_entry(int p,int engine,int idx,int field_id);
    import "DPI-C" function int m9_bus(int p,int addr,int lane,int store,int data);
    import "DPI-C" function int m9_check(string path);
    import "DPI-C" function int m9_stage(int p,int gid);
    import "DPI-C" function int m9_staged_word(int idx,int lane);
    localparam P=8;
    logic clk=0,rst=1;
    localparam STAGE_BASE=32'h10000000, GID_STRIDE=65536;
    logic prefetch_enable,descriptor_valid=0,reservation,promote;
    logic [63:0] descriptor_addr=0;
    logic [10:0] descriptor_beats=0;
    wire [2:0] reserved_pe;
    wire [8:0] reserved_gid;
    string flat,gold;int mode=1,cycle=0,peak=0,logfd,sim_limit;
    wire [8:0] next_gid;
    wire [7:0] eligible=(mode==4 && (next_gid==70 || next_gid==71)) ? 8'h01 : 8'hff;
    int option=1,trace_fd;
    always @(negedge clk) begin
        if(rst || !reservation) descriptor_valid=0;
        else if(!descriptor_valid) begin
            descriptor_addr=STAGE_BASE+reserved_gid*GID_STRIDE;
            descriptor_beats=m9_stage(reserved_pe,reserved_gid);
            descriptor_valid=1;
        end
    end
    logic [P-1:0] staged_first=0;
    logic [P-1:0][8:0] staged_first_gid;
    always @(posedge clk) if(promote) begin staged_first[reserved_pe]<=descriptor_beats!=0;staged_first_gid[reserved_pe]<=reserved_gid;end


    always #3.333 clk=~clk;
    peg_link port[P]();
    wire [P-1:0] busy;wire [P-1:0][8:0] owner_gid;wire done,error;
    pool_link pool();
    m9_peg_cluster top(.clk,.rst,.link(port),.*);
    initial begin
        if(!$value$plusargs("flat=%s",flat) || !$value$plusargs("gold=%s",gold)) $fatal(1,"images required");
        void'($value$plusargs("mode=%d",mode));sim_limit=mode==2?2000000000:2500000;
        void'($value$plusargs("prefetch=%d",option));prefetch_enable=option!=0;
        trace_fd=$fopen("prefetch_trace.csv","w");
        $fdisplay(trace_fd,"event,tick,peg,next_gid,current_gid,busy,beats");
        m9_init(flat,mode);logfd=$fopen("parents.csv","w");$fdisplay(logfd,"event,cycle,peg,gid");
        repeat(5) @(negedge clk);#1 rst=0;
    end
    int read_owner=-1,write_owner=-1,source_owner=-1;
    int ra,wa,rdleft=0,wrleft=0,rdelay=0,wdelay=0,sdelay=0;
    logic [10:0] key;
    logic [63:0] response_rows,next_rows;
    logic [3:0] valid_lanes;
    logic [3:0][31:0] response_row;
    wire [P-1:0][3:0][31:0] source_data;
    int reads=0,writes=0,rbeats=0,wbeats=0,source_beats=0;
    always_comb begin
        next_rows=response_rows;response_row=0;valid_lanes=0;
        for(int b=0;b<4;b++)if(next_rows)begin
            for(int r=63;r>=0;r--)if(next_rows[r])response_row[b]=r;
            next_rows=next_rows&(next_rows-1'b1);valid_lanes[b]=1;
        end
    end
    logic [255:0] read_beat;
    task automatic read_word(input int p,addr);
        for(int b=0;b<8;b++) begin
            if(addr>=STAGE_BASE/32) read_beat[32*b+:32]<=m9_staged_word(addr%(GID_STRIDE/32),b);
            else read_beat[32*b+:32]<=m9_bus(p,addr,b,0,0);
        end
    endtask
    assign pool.arready=read_owner<0;assign pool.awready=write_owner<0;
    assign pool.rvalid=read_owner>=0 && !rdelay;assign pool.rlast=rdleft==1;
    assign pool.rdata=read_beat;assign pool.rresp=0;
    assign pool.wready=write_owner>=0 && wrleft!=0 && !wdelay;
    assign pool.bvalid=write_owner>=0 && !wrleft;assign pool.bresp=0;
    assign pool.req_ready=source_owner<0;assign pool.resp_valid=source_owner>=0 && !sdelay;
    assign pool.resp_last=next_rows==0;assign pool.resp_mask=valid_lanes;assign pool.resp_row=response_row;
    assign pool.resp_value=source_data[source_owner<0?0:source_owner];
    wire [P-1:0] computing;
    for(genvar q=0;q<P;q++)assign computing[q]=top.worker[q].peg.pe.phase==top.worker[q].peg.pe.RUN;
    int same_compute=0;
    int demand_beats=0,other_compute_beats=0,other_issue_beats=0;
    wire [P-1:0] issuing;
    for(genvar q=0;q<P;q++)assign issuing[q]=|top.worker[q].peg.pe.lane_active;
    int staged_beats=0,local_beats=0,overlap_issue=0,same_peg_issue=0,reservations=0,nonempty_stages=0;
    int local_index=0;
    always @(posedge clk) if(!rst)begin
        if(top.input_stage.state==top.input_stage.PASS_DATA && pool.rvalid && pool.rready)begin
            demand_beats++;
            if(|(computing & ~(8'b1<<top.shared.read_owner)))other_compute_beats++;
            if(|(issuing & ~(8'b1<<top.shared.read_owner)))other_issue_beats++;
        end
        if(promote)begin
            $fdisplay(trace_fd,"promote,%0d,%0d,%0d,%0d,%0d,%0d",cycle,reserved_pe,reserved_gid,owner_gid[reserved_pe],busy[reserved_pe],descriptor_beats);
            reservations++;if(descriptor_beats)nonempty_stages++;end
        if(top.input_stage.state==top.input_stage.FETCH_DATA && pool.rvalid && pool.rready)begin
            if(top.input_stage.written==0 || top.input_stage.written+1==top.input_stage.size)
                $fdisplay(trace_fd,"%s,%0d,%0d,%0d,%0d,%0d,%0d",
                    top.input_stage.written==0 ? "first_R" : "last_R ",cycle,top.staged_owner,top.staged_gid,
                    owner_gid[top.staged_owner],busy[top.staged_owner],top.input_stage.size);
            staged_beats++;if(computing[top.staged_owner])same_compute++;if(|issuing)overlap_issue++;if(issuing[top.staged_owner])same_peg_issue++;
        end
        if(top.shared.arvalid && top.shared.arready && top.input_stage.hit)
            local_index=(top.shared.araddr%GID_STRIDE)/32;
        if(top.input_stage.state==top.input_stage.LOCAL_DATA && top.shared.rready)begin
            for(int b=0;b<8;b++)
                if(top.shared.rdata[b*32+:32]!==m9_bus(top.staged_owner,top.staged_owner*6144+local_index,b,0,0))
                    $fatal(1,"staged input mismatch PEG=%d beat=%d",top.staged_owner,local_index);
            local_index++;local_beats++;
        end
        cycle<=cycle+1;if($countones(busy)>peak)peak<=$countones(busy);
        if(error || cycle>=sim_limit)$fatal(1,"cluster failure cycle=%0d busy=%h gid=%h failed=%h",cycle,busy,owner_gid,top.failed);
        if(pool.arvalid && pool.arready)begin
            if(pool.araddr%32 || pool.araddr%4096+(pool.arlen+1)*32>4096)$fatal;
            ra<=pool.araddr/32;rdleft<=int'(pool.arlen)+1;read_owner<=pool.araddr/(6144*32);
            read_word(pool.araddr/(6144*32),pool.araddr/32);rdelay<=3;reads<=reads+1;
        end else if(rdelay) rdelay<=rdelay-1;
        else if(read_owner>=0 && pool.rready)begin
            rbeats<=rbeats+1;
            if(rdleft==1)read_owner<=-1;
            else begin rdleft<=rdleft-1;ra<=ra+1;read_word(read_owner,ra+1);end
        end
        if(pool.awvalid && pool.awready)begin
            if(pool.awaddr%32 || pool.awaddr%4096+(pool.awlen+1)*32>4096)$fatal;
            wa<=pool.awaddr/32;wrleft<=int'(pool.awlen)+1;write_owner<=pool.awaddr/(6144*32);
            wdelay<=2;writes<=writes+1;
        end else if(wdelay)wdelay<=wdelay-1;
        else if(write_owner>=0 && wrleft && pool.wvalid)begin
            if(pool.wlast!==(wrleft==1) || pool.wstrb!=='1)$fatal;
            for(int b=0;b<8;b++)void'(m9_bus(write_owner,wa,b,1,pool.wdata[b*32+:32]));
            wbeats<=wbeats+1;wrleft<=wrleft-1;wa<=wa+1;
        end else if(write_owner>=0 && !wrleft && pool.bready)write_owner<=-1;
        if(pool.req_valid && pool.req_ready)begin
            if(!pool.req_rows)$fatal;
            source_owner<=pool.req_owner;key<=pool.req_key;response_rows<=pool.req_rows;sdelay<=8;
        end else if(sdelay)sdelay<=sdelay-1;
        else if(source_owner>=0 && pool.resp_ready)begin
            response_rows<=next_rows;source_beats<=source_beats+1;
            if(!next_rows)source_owner<=-1;else sdelay<=1;
        end
        if(done)begin
            if(|busy || read_owner>=0 || write_owner>=0 || source_owner>=0)$fatal(1,"unretired traffic");
            if(prefetch_enable && local_beats!=staged_beats)$fatal(1,"staging accounting");
            $display("M9_PREFETCH enabled=%0d parents=%0d loaded_inputs=%0d external_beats=%0d replay_beats=%0d overlap_issue=%0d same_peg_issue=%0d same_peg_compute=%0d",
                     option,reservations,nonempty_stages,staged_beats,local_beats,overlap_issue,same_peg_issue,same_compute);
            $display("M9_DEMAND external_beats=%0d other_peg_compute=%0d other_peg_issue=%0d",
                     demand_beats,other_compute_beats,other_issue_beats);
            if(m9_check(gold))$fatal(1,"M9 golden mismatch");
            $display("M9_CLUSTER_PASS mode=%0d cycles=%0d peak=%0d ar=%0d rbeats=%0d aw=%0d wbeats=%0d source_beats=%0d",mode,cycle,peak,reads,rbeats,writes,wbeats,source_beats);
            $fclose(logfd);$fclose(trace_fd);$finish;
        end
    end
    for(genvar p=0;p<P;p++)begin: driver
        logic [63:0] am[64],lm[64],um[64];logic [31:0] lv[64][64],uv[64][64];
        logic [10:0] ck[1024];logic [63:0] cr[1024];logic [3:0] cu[1024];
        logic [15:0] seqs[4][1024];logic [5:0] col[4][1024];
        logic [31:0] scalar[4][1024];logic [63:0] opmask[4][1024];int ops[4],cmds;
        assign port[p].cmd_valid=port[p].cmd_index<cmds;
        assign port[p].cmd_key=ck[port[p].cmd_index[9:0]];assign port[p].cmd_rows=cr[port[p].cmd_index[9:0]];
        assign port[p].cmd_users=cu[port[p].cmd_index[9:0]];
        assign port[p].lmask=lm[port[p].j];assign port[p].umask=um[port[p].j];assign port[p].amask=am[port[p].j];
        assign port[p].source_mask=port[p].kind==0?lm[port[p].k]:am[port[p].k];
        assign port[p].diag=uv[port[p].k][port[p].k];
        for(genvar b=0;b<4;b++)begin
            wire [9:0] ix=port[p].op_index[b][9:0];wire [5:0] j=port[p].js[b];
            assign port[p].op_valid[b]=port[p].op_index[b]<ops[b];
            assign port[p].op_seq[b]=seqs[b][ix];assign port[p].op_col[b]=col[b][ix];
            assign port[p].op_scalar[b]=scalar[b][ix];assign port[p].op_rows[b]=opmask[b][ix];
            assign port[p].target_mask[b]=am[j];assign port[p].u_present[b]=um[j][port[p].k];
            assign port[p].u_value[b]=uv[j][port[p].k];
            assign source_data[p][b]=lv[key[5:0]][response_row[b][5:0]];
        end
        assign port[p].dst=(p*6144+2048)*32;assign port[p].dst_u=(p*6144+4096)*32;
        task automatic prepare;
            port[p].kind=m9_field(p,0);port[p].rows=m9_field(p,1);port[p].cols=m9_field(p,2);port[p].eps=m9_field(p,3);
            for(int c=0;c<64;c++)begin
                port[p].column_map[c]=m9_map(p,c);
                am[c]=m9_mask(p,0,c);lm[c]=m9_mask(p,1,c);um[c]=m9_mask(p,2,c);
                for(int r=0;r<64;r++)begin
                    lv[c][r]=m9_value(p,1,c,r);uv[c][r]=m9_value(p,2,c,r);
                end
            end
            cmds=m9_size(p,4);if(cmds>1024)$fatal;
            for(int i=0;i<cmds;i++)begin ck[i]=m9_entry(p,4,i,0);cu[i]=m9_entry(p,4,i,1);cr[i]=m9_entry(p,4,i,2);end
            for(int e=0;e<4;e++)begin
                ops[e]=m9_size(p,e);if(ops[e]>1024)$fatal;
                for(int i=0;i<ops[e];i++)begin
                    seqs[e][i]=m9_entry(p,e,i,0);col[e][i]=m9_entry(p,e,i,1);
                    scalar[e][i]=m9_entry(p,e,i,2);opmask[e][i]=m9_entry(p,e,i,3);
                end
            end
        endtask
        initial begin
            int token,gid,tile_index;port[p].src=p*6144*32;port[p].tile_valid=0;port[p].finish=0;port[p].parent_tag=511;
            wait(!rst);
            forever begin
                @(negedge clk);if(busy[p])begin
                    gid=owner_gid[p];tile_index=0;port[p].parent_tag=gid;m9_start(p,gid);
                    $fdisplay(logfd,"dispatch,%0d,%0d,%0d",cycle,p,gid);
                    token=m9_next(p);
                    while(token>0)begin
                        if(token==2)begin
                            port[p].src=prefetch_enable && tile_index==0 && staged_first[p] && staged_first_gid[p]==gid ?
                                        STAGE_BASE+gid*GID_STRIDE : p*6144*32;
                            prepare();port[p].tile_valid=1;
                            do @(posedge clk);while(!port[p].tile_ready);
                            @(negedge clk);port[p].tile_valid=0;
                            do @(posedge clk);while(!port[p].tile_done);
                            @(negedge clk);
                        end else @(negedge clk);
                        tile_index++;m9_ack(p);token=m9_next(p);
                    end
                    if(token<0)$fatal(1,"lowering failure");
                    port[p].finish=1;@(posedge clk);
                    if(!top.retire[p] || gid!=owner_gid[p])$fatal(1,"retirement mismatch");
                    $fdisplay(logfd,"retire,%0d,%0d,%0d",cycle,p,gid);
                    @(negedge clk);port[p].finish=0;
                end
            end
        end
    end
endmodule

// Passive cycle counters, sampled on the handshake edge. One row per completed tile.
`define CORE top.worker[p].peg.pe
`define PANEL top.worker[p].peg.pe.panel_control
int pf,seq,first_tick,run_tick,store_tick,ack_tick,run_count,issue_count,lanes_count;
int source_wait,draining,dividing,scaling,group_setup,other_run,rd,wr,sreq,sbeat;
bit measuring;
initial begin
    pf=$fopen($sformatf("tile_profile_%0d.csv",p),"w");
    $fdisplay(pf,"seq,peg,kind,target,group_len,step,rows,cols,start,first_run,first_store,ack,done,run,issue,lanes,source_wait,drain,divide,scale,group_setup,other_run,target_r,target_w,source_req,source_beats");
end
always @(posedge clk) if(!rst)begin
    if(port[p].tile_valid && port[p].tile_ready && port[p].parent_tag==`PROFILE_GID) begin
        measuring=1;seq++;first_tick=cycle;run_tick=-1;store_tick=-1;ack_tick=-1;
        run_count=0;issue_count=0;lanes_count=0;source_wait=0;draining=0;
        dividing=0;scaling=0;group_setup=0;other_run=0;rd=0;wr=0;sreq=0;sbeat=0;
    end
    if(measuring)begin
        if(top.lanes[p].rvalid && top.lanes[p].rready)rd++;
        if(top.lanes[p].wvalid && top.lanes[p].wready)wr++;
        if(top.lanes[p].req_valid && top.lanes[p].req_ready)sreq++;
        if(top.lanes[p].resp_valid && top.lanes[p].resp_ready)sbeat++;
        if(`CORE.phase==`CORE.RUN)begin
            if(run_tick<0)run_tick=cycle;
            run_count++;
            if(|`CORE.lane_active)begin issue_count++;lanes_count+=$countones(`CORE.lane_active);end
            else if(!`CORE.panel && |`CORE.wait_src)source_wait++;
            else if(`CORE.panel && `PANEL.state inside {`PANEL.DIVIDE,`PANEL.DIV_WAIT})dividing++;
            else if(`CORE.panel && `PANEL.state inside {`PANEL.SCALE_READ,`PANEL.SCALE_SEND})scaling++;
            else if(`CORE.panel && `PANEL.state inside {`PANEL.GROUP_READ,`PANEL.GROUP_CAPTURE})group_setup++;
            else if((`CORE.panel && `PANEL.state==`PANEL.DRAIN) || (!`CORE.panel && |`CORE.inflight))draining++;
            else other_run++;
        end
        if(store_tick<0 && `CORE.phase==`CORE.STORE) store_tick=cycle;
        if(top.worker[p].peg.ack_valid && top.worker[p].peg.ack_ready)ack_tick=cycle;
        if(port[p].tile_done)begin
            $fdisplay(pf,"%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d",seq,p,port[p].kind,port[p].target_id,m9_field(p,8),port[p].chain_step,port[p].rows,port[p].cols,first_tick,run_tick,store_tick,ack_tick,cycle,run_count,issue_count,lanes_count,source_wait,draining,dividing,scaling,group_setup,other_run,rd,wr,sreq,sbeat);
            $fflush(pf);measuring=0;
        end
    end
end
// Check sparse scale ordering against the original structural row mask.
if (1) begin: check_scale
    localparam LANES=4; // Four lanes per owner in m9_peg_cluster.
    logic [63:0] due;
    logic [3:0] read_slice, sent_slice;
    logic [LANES-1:0] sent_mask;
    bit have_read;
    int last_sent, sends, scaled_rows, publish_wait;
    always @(posedge clk) begin
        if(rst || `CORE.start) begin
            due=0; have_read=0; sent_mask=0; sends=0; scaled_rows=0; publish_wait=0;
        end else if(`PANEL.SKIP_EMPTY_SCALE && `CORE.panel && `CORE.phase==`CORE.RUN)begin
            if(`CORE.scale_retired[`CORE.owner]!==sent_mask ||
               (sent_mask!=0 && `CORE.retired_slice!==sent_slice))
                $fatal(1,"scale writeback tag/mask");
            sent_mask=0;
            if(`PANEL.state==`PANEL.DIV_WAIT && `PANEL.div_done) begin
                for(int r=0;r<64;r++)
                    due[r]=r<`PANEL.rows && (!`PANEL.getrf || r>`PANEL.k) && `PANEL.source_pattern[r];
                last_sent=-1;
            end
            if(`PANEL.read_stripe)begin
                read_slice=`PANEL.slice;have_read=1;
                if(due[LANES*read_slice+:LANES]=='0) $fatal(1,"read of empty scale slice");
            end
            if(`PANEL.state==`PANEL.SCALE_SEND)begin
                sent_slice=`PANEL.slice;sent_mask=`PANEL.scale;
                if(!have_read || read_slice!=sent_slice || int'(sent_slice)<=last_sent ||
                   sent_mask=='0 || sent_mask!==due[LANES*sent_slice+:LANES])
                    $fatal(1,"scale send order/rows");
                have_read=0;due[LANES*sent_slice+:LANES]='0;last_sent=sent_slice;
                sends++;scaled_rows+=$countones(sent_mask);
            end
            if(`PANEL.state==`PANEL.PUBLISH)begin
                if(due!='0 || have_read)$fatal(1,"incomplete scale column");
                if(`PANEL.pending)publish_wait++;
            end
            if(`PANEL.finished && port[p].parent_tag==`PROFILE_GID)
                $display("SCALE_CHECK gid=%0d kind=%0d sends=%0d rows=%0d publish_wait=%0d",
                         port[p].parent_tag,port[p].kind,sends,scaled_rows,publish_wait);
        end
    end
end
// Panel updates read each workspace bank once and write back to the
// physical address captured at issue, even after group_id advances.
wire [15:0] panel_writeback;
for(genvar owner_idx=0;owner_idx<4;owner_idx++)begin
    for(genvar bank_idx=0;bank_idx<4;bank_idx++)begin
        `define BANK_LANE `CORE.engine[owner_idx].bank[bank_idx].lane
        assign panel_writeback[4*owner_idx+bank_idx]=`BANK_LANE.active[2] && `BANK_LANE.uv;
        always @(posedge clk) if(!rst && `PANEL.run)begin
            if(!$onehot0({`BANK_LANE.fetch,`BANK_LANE.aux_read,`BANK_LANE.fire}))
                $fatal(1,"two reads requested from one panel bank");
            if(`BANK_LANE.aux_read || `BANK_LANE.fire)begin
                for(int stage=0;stage<3;stage++)begin
                    if(`BANK_LANE.active[stage] &&
                       `BANK_LANE.addr_q[stage]==(`BANK_LANE.aux_read ? `BANK_LANE.aux_addr : `BANK_LANE.addr) &&
                       `BANK_LANE.half_q[stage]==(`BANK_LANE.aux_read ? `BANK_LANE.aux_row[2] : `BANK_LANE.row[2]))
                        $fatal(1,"panel read before previous write to same workspace address");
                end
            end
        end
        `undef BANK_LANE
    end
end
bit previous_pending;
logic [5:0] previous_k;
int inner_drain, pivot_drain, prep_inflight, prep_writeback, coeff_inflight;
always @(posedge clk)begin
    if(rst || !`PANEL.run)begin
        previous_pending=0;previous_k=0;
        inner_drain=0;pivot_drain=0;prep_inflight=0;prep_writeback=0;coeff_inflight=0;
    end else begin
        if((`PANEL.k!=previous_k || `PANEL.finished) && previous_pending)
            $fatal(1,"pivot advanced with outstanding writes");
        if((`PANEL.state==`PANEL.PIVOT_READ || `PANEL.finished) && `PANEL.pending)
            $fatal(1,"undrained pivot boundary");
        previous_pending=`PANEL.pending;previous_k=`PANEL.k;
        if(`PANEL.state==`PANEL.DRAIN)begin
            if(&`PANEL.group_id)pivot_drain++;else inner_drain++;
        end
        if(`PANEL.state inside {`PANEL.GROUP_READ,`PANEL.GROUP_CAPTURE})begin
            if(`PANEL.pending)prep_inflight++;
            if(|panel_writeback)prep_writeback++;
            if(`PANEL.pending && |`PANEL.coeff_read)coeff_inflight++;
        end
        if(`PANEL.finished && port[p].parent_tag==`PROFILE_GID)
            $display("GROUP_CHECK gid=%0d kind=%0d inner_drain=%0d pivot_drain=%0d prep_inflight=%0d prep_writeback=%0d coeff_inflight=%0d",
                port[p].parent_tag,port[p].kind,inner_drain,pivot_drain,prep_inflight,prep_writeback,coeff_inflight);
    end
end
`undef CORE
`undef PANEL

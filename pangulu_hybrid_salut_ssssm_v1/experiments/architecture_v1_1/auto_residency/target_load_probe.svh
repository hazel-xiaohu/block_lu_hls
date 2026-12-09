// Passive monitor inside the per-PEG driver of the GID profiling testbench.
if (1) begin : load_timeline
    logic [15:0] lane_load;
    for(genvar o=0;o<4;o++) for(genvar b=0;b<4;b++)
        assign lane_load[4*o+b]=top.worker[p].peg.pe.engine[o].bank[b].lane.load;
    int fd, id, member, slot, expected, first_ar, first_r, last_r, last_rlast;
    int ars, req_beats, beats, we_count, clears, first_we, last_we, last_clear, first_payload;
    int start_tick, run_tick, finished_cmds[4], source_last[4], fill_member;
    bit live, joined, tracking, inflight_cmd;
    initial begin
        fd=$fopen($sformatf("target_load_%0d.csv",p),"w");
        $fdisplay(fd,"gid,peg,seq,kind,target,group_len,member,dispatch,ar_first,r_first,r_last,acc_last_write,inputs_ready,target_ready_run,source_last_fill,source_commands,ar_bursts,r_beats,acc_writes,clear_writes,acc_first_write,last_clear,first_payload,last_rlast");
    end
    always @(posedge clk) if(!rst)begin
        if(port[p].tile_valid && port[p].tile_ready && port[p].parent_tag==`PROFILE_GID)begin
            live=1;tracking=1;id++;start_tick=cycle;run_tick=-1;
            member=m9_field(p,11);joined=port[p].chain_lookahead;slot=joined?member:0;
            if(!joined || member==0)begin
                for(int i=0;i<4;i++)begin finished_cmds[i]=0;source_last[i]=-1;end
                inflight_cmd=0;
            end
            expected=0;
            for(int i=0;i<m9_size(p,4);i++)
                if(!joined || (m9_entry(p,4,i,0)>>6)==member)expected++;
            first_ar=-1;first_r=-1;last_r=-1;last_rlast=-1;last_we=-1;first_we=-1;
            first_payload=-1;last_clear=-1;ars=0;beats=0;req_beats=0;we_count=0;clears=0;
        end
        // Cache-hit responses as well as external returns fill the source slots.
        // A successor's commands can complete while its predecessor is running.
        if(tracking && `CORE.source_wants_req && `CORE.cache_ready && `CORE.within_window)begin
            fill_member=joined?int'(`CORE.cmd_key[7:6]):0;inflight_cmd=1;
        end
        if(tracking && `CORE.cache_valid && `CORE.loader_ready && `CORE.cache_last)begin
            if(!inflight_cmd)$fatal(1,"unmatched source fill");
            finished_cmds[fill_member]++;source_last[fill_member]=cycle;inflight_cmd=0;
        end
        if(live)begin
            if(run_tick<0 && `CORE.phase==`CORE.RUN)run_tick=cycle;
            if(top.lanes[p].arvalid && top.lanes[p].arready && run_tick<0)begin
                if(first_ar<0)first_ar=cycle;
                ars++;req_beats+=1+int'(top.lanes[p].arlen);
            end
            if(top.lanes[p].rvalid && top.lanes[p].rready && run_tick<0)begin
                if(first_r<0)first_r=cycle;
                last_r=cycle;beats++;
                if(top.lanes[p].rlast)last_rlast=cycle;
            end
            if(|lane_load)begin
                if($countones(lane_load)!=4 || `CORE.phase!=`CORE.LOAD)$fatal(1,"bank load enables");
                if(first_we<0)first_we=cycle;
                last_we=cycle;we_count++;
                if(top.worker[p].peg.sparse_active && !top.worker[p].peg.clear_complete)begin
                    clears++;last_clear=cycle;
                end else if(first_payload<0)first_payload=cycle;
            end
            if(port[p].tile_done)begin
                if(req_beats!=beats || last_rlast!=last_r || run_tick<0 ||
                   finished_cmds[slot]!=expected)$fatal(1,"load accounting seq=%0d ar_beats=%0d r=%0d fill=%0d expected=%0d",id,req_beats,beats,finished_cmds[slot],expected);
                $fdisplay(fd,"%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d,%0d",
                    port[p].parent_tag,p,id,port[p].kind,port[p].target_id,m9_field(p,8),member,start_tick,first_ar,first_r,last_r,last_we,
                    run_tick>source_last[slot]?run_tick:source_last[slot],run_tick,source_last[slot],expected,ars,beats,we_count,clears,first_we,last_clear,first_payload,last_rlast);
                $fflush(fd);live=0;
                if(!joined || member+1==m9_field(p,8))tracking=0;
            end
        end
    end
end

if (1) begin: focused_load_check
    int fd,seq,start_tick,stripes,bursts,beats;
    bit live;
    initial fd=$fopen($sformatf("focus_axi_%0d.csv",p),"w");
    always @(posedge clk) begin
        if (!rst && port[p].tile_valid && port[p].tile_ready && port[p].kind==1) begin
            live=1;seq++;start_tick=cycle;stripes=0;bursts=0;beats=0;
        end
        if(live)begin
            if(top.lanes[p].arvalid && top.lanes[p].arready)begin
                $fdisplay(fd,"AR,%0d,%0h,%0d",cycle-start_tick,top.lanes[p].araddr,top.lanes[p].arlen);bursts++;
            end
            if(top.lanes[p].rvalid && top.lanes[p].rready)begin
                $fdisplay(fd,"R,%0d,%064h,%0d",cycle-start_tick,top.lanes[p].rdata,top.lanes[p].rlast);beats++;
            end
            if(`CORE.load_valid && `CORE.load_ready)begin
                if(`CORE.stripe!==stripes[8:0])$fatal(1,"stripe order");
                for(int b=0;b<8;b++)
                    if(`CORE.load_data[b*32+:32]!==sparse_input_word(p,stripes%64,8*(stripes/64)+b))
                        $fatal(1,"load word stripe %0d bank %0d",stripes,b);
                stripes++;
            end
            if(port[p].tile_done)begin
                if(stripes!=512)$fatal(1,"stripe count");
                $display("GESSM_LOAD_CHECK stripes=%0d words=%0d ar=%0d r=%0d",stripes,stripes*8,bursts,beats);
                $fflush(fd);live=0;
            end
        end
    end
end

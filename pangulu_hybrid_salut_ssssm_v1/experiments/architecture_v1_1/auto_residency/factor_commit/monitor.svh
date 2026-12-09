`define WRITER_TILE top.worker[p].peg
int factor_start_cycle, factor_stripes, factor_beats, factor_aw, factor_b;
int first_write_cycle, last_stripe_cycle, concurrent_writes;
always @(posedge clk) if(!rst && `WRITER_TILE.factor_store)begin
    if(`WRITER_TILE.dma_start)begin
        factor_start_cycle=cycle;
        factor_stripes=0;factor_beats=0;factor_aw=0;factor_b=0;
        first_write_cycle=-1;last_stripe_cycle=-1;concurrent_writes=0;
    end
    if(`WRITER_TILE.factor_read && `WRITER_TILE.store_valid)begin
        factor_stripes++;
        last_stripe_cycle=cycle;
    end
    if(top.lanes[p].awvalid && top.lanes[p].awready)factor_aw++;
    if(top.lanes[p].wvalid && top.lanes[p].wready)begin
        if(first_write_cycle<0)first_write_cycle=cycle;
        if(`WRITER_TILE.factor_read && `WRITER_TILE.store_valid)concurrent_writes++;
        factor_beats++;
    end
    if(top.lanes[p].bvalid && top.lanes[p].bready)factor_b++;
    if(`WRITER_TILE.factor_done)begin
        if(factor_stripes!=512 || factor_aw!=factor_b || factor_b==0)
            $fatal(1,"incomplete GETRF factor commit");
        $display("FACTOR_COMMIT gid=%0d target=%0d upper=%0d cycles=%0d stripes=%0d w=%0d aw=%0d b=%0d first_w=%0d last_in=%0d simultaneous=%0d",
            port[p].parent_tag,port[p].target_id,`WRITER_TILE.control.writing_u,cycle-factor_start_cycle,
            factor_stripes,factor_beats,factor_aw,factor_b,first_write_cycle-factor_start_cycle,
            last_stripe_cycle-factor_start_cycle,concurrent_writes);
    end
end
`undef WRITER_TILE

bit [511:0] seen_sparse;
int cleared_count,sent_count;
always @(posedge clk) if(!rst)begin
    if(port[p].tile_valid && port[p].tile_ready)begin
        seen_sparse='0;cleared_count=0;sent_count=0;
    end
    if(top.worker[p].peg.sparse_active)begin
        if(top.worker[p].peg.load_ready && top.worker[p].peg.load_valid)begin
            automatic int addr=top.worker[p].peg.load_addr;
            automatic int c=addr%64;
            automatic int row0=8*(addr/64);
            if(!top.worker[p].peg.clear_complete)begin
                if(addr!=cleared_count || top.worker[p].peg.load_data!==256'd0)$fatal(1,"local zero initialization");
                cleared_count++;
            end else begin
                if(seen_sparse[addr] || am[c][row0+:8]==0)$fatal(1,"duplicate or empty sparse stripe");
                for(int b=0;b<8;b++)if(top.worker[p].peg.load_data[32*b+:32]!==sparse_input_word(p,c,row0+b))
                    $fatal(1,"input stripe mismatch gid=%0d target=%0d col=%0d row=%0d",port[p].parent_tag,port[p].target_id,c,row0+b);
                seen_sparse[addr]=1;sent_count++;
            end
        end
        if(top.worker[p].peg.dma_done && top.worker[p].peg.dma_status==0)begin
            if(cleared_count!=512)$fatal(1,"incomplete local initialization");
            for(int a=0;a<512;a++)
                if(seen_sparse[a]!=(|am[a%64][8*(a/64)+:8]))$fatal(1,"missing sparse stripe");
            $display("SPARSE_LOAD_CHECK gid=%0d target=%0d zero_local=%0d input_stripes=%0d",port[p].parent_tag,port[p].target_id,cleared_count,sent_count);
        end
    end
end

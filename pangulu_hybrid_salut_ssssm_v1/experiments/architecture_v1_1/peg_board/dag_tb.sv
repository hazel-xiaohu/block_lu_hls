// Reload the three real board tables into the same scheduler instance.
// At every dispatch compare its owner and GID against the ROM scheduler.
module dag_tb;
    localparam int N=285, P=8;
    bit clk, rst=1, dag_clear, dag_write;
    logic [8:0] dag_index;
    logic [26:0] dag_parents, table_words[N];
    logic [P-1:0] retire, failed='0, eligible='1;
    logic [P-1:0][8:0] returned_gid,owner_gid,gold_gid;
    wire [P-1:0] busy,gold_busy;
    wire done,error,gold_error;
    logic prefetch_enable=0,stage_available=0,stage_loaded=0,stage_error=0;
    int count;
    always #5 clk=~clk;
    dag_dispatch #(.N(N),.P(P)) dut(.clk,.rst,.dag_clear,.dag_write,.dag_index,.dag_parents,
        .eligible,.busy,.owner_gid,.retire,.failed,.returned_gid,.done,.error,
        .prefetch_enable,.stage_available,.stage_loaded,.stage_error);
    // Fixed table reference. Pad unused entries with a self-dependency so
    // the ROM scheduler never issues them. Compare every owner cycle.
    board_rom_reference #(.N(N),.P(P)) reference(.clk,.rst,.busy(gold_busy),.owner_gid(gold_gid),
        .eligible,.retire,.failed,.returned_gid,.prefetch_enable,.stage_available,.stage_loaded,
        .stage_error,.error(gold_error));
    task run_case(string path, int tasks);
        int ticks;
        @(negedge clk);
        rst=1; dag_clear=1; dag_write=0; retire=0;
        @(negedge clk); dag_clear=0;
        $readmemh(path,table_words,0,tasks-1);
        for(int g=0;g<N;g++)begin
            reference.parent[g] = g<tasks ? table_words[g] : {3{9'(g)}};
            if(g<tasks)begin
                dag_write=1;dag_index=g;dag_parents=table_words[g];@(negedge clk);
            end
        end
        dag_write=0; rst=0; count=0; ticks=0;
        while(!done) begin
            @(negedge clk);
            if({busy,owner_gid} !== {gold_busy,gold_gid} || error || gold_error)
                $fatal(1,"scheduler diverged");
            retire=0; returned_gid=owner_gid;
            for(int p=0;p<P;p++)if(busy[p] && (ticks+p)%5==0)begin
                retire[p]=1;count++;
            end
            ticks++;
            if(ticks>20000)$fatal(1,"timeout");
        end
        if(count!=tasks || busy)$fatal(1,"wrong retirement count");
        $display("BOARD_DAG_PASS parents=%0d cycles=%0d",count,ticks);
    endtask
    initial begin
        run_case("cases/M9/m9_parents.mem",285);
        run_case("cases/add20/m9_parents.mem",5);
        run_case("cases/M2/m9_parents.mem",1);
        $finish;
    end
endmodule

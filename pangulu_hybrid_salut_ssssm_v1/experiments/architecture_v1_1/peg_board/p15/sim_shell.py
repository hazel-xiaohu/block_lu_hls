"""Generate a test-only implementation of the exported PS pins from its real BD wrapper."""
import re,sys
from pathlib import Path
wrapper=Path(sys.argv[1]).read_text()
ports=re.findall(r'^  (input|output) (\[[^\]]+\])?\s*(\w+);',wrapper,re.M)
print('module p15_shell('+',\n'.join(f'{d} logic {w} {n}' for d,w,n in ports)+');')
print('''import "DPI-C" function void m9_init(string path,int mode);
import "DPI-C" function void m9_start(int p,int gid);
import "DPI-C" function int m9_check(string path);
import "DPI-C" function int board_next(int p);
import "DPI-C" function int unsigned board_word(int port,int unsigned addr,int i);
import "DPI-C" function void board_store(int unsigned addr,int i,int unsigned data,int unsigned enable);
import "DPI-C" function void board_ack(int p);
initial pl_clk=0;always #3.333 pl_clk=~pl_clk;
int cycle;always @(posedge pl_clk)begin cycle<=cycle+1;if(cycle>100000000)$fatal(1,"timeout");end
''')
for idx,name in enumerate(['pool','source_col','desc_dma']):
    print('''begin: read_NAME
    logic live=0; logic [63:0] address;logic [8:0] count;int delay_left;
    assign NAME_arready=!live && cycle%5!=1;
    assign NAME_rvalid=live && delay_left==0;
    assign NAME_rlast=count==1; assign NAME_rresp=0;
    always_comb begin
        NAME_rdata=0;
        if(live) for(int i=0;i<8;i++)NAME_rdata[32*i+:32]=board_word(IDX,32'(address),i);
    end
    always @(posedge pl_clk)if(pl_resetn)begin
        if(NAME_arvalid && NAME_arready)begin
            if(NAME_araddr[63:32]!=0 || NAME_araddr[4:0]!=0 || NAME_arsize!=5 || NAME_arburst!=1 ||
               int'(NAME_araddr[11:0])+(1+int'(NAME_arlen))*32>4096)$fatal(1,"invalid read NAME");
            live<=1;address<=NAME_araddr;count<=1+NAME_arlen;delay_left<=3;
        end else if(live && delay_left!=0)delay_left<=delay_left-1;
        else if(NAME_rvalid && NAME_rready)begin address<=address+32;count<=count-1;live<=!NAME_rlast;end
    end
end'''.replace('NAME',name).replace('IDX',str(idx)))
print('''logic writing=0;logic [63:0] waddr;logic [8:0] wleft;
assign pool_awready=!writing && !pool_bvalid;assign pool_wready=writing && cycle%5!=0;assign pool_bresp=0;
always @(posedge pl_clk)begin
 if(!pl_resetn)pool_bvalid<=0;
 else begin
    if(pool_awvalid && pool_awready)begin waddr<=pool_awaddr;wleft<=1+pool_awlen;writing<=1;end
    if(pool_wvalid && pool_wready)begin
        if(pool_wlast!=(wleft==1) || waddr[63:32]!=0)$fatal;
        for(int i=0;i<8;i++)board_store(32'(waddr),i,pool_wdata[32*i+:32],int'(pool_wstrb[4*i+:4]));
        waddr<=waddr+32;wleft<=wleft-1;
        if(pool_wlast)begin writing<=0;pool_bvalid<=1;end
    end
    if(pool_bvalid && pool_bready)pool_bvalid<=0;
 end
end''')
for name in ['core_cfg','desc_cfg']:
    print('''task automatic write_NAME(input int addr,input int data);
        bit a,w;
        @(negedge pl_clk);NAME_awaddr=addr;NAME_wdata=data;NAME_awvalid=1;NAME_wvalid=1;
        while(!a || !w)begin
            @(posedge pl_clk);a|=NAME_awvalid && NAME_awready;w|=NAME_wvalid && NAME_wready;
            @(negedge pl_clk);if(a)NAME_awvalid=0;if(w)NAME_wvalid=0;
        end
        while(!NAME_bvalid)@(negedge pl_clk);
        if(NAME_bresp!=0)$fatal(1,"NAME write addr=%x value=%x",addr,data);
        NAME_bready=1;@(negedge pl_clk);NAME_bready=0;
    endtask
    task automatic read_NAME(input int addr,output int data);
        @(negedge pl_clk);NAME_araddr=addr;NAME_arvalid=1;
        do @(posedge pl_clk);while(!NAME_arready);
        @(negedge pl_clk);NAME_arvalid=0;
        while(!NAME_rvalid)@(negedge pl_clk);
        if(NAME_rresp!=0)$fatal;
        data=NAME_rdata;NAME_rready=1;@(negedge pl_clk);NAME_rready=0;
    endtask'''.replace('NAME',name))
print('''int parent_count;logic [26:0] tags[285];int current[4],pending[4];bit submitted[4],started[285];
int total,accepted,finished;
initial begin
    string flat,gold; int state_code,s,off,gid,peak,busy_count;
    pl_resetn=0;''')
for d,w,n in ports:
    if d=='output' and n.startswith(('core_cfg','desc_cfg')): print(f"    {n}='0;")
print('''    core_cfg_wstrb=15;desc_cfg_wstrb=15;
    if(!$value$plusargs("flat=%s",flat) || !$value$plusargs("gold=%s",gold) || !$value$plusargs("n=%d",parent_count))$fatal;
    m9_init(flat,2);$readmemh("m9_parents.mem",tags,0,parent_count-1);
    repeat(8)@(negedge pl_clk);pl_resetn=1;
    write_core_cfg(0,1);
    for(int g=0;g<parent_count;g++)begin write_core_cfg(4,g);write_core_cfg(8,tags[g]);end
    for(int p=0;p<4;p++)current[p]=-1;
    write_core_cfg(0,2);
    forever begin
        read_core_cfg(12,state_code);if((state_code&3)==3)$fatal(1,"DAG error");
        if((state_code&3)==2)break;
        busy_count=0;
        for(int p=0;p<4;p++)begin
            off=p*256;read_desc_cfg(off,s);
            if((s&7)==5)$fatal(1,"descriptor fault p=%d",p);
            if(s&256)busy_count++;
            gid=(s>>16)&511;
            if((s&256) && current[p]<0 && !started[gid])begin
                started[gid]=1;current[p]=gid;m9_start(p,gid);pending[p]=board_next(p);
                write_desc_cfg(off+16,gid);total++;
            end
            if(current[p]>=0)begin
                if(submitted[p] && (s&7)==4)begin board_ack(p);submitted[p]=0;pending[p]=board_next(p);finished++;end
                if(!submitted[p])begin
                    if(pending[p]==0)begin write_desc_cfg(off+20,2);current[p]=-1;end
                    else if(!(s&512))begin
                        write_desc_cfg(off+4,'h10000000+p*'h100000);write_desc_cfg(off+8,0);
                        write_desc_cfg(off+12,pending[p]);write_desc_cfg(off+20,1);submitted[p]=1;accepted++;
                    end
                end
            end
        end
        if(busy_count>peak)peak=busy_count;
    end
    if(total!=parent_count || finished==0 || accepted!=finished || m9_check(gold))$fatal(1,"board outputs");
    $display("PEG_BOARD_XSIM_PASS parents=%0d rtl_children=%0d ack=%0d peak=%0d cycles=%0d",total,accepted,finished,peak,cycle);
    $finish;
end
endmodule''')

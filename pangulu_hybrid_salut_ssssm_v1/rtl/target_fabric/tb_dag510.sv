`timescale 1ns/1ps
module tb_dag510 #(parameter BANKS=4,N=510,E=922,CAP=18120,WATCHDOG=3000000,LU_SLOTS=4,FLEX=0,MEASURE_SPLIT=0);
  import "DPI-C" function int dag_init(string flat,string refpath,int control);
  import "DPI-C" function int dag_cfg(int i,int field);
  import "DPI-C" function int dag_assign(int p,int t,int tick);
  import "DPI-C" function int dag_matrix(int p,int a);
  import "DPI-C" function int dag_base(int m);
  import "DPI-C" function int dag_len(int m);
  import "DPI-C" function longint unsigned dag_read(int i);
  import "DPI-C" function void dag_write(int i,int unsigned value);
  import "DPI-C" function void dag_stage(int p,int k,longint unsigned w);
  import "DPI-C" function int dag_panels(int p,int tick);
  import "DPI-C" function int dag_compute(int p);
  import "DPI-C" function int unsigned dag_value(int p,int a,int k);
  import "DPI-C" function void dag_prewrite(int m);
  import "DPI-C" function void dag_publish(int p,int m);
  import "DPI-C" function void dag_retire(int p,int tick);
  import "DPI-C" function int dag_finish();
  bit clk=0,rst_n=0; always #5 clk=!clk;
  logic [BANKS-1:0][63:0] bank_base;
  logic [7:0][1:0] access_mode;
  logic [7:0] req_valid,req_ready,stage_valid,stage_ready,out_valid,out_ready,ack_valid,ack_ready;
  logic [7:0][223:0] req_data;
  logic [7:0][127:0] stage_data,out_data;
  logic [7:0][31:0] ack_data;
  logic [3:0] inv_valid,inv_ready,ia_valid,ia_ready;
  logic [3:0][191:0] inv_data;
  logic [3:0][63:0] ia_data;
  logic [BANKS-1:0] arvalid,arready,rvalid,rready,awvalid,awready,wvalid,wready,bvalid,bready;
  logic [BANKS-1:0][63:0] araddr,rdata,awaddr,wdata;
  logic [BANKS-1:0][7:0] wstrb;
  logic [BANKS-1:0][1:0] rresp,bresp;
  logic epoch_done,protocol_error;
  logic [BANKS-1:0][31:0] reads,writes,conflict_cycles;
  pb_target_fabric #(.BANKS(BANKS),.ROLLING(1),.TILE_ROWS(256),.TARGET_CAP(CAP),.PARTIAL_COMMIT(1)) dut(.*);
  logic run,cfg_t,cfg_e,cfg_ss,issue,finished,error;
  logic [15:0] cfg_i,cfg_deg,cfg_lo,cfg_hi,cfg_dst;
  logic [7:0] retire;logic [8:0] tid;logic [2:0] pe;
  pb_fabric_dag_dispatch #(.N(N),.E(E),.LU_SLOTS(LU_SLOTS),.FLEX(FLEX)) scheduler(.*);
  localparam logic [7:0] LU_MASK=(1<<LU_SLOTS)-1;
  int lu_wait_ss_idle=0,ss_wait_lu_idle=0;
  typedef enum {FREE,RQ,RDATA,RACK,PANELS,CALC,WQ,WDATA,WACK} phase_t;
  phase_t phase[8]; int kind[8],argn[8],mid[8],first[8],n[8],pos[8],end_compute[8];
  int rt[BANKS],bt[BANKS],ra[BANKS],wa[BANKS],wd[BANKS];
  bit aw[BANKS],w[BANKS],published[8];
  int ia_tick[4],ia_client[4],tick=0,issued=0,completed=0,cap,control=0;
  int offset[8],total[8],partial_acks=0,stage_cont=0,publishes=0;
  int exp_r=0,exp_w=0;string flat,reference_path;
  function automatic int logical_idx(int b,longint unsigned addr);
    longint unsigned l; l=(addr-bank_base[b])/8;
    return ((l/8)*BANKS+b)*8+l%8;
  endfunction
  task automatic setup_req(int p,int a,int off=0);
    int m;m=dag_matrix(p,a);
    mid[p]=m;argn[p]=a;offset[p]=off;total[p]=dag_len(m);first[p]=dag_base(m)+off;n[p]=(total[p]-off>256?256:total[p]-off);pos[p]=0;published[p]=0;
    if(n[p]<1||n[p]>256||first[p]+n[p]>cap)$fatal(1,"invalid tile");
    if(phase[p]==WQ) begin if(!off)dag_prewrite(m);exp_w+=n[p];end else exp_r+=n[p];
  endtask
  initial begin
    if(!$value$plusargs("flat=%s",flat)||!$value$plusargs("ref=%s",reference_path))$fatal;
    void'($value$plusargs("control=%d",control));
    cap=dag_init(flat,reference_path,control); if(cap!=CAP)$fatal;
    req_valid=0;out_valid=0;stage_ready='1;ack_ready='1;ia_valid=0;
    rvalid=0;bvalid=0;rresp=0;bresp=0;inv_ready=0;
    for(int b=0;b<BANKS;b++)begin bank_base[b]=64'h10000000+b*64'h100000;rt[b]=-1;bt[b]=-1;end
    for(int b=0;b<4;b++)ia_tick[b]=-1;
    for(int p=0;p<8;p++)phase[p]=FREE;
    run=0;cfg_t=0;cfg_e=0;retire=0;
    repeat(4) @(negedge clk);rst_n=1;
    for(int i=0;i<(E>N?E:N);i++)begin
      @(negedge clk);cfg_i=i;cfg_t=i<N;cfg_e=i<E;cfg_dst=i<E?dag_cfg(i,4):0;
      if(i<N)begin cfg_ss=dag_cfg(i,0);cfg_deg=dag_cfg(i,1);cfg_lo=dag_cfg(i,2);cfg_hi=dag_cfg(i,3);end
    end
    @(negedge clk);cfg_t=0;cfg_e=0;
    forever begin
      @(negedge clk);
      run=1;req_valid=0;out_valid=0;ia_valid=0;
      for(int b=0;b<BANKS;b++)begin
        arready[b]=rt[b]<0;awready[b]=!aw[b];wready[b]=!w[b];
        rvalid[b]=rt[b]>=0 && tick>=rt[b];bvalid[b]=bt[b]>=0 && tick>=bt[b];
        if(rvalid[b])rdata[b]=dag_read(ra[b]);
      end
      for(int b=0;b<4;b++)begin
        inv_ready[b]=ia_tick[b]<0;
        if(ia_tick[b]>=0 && tick>=ia_tick[b])begin ia_valid[b]=1;ia_data[b]={32'd0,32'(ia_client[b])};end
      end
      for(int p=0;p<8;p++)begin
        if(phase[p]==PANELS)begin
          int result;result=dag_panels(p,tick);
          if(result<0)begin
            if(control!=2 || !dag_finish())$fatal(1,"stale panel");
            $display("DAG%0d_NEGATIVE_PASS banks=%0d",N,BANKS);$finish;
          end else if(result==1)begin end_compute[p]=tick+dag_compute(p);phase[p]=CALC;end
        end
        if(phase[p]==CALC && tick>=end_compute[p])begin
          phase[p]=WQ;setup_req(p,kind[p]==0?1:0);
        end
        if(phase[p]==RQ || phase[p]==WQ)begin
          access_mode[p]=phase[p]==RQ?1:(offset[p]+n[p]<total[p]?3:2);req_valid[p]=1;
          req_data[p]={32'(n[p]),32'(first[p]),32'(n[p]),32'(first[p]),32'd0,32'(mid[p]),32'(p)};
        end
        if(phase[p]==WDATA)begin out_valid[p]=1;
          out_data[p]={32'(pos[p]+1==n[p]),32'd0,dag_value(p,argn[p],offset[p]+pos[p]),32'(first[p]+pos[p])};
        end
      end
      @(posedge clk);
      if(MEASURE_SPLIT && !FLEX)begin
        if((|scheduler.rl) && !(|(~scheduler.busy & LU_MASK)) && (|(~scheduler.busy & ~LU_MASK)))lu_wait_ss_idle++;
        if((|scheduler.rs) && !(|(~scheduler.busy & ~LU_MASK)) && (|(~scheduler.busy & LU_MASK)))ss_wait_lu_idle++;
      end
      retire<=0;
      if(issue)begin
        if(phase[pe]!=FREE)$fatal(1,"dispatch busy worker");
        kind[pe]=dag_assign(pe,tid,tick);issued++;phase[pe]=RQ;setup_req(pe,0);
      end
      if(protocol_error || error || epoch_done || tick>WATCHDOG)$fatal(1,"protocol/watchdog tick=%0d",tick);
      for(int b=0;b<BANKS;b++)begin
        if(arvalid[b]&&arready[b])begin ra[b]=logical_idx(b,araddr[b]);rt[b]=tick+3;end
        if(rvalid[b]&&rready[b])rt[b]=-1;
        if(awvalid[b]&&awready[b])begin aw[b]=1;wa[b]=logical_idx(b,awaddr[b]);end
        if(wvalid[b]&&wready[b])begin if(wstrb[b]!==8'hf0)$fatal;w[b]=1;wd[b]=wdata[b][63:32];end
        if(aw[b]&&w[b]&&bt[b]<0)bt[b]=tick+4;
        if(bvalid[b]&&bready[b])begin dag_write(wa[b],wd[b]);aw[b]=0;w[b]=0;bt[b]=-1;end
      end
      for(int b=0;b<4;b++)begin
        if(inv_valid[b]&&inv_ready[b])begin
          int p,m;p=inv_data[b][31:0];m=inv_data[b][63:32];
          if(inv_data[b][191:160]!=0 || p>=8 || m!=mid[p] || phase[p]!=WACK || offset[p]+n[p]!=total[p] || published[p])$fatal(1,"bad invalidation");
          publishes++;dag_publish(p,m);published[p]=1;ia_tick[b]=tick+2;ia_client[b]=p;
        end
        if(ia_valid[b]&&ia_ready[b])ia_tick[b]=-1;
      end
      for(int p=0;p<8;p++)begin
        if(req_valid[p]&&req_ready[p])phase[p]=phase[p]==RQ?RDATA:WDATA;
        if(stage_valid[p]&&stage_ready[p])begin
          if(phase[p]!=RDATA || stage_data[p][95:64]!==32'(first[p]+pos[p]) ||
             stage_data[p][127:96]!==32'(pos[p]+1==n[p]))$fatal(1,"bad stage");
          dag_stage(p,offset[p]+pos[p],stage_data[p][63:0]);pos[p]++;if(pos[p]==n[p])phase[p]=RACK;
        end
        if(out_valid[p]&&out_ready[p])begin pos[p]++;if(pos[p]==n[p])phase[p]=WACK;end
        if(ack_valid[p]&&ack_ready[p])begin
          if(ack_data[p]!==0)$fatal;
          if(pos[p]!=n[p])$fatal(1,"ack before complete chunk");
          if(phase[p]==RACK && offset[p]+n[p]<total[p])begin
            stage_cont++;phase[p]=RQ;setup_req(p,argn[p],offset[p]+n[p]);
          end else if(phase[p]==RACK)phase[p]=PANELS;
          else if(phase[p]==WACK && offset[p]+n[p]<total[p] && !published[p])begin
            partial_acks++;phase[p]=WQ;setup_req(p,argn[p],offset[p]+n[p]);
          end
          else if(phase[p]==WACK && published[p])begin
            if(!kind[p] && argn[p]==1)begin phase[p]=WQ;setup_req(p,2);end
            else begin dag_retire(p,tick);completed++;phase[p]=FREE;retire[p]<=1;end
          end else $fatal(1,"premature ACK");
        end
      end
      tick++;
      if(finished)begin
        int sr,sw;sr=0;sw=0;
        if(issued!=N || completed!=N || !dag_finish())$fatal(1,"final mismatch");
        for(int b=0;b<BANKS;b++)begin
          sr+=reads[b];sw+=writes[b];
          $display("DAG_BANK bank=%0d reads=%0d writes=%0d conflicts=%0d",b,reads[b],writes[b],conflict_cycles[b]);
        end
        if(sr!=exp_r || sw!=exp_w)$fatal(1,"lost traffic");
        if(MEASURE_SPLIT)$display("SPLIT_OPPORTUNITY lu=%0d ss=%0d",lu_wait_ss_idle,ss_wait_lu_idle);
        $display("DAG_CHUNKS read_cont=%0d partial_acks=%0d publishes=%0d",stage_cont,partial_acks,publishes);
        $display("DAG%0d_PASS banks=%0d control=%0d issued=%0d completed=%0d cycles=%0d",N,BANKS,control,issued,completed,tick);$finish;
      end
    end
  end
endmodule

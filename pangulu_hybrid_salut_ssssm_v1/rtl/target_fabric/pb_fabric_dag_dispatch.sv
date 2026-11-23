`timescale 1ns/1ps
// Small persistent 4+4 dispatcher for the bank A/B bench. Configuration
// is loaded before timing. Multiple worker retirements are latched together;
// one edge/cycle retires to avoid lost updates on shared successors.
module pb_fabric_dag_dispatch #(parameter N=510,E=922,LU_SLOTS=4,FLEX=0)(
 input logic clk,rst_n,run,cfg_t,cfg_e,input logic [15:0] cfg_i,cfg_deg,cfg_lo,cfg_hi,cfg_dst,
 input logic cfg_ss,input logic [7:0] retire,
 output logic issue,output logic [8:0] tid,output logic [2:0] pe,
 output logic finished,error
);
 logic [N-1:0] rl,rs;
 logic ss[N]; logic [9:0] deg[N],lo[N],hi[N],dst[E];
 logic [7:0] busy,pending;logic [8:0] owner[8];logic [2:0] rr;
 logic [9:0] done_count,edge_ptr,edge_end;
 logic walking;logic [2:0] active;
 logic [2:0] next_pe;
 // Two-level lowest-set-bit encoder: restrict the priority search to one
 // 32-bit chunk after selecting the first nonempty group.
 function automatic logic [8:0] first_task(input logic [511:0] bits);
   int group,bitno;
   group=0; for(int g=15;g>=0;g--) if(|bits[g*32+:32])group=g;
   bitno=0; for(int k=31;k>=0;k--) if(bits[group*32+k])bitno=k;
   return 32*group+bitno;
 endfunction
 always_comb begin
   issue=0;pe=0;
   for(int p=7;p>=0;p--)if(run && !busy[p] &&
      (FLEX ? (|rl || |rs) : (p>=LU_SLOTS ? |rs : |rl)))begin issue=1;pe=p;end
   // Historical priority: LU first when eligible, then lowest ready task id.
   tid=first_task((FLEX ? !(|rl) : pe>=LU_SLOTS) ? rs : rl);
   next_pe=0;
   for(int k=7;k>=0;k--)if(pending[(rr+k)&7])next_pe=(rr+k)&7;
 end
 assign finished=(done_count==N);
 always_ff @(posedge clk) begin
   if(!rst_n)begin rl<=0;rs<=0;busy<=0;pending<=0;walking<=0;done_count<=0;error<=0;rr<=0;end
   else if(!run)begin
     if(cfg_t)begin
       deg[cfg_i]<=cfg_deg;lo[cfg_i]<=cfg_lo;hi[cfg_i]<=cfg_hi;ss[cfg_i]<=cfg_ss;
       rl[cfg_i]<=!cfg_ss && cfg_deg==0;rs[cfg_i]<=cfg_ss && cfg_deg==0;
     end
     if(cfg_e)dst[cfg_i]<=cfg_dst;
   end else begin
     for(int p=0;p<8;p++)if(retire[p])begin
       if(!busy[p] || pending[p] || (walking && p==active))error<=1;
       pending[p]<=1;
     end
     if(issue)begin owner[pe]<=tid;busy[pe]<=1;rl[tid]<=0;rs[tid]<=0;end
     if(!walking && |pending)begin
       pending[next_pe]<=0;active<=next_pe;rr<=next_pe+1'b1;
       edge_ptr<=lo[owner[next_pe]];edge_end<=hi[owner[next_pe]];walking<=1;
     end else if(walking)begin
       if(edge_ptr!=edge_end)begin
         if(deg[dst[edge_ptr]]==0)error<=1;
         if(deg[dst[edge_ptr]]==1)begin
           if(ss[dst[edge_ptr]])rs[dst[edge_ptr]]<=1;else rl[dst[edge_ptr]]<=1;
         end
         deg[dst[edge_ptr]]<=deg[dst[edge_ptr]]-1'b1;edge_ptr<=edge_ptr+1'b1;
       end else begin busy[active]<=0;done_count<=done_count+1'b1;walking<=0;end
     end
   end
 end
endmodule

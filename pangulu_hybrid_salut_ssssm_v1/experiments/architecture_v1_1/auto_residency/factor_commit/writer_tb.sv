`timescale 1ns/1ps
module writer_tb;
    bit clk; always #3 clk=!clk;
    bit rst_n,start,svld,awready,wready,bvalid;
    logic done,sread,awv,wv,wl,br;
    logic [63:0] dst,awaddr;
    logic [7:0] awlen;
    logic [2:0] awsize;
    logic [1:0] awburst;
    logic [255:0] wd;
    logic [31:0] strobe;
    logic [263:0] stripe;
    factor_stream_writer dut(.ap_clk(clk),.ap_rst_n(rst_n),.ap_start(start),.ap_done(done),
        .dst(dst),.stripes_empty_n(svld),.stripes_dout(stripe),.stripes_read(sread),
        .m_axi_ddr_AWADDR(awaddr),.m_axi_ddr_AWVALID(awv),.m_axi_ddr_AWREADY(awready),
        .m_axi_ddr_AWLEN(awlen),.m_axi_ddr_AWSIZE(awsize),.m_axi_ddr_AWBURST(awburst),
        .m_axi_ddr_WVALID(wv),.m_axi_ddr_WREADY(wready),.m_axi_ddr_WDATA(wd),
        .m_axi_ddr_WSTRB(strobe),.m_axi_ddr_WLAST(wl),.m_axi_ddr_BVALID(bvalid),.m_axi_ddr_BREADY(br));
    logic [255:0] expected[0:1032];
    bit seen[0:1032];
    logic [263:0] source_stripe[0:511];
    function automatic bit present(int pattern,int col,int row);
        case(pattern)
            0: return 0;
            1: return 1;
            2: return col%3!=0 && (17*row+col*31)%9<4;
            3: return col==63 && row==63;
            default: return col<4 || col==17 || (col==55 && row==0);
        endcase
    endfunction
    task automatic run_factor(input int pattern,input logic [63:0] address);
        int nnz=0, sent=0, aw_count=0,b_count=0,w_count=0,remaining=0,beat_addr=0,ticks=0;
        bit waiting_b=0,hold_source=0,hold_aw=0,hold_w=0;
        logic [63:0] prev_addr;logic [7:0] prev_len;
        logic [255:0] prev_w;bit prev_last;
        logic [31:0] rng=32'hbd53fac1;
        foreach(expected[i])begin expected[i]=0;seen[i]=0;end
        foreach(source_stripe[i])source_stripe[i]=0;
        for(int col=0;col<64;col++)begin
            expected[col/8][32*(col%8)+:32]=nnz;
            for(int row=0;row<64;row++)begin
                automatic int s=8*col+row/8;
                automatic logic [31:0] value=(col+row)%5==0 ? 32'h80000000 :
                    (col+row)%5==1 ? 32'h0 : (32'h7fc00000 | (col<<8) | row);
                source_stripe[s][32*(row%8)+:32]=value;
                source_stripe[s][256+row%8]=present(pattern,col,row);
                if(present(pattern,col,row))begin
                    expected[9+nnz/4][64*(nnz%4)+:64]={value,32'(row)};
                    nnz++;
                end
            end
        end
        expected[8]=nnz;
        @(negedge clk);dst=address;start=1;
        @(negedge clk);start=0;
        while(!done)begin
            rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;
            svld=sent<512 && (hold_source || rng[0]);
            stripe=sent<512 ? source_stripe[sent] : '0;
            awready=rng[1];wready=rng[2] && ticks%113>13;
            bvalid=waiting_b && (bvalid || rng[3]);
            @(posedge clk);
            if(hold_aw && (!awv || awaddr!==prev_addr || awlen!==prev_len))$fatal(1,"unstable AW");
            if(hold_w && (!wv || wd!==prev_w || wl!==prev_last))$fatal(1,"unstable W");
            hold_aw=awv && !awready;hold_w=wv && !wready;hold_source=svld && !sread;
            prev_addr=awaddr;prev_len=awlen;prev_w=wd;prev_last=wl;
            if(svld && sread)sent++;
            if(awv && awready)begin
                if(remaining || waiting_b || awlen>=16 || awsize!=5 || awburst!=1 ||
                   awaddr[4:0]!=0 || (int'(awaddr[11:0])+32*(int'(awlen)+1))>4096)
                    $fatal(1,"AXI burst contract");
                aw_count++;remaining=awlen+1;beat_addr=(awaddr-dst)/32;
            end
            if(wv && wready)begin
                if(!remaining || beat_addr<0 || beat_addr>=9+(nnz+3)/4 ||
                   seen[beat_addr] || strobe!=='1 || wd!==expected[beat_addr] || wl!==(remaining==1))
                    $fatal(1,"CSC image pattern=%0d beat=%0d",pattern,beat_addr);
                seen[beat_addr]=1;w_count++;beat_addr++;remaining--;
                if(wl)waiting_b=1;
            end
            if(br && bvalid)begin
                if(!waiting_b)$fatal(1,"early B");
                waiting_b=0;b_count++;
            end
            if(++ticks>20000)$fatal(1,"timeout");
            @(negedge clk);
        end
        if(sent!=512 || aw_count!=b_count || waiting_b || remaining || w_count!=9+(nnz+3)/4)
            $fatal(1,"incomplete factor");
        $display("WRITER_PASS pattern=%0d nnz=%0d aw=%0d w=%0d cycles=%0d",pattern,nnz,aw_count,w_count,ticks);
        svld=0;bvalid=0;
    endtask
    initial begin
        repeat(3)@(negedge clk);rst_n=1;
        // The pointer table straddles 4 KiB in two cases; the full case
        // also splits payload bursts at multiple successive page boundaries.
        run_factor(0,64'h10fc0);run_factor(1,64'h20260);run_factor(2,64'h30fe0);
        run_factor(3,64'h40000);run_factor(4,64'h50ee0);
        $finish;
    end
endmodule

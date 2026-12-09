"""Add the streaming GESSM route to the generated sparse-load DMA in a build directory."""
from pathlib import Path
import shutil

src=Path(__file__).resolve().parent
def replace(s,a,b):
    if s.count(a)!=1: raise ValueError(a)
    return s.replace(a,b)

p=Path("ssssm_memory_tile.sv")
s=replace(p.read_text(),"tile_io dma(.ssssm_load","tile_io dma(.gessm_load(task_gessm),.ssssm_load")
p.write_text(s)
d=Path("sparse_dma")
shutil.copyfile(src/"csc4_scatter.sv",d/"csc4_scatter.v")
p=d/"tile_io.v"
s=replace(p.read_text(),"        ssssm_load, sparse_active","        gessm_load, ssssm_load, sparse_active")
s=replace(s,"input ssssm_load,", "input gessm_load, ssssm_load,")
anchor="tile_io_ptrs_V_RAM_AUTO_1R1W #("
s=replace(s,anchor,"""// Only validated, non-full CSC GESSM loads reach state38.
reg gessm_candidate;
always @(posedge ap_clk) begin
    if(!ap_rst_n || ap_done) gessm_candidate<=0;
    else if(ap_CS_fsm_state38) gessm_candidate<=gessm_load && mode==6;
end
wire scatter_ok, fast_fetch, fast_valid, fast_done;
wire fast_path=gessm_candidate && scatter_ok;
wire [7:0] bank_we, fast_mask;
wire [71:0] bank_addr;
wire [255:0] bank_data, fast_words;
wire [8:0] fetch_addr, output_addr;
wire [63:0] fast_pattern;
wire pattern_write=fast_path && ap_CS_fsm_state51 && fast_valid && to_pe_full_n && output_addr<64;
csc4_scatter fast_load(.clk(ap_clk),.reset(!ap_rst_n),
    .start(ap_CS_fsm_state1 && ap_start),.pointer_write(ends_ce0 && ends_we0),
    .pointer_index(ends_address0),.pointer_data(ends_d0),
    .payload_write(gessm_candidate && ap_CS_fsm_state46 && packed_V_ce0 && packed_V_we0),
    .payload_index(packed_V_address0),.payload(packed_V_d0),
    .accepted(scatter_ok),.bank_write(bank_we),.bank_addr(bank_addr),.bank_data(bank_data),
    .emit(fast_path && ap_CS_fsm_state51),.ready(to_pe_full_n),
    .fetch(fast_fetch),.valid(fast_valid),.done(fast_done),.fetch_addr(fetch_addr),
    .output_addr(output_addr),.output_mask(fast_mask),.column_pattern(fast_pattern));
"""+anchor)

# Preserve failed/empty/full routes. A successful streamed scatter reports
# completion at the same loop-exit used after all 64 legacy columns.
for signal in ["assign tmp_fu_1291_p3 =", "tmp_reg_1779 <="]:
    s=replace(s,signal+" c_3_fu_288[32'd6];",signal+" fast_path | c_3_fu_288[32'd6];")
s=replace(s,"&& !sparse_active),\n    .ap_done(legacy_emit",
          "&& !sparse_active && !fast_path),\n    .ap_done(legacy_emit")
for status in ("ap_done","ap_ready"):
    s=replace(s,"sparse_active ? end_sparse : legacy_emit_"+status,
              "fast_path ? fast_done : sparse_active ? end_sparse : legacy_emit_"+status)
for port,new in [("din","fast_words"),("write","(fast_valid && to_pe_full_n)")]:
    old=f"grp_tile_io_Pipeline_VITIS_LOOP_111_12_fu_775_to_pe_{port}"
    s=replace(s,f"to_pe_{port} = {old};", f"to_pe_{port} = fast_path ? {new} : {old};")
for i in range(8):
    name="values_V"+(f"_{i}" if i else "")
    start=s.index(name+"_U("); end=s.index("\n);",start)
    inst=s[start:end]
    for port,old,new in [
        ("address0",name+"_address0",f"bank_we[{i}] ? bank_addr[{9*i}+:9] : fast_fetch ? fetch_addr"),
        ("ce0",name+"_ce0",f"(bank_we[{i}] || fast_fetch) ? 1'b1"),
        ("we0",name+"_we0",f"bank_we[{i}] ? 1'b1 : fast_fetch ? 1'b0"),
        ("d0","grp_tile_io_Pipeline_VITIS_LOOP_99_11_fu_791_"+name+"_d0",f"bank_we[{i}] ? bank_data[{32*i}+:32]")]:
        inst=replace(inst,f".{port}({old})",f".{port}({new} : {old})")
    s=s[:start]+inst+s[end:]
    s=replace(s,anchor,f"assign fast_words[{32*i}+:32]=fast_mask[{i}] ? {name}_q0 : 32'd0;\n"+anchor)
for port,val in [("address0","output_addr[5:0]"),("d0","fast_pattern"),("ce0","1'b1"),("we0","1'b1")]:
    old="present_V_"+port
    s=replace(s,f".{port}({old})",f".{port}(pattern_write ? {val} : {old})")
p.write_text(s)

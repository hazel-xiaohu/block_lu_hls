"""Substitute only the sparse SSSSM Load stages in the frozen 2022.2 DMA netlist.

Both original loops remain connected for all other commands. In particular,
both Commit engines and the AXI reader are the exact baseline RTL.
"""
import shutil
import sys
from pathlib import Path

src=Path(__file__).resolve().parent
dma=Path(sys.argv[1])
out=Path('sparse_dma')
out.mkdir(exist_ok=True)
for path in dma.iterdir():
    if path.suffix in ('.dat','.v') and path.name!='tile_io.v':
        link=out/path.name
        if not link.exists():
            link.symlink_to(path.resolve())
shutil.copyfile(src/'sparse_column_load.sv',out/'sparse_column_load.v')
def replace(text,old,new):
    if text.count(old)!=1:raise ValueError(old)
    return text.replace(old,new)

s=(dma/'tile_io.v').read_text()
s=replace(s,'module tile_io (','''module tile_io (
        ssssm_load, sparse_active, sparse_valid, sparse_ready,
        sparse_addr, sparse_data, clear_complete,''')
s=replace(s,'input   ap_clk;', '''input ssssm_load, sparse_ready, clear_complete;
output sparse_active, sparse_valid;
output [8:0] sparse_addr;
output [255:0] sparse_data;
input   ap_clk;''')
ports=[]
logic=[]
def substitute(instance,tag,outputs):
    global s
    i=s.index(' '+instance+'(');j=s.index('\n);',i)
    inst=s[i:j]
    start=instance+'_ap_start'
    inst=replace(inst,'.ap_start('+start+')','.ap_start('+start+' && !sparse_active)')
    for port,(width,fast) in outputs.items():
        signal=instance+'_'+port
        original=tag+'_'+port
        ports.append(f'wire {width} {original};')
        logic.append(f'assign {signal}=sparse_active ? {fast} : {original};')
        inst=replace(inst,f'.{port}({signal})',f'.{port}({original})')
    s=s[:i]+inst+s[j:]

col='grp_tile_io_Pipeline_VITIS_LOOP_99_11_fu_791'
emit='grp_tile_io_Pipeline_VITIS_LOOP_111_12_fu_775'
substitute(col,'legacy_scatter',{
    'ap_done':('','col_done'),'ap_ready':('','col_done'),
    'mask_V_1_out':('[63:0]','col_mask'),'mask_V_1_out_ap_vld':('','col_done && col_ok'),
    'packed_V_address0':('[9:0]','read_addr'),'packed_V_ce0':('','read_enable'),
    'ap_return':('','col_ok')})
substitute(emit,'legacy_emit',{'ap_done':('','end_sparse'),'ap_ready':('','end_sparse')})
hardware='''
reg active_sparse;
always @(posedge ap_clk) begin
    if (!ap_rst_n || ap_done) active_sparse<=0;
    else if (ap_CS_fsm_state38 && mode==6 && ssssm_load) active_sparse<=1;
end
assign sparse_active=active_sparse;
wire col_done,col_ok,read_enable;
wire [9:0] read_addr;
wire [63:0] col_mask;
wire end_sparse=grp_tile_io_Pipeline_VITIS_LOOP_111_12_fu_775_ap_start && clear_complete;
sparse_column_load load_column(.clk(ap_clk),.reset(!ap_rst_n || !active_sparse),
    .start(grp_tile_io_Pipeline_VITIS_LOOP_99_11_fu_791_ap_start && active_sparse),
    .begin_idx(reg_884),.end_idx(ends_load_6_reg_1803),.column(empty_107_reg_1812),
    .read_addr(read_addr),.read_enable(read_enable),.read_data(packed_V_q0),
    .stripe_valid(sparse_valid),.stripe_ready(sparse_ready),.stripe_addr(sparse_addr),
    .stripe_data(sparse_data),.done(col_done),.success(col_ok),.pattern(col_mask));
'''
# Declare muxed nets before their module connections (also works without implicit nets).
s=replace(s,'tile_io_tile_io_Pipeline_VITIS_LOOP_111_12 '+emit+'(',hardware+'\n'+'\n'.join(ports+logic)+'\ntile_io_tile_io_Pipeline_VITIS_LOOP_111_12 '+emit+'(')
(out/'tile_io.v').write_text(s)
p=Path('ssssm_memory_tile.sv')
s=p.read_text()
s=replace(s,'    wire [31:0] target_mode=', '''    wire sparse_active,sparse_valid;
    wire [8:0] sparse_addr;
    wire [255:0] sparse_data;
    logic [9:0] cleared;
    wire clear_complete=cleared[9];
    // Locally initialize all 512 addresses while the unchanged AXI path reads
    // the payload. Then accept only occupied stripes. Writes use the PE map.
    always_ff @(posedge clk) begin
        if(rst || !sparse_active)cleared<=0;
        else if(!clear_complete && load_ready)cleared<=cleared+1'b1;
    end
    wire [31:0] target_mode=''')
s=replace(s,'pe(.clk,.load_end','pe(.clk,.sparse_load(sparse_load || sparse_active),.load_end')
s=replace(s,'assign load_addr=fixed_packet[264:256];','assign load_addr=sparse_active?(clear_complete?sparse_addr:cleared[8:0]):fixed_packet[264:256];')
s=replace(s,'assign load_data=fixed_dma?', "assign load_data=sparse_active?(clear_complete?sparse_data:256'd0):fixed_dma?")
s=replace(s,'assign load_valid=fixed_dma?', 'assign load_valid=sparse_active?(!clear_complete || sparse_valid):fixed_dma?')
s=replace(s,'tile_io dma(.ap_clk', '''tile_io dma(.ssssm_load(task_desc.opcode==block_task_pkg::SSSSM),
        .sparse_active,.sparse_valid,.sparse_ready(clear_complete && load_ready),
        .sparse_addr,.sparse_data,.clear_complete,.ap_clk''')
p.write_text(s)

bench=Path("tb.sv")
text=replace(bench.read_text(),'    localparam P=', '    import "DPI-C" function int unsigned sparse_input_word(int p,int c,int r);\n    localparam P=')
mark='        task automatic prepare;'
bench.write_text(replace(text,mark,(src/'audit.svh').read_text()+'\n'+mark))
with Path('service.cpp').open('a') as service:
    service.write('''
extern "C" unsigned sparse_input_word(int p,int col,int row){
    const Tile& tile=*worker(p).op.a;
    return (tile.mask[col] & (Word(1)<<row)) ? std::bit_cast<U>(tile.v[col][row]) : 0u;
}
''')

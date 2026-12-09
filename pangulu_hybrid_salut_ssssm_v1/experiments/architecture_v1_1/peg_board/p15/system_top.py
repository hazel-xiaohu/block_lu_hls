"""Connect the Vivado-generated P15 BD and the exported four-PEG array."""
from pathlib import Path
import re
import sys

work=Path(sys.argv[1])
shell=Path(sys.argv[2])
header=(work/'peg_cluster_mem.sv').read_text().split(')(\n',1)[1].split('\n);',1)[0]
ports={}
for line in header.splitlines():
    m=re.fullmatch(r'\s*(?:input|output) (?:wire|logic)\s*((?:\[[^\]]+\])*)\s*([\w, ]+),?',line)
    if not m: raise ValueError(line)
    for n in m[2].strip(',').split(','): ports[n.strip()]=m[1]
v=['module peg4_p15;', 'localparam P=4;']
def wire(n,w=''):
    v.append(f'wire {w} {n};')
for n,w in ports.items(): wire(n,w)
shell_ports=re.findall(r'^  (input|output) (\[[^\]]+\])?\s*(\w+);',shell.read_text(),re.M)
for _,width,n in shell_ports: wire(n,width)
v.append('p15_shell system_i('+', '.join('.'+n for _,_,n in shell_ports)+');')
v.append('peg_cluster_mem #(.P(P)) core(.*);')
v.extend(['assign clk=pl_clk; assign resetn=pl_resetn; assign eligible=4\'hf;',
          "assign prefetch_enable=0; assign descriptor_valid=0; assign descriptor_beats=0; assign descriptor_addr=0;"])
# Pool channel signals have identical names on both interfaces. Declare the
# common nets once and explicitly terminate only the optional AXI sidebands.
for direction,width,n in shell_ports:
    if n.startswith('core_cfg_'):
        target=n.removeprefix('core_')
        if target in ports:
            l,r=(target,n) if direction=='output' else (n,target)
            if direction=='output' and n.endswith(('araddr','awaddr')): r+='[7:0]'
            v.append(f'assign {l}={r};')
    if n.startswith('source_col_'):
        target=n.replace('source_col_','source_')
        if target in ports:
            l,r=(target,n) if direction=='output' else (n,target)
            v.append(f'assign {l}={r};')
    if n.startswith(('source_col_','pool_','desc_dma_')) and direction=='input' and n.endswith(('cache','lock','prot','qos')):
        v.append(f"assign {n}='0;")
v.extend(['assign desc_dma_arsize=5; assign desc_dma_arburst=1;', 'wire [3:0] load,bad_header;',
          'wire [3:0][8:0] desc_gid; wire [3:0][13:0] expected_beats; wire [13:0] idx;'])
cfg='awaddr araddr wdata wstrb awvalid wvalid bready arvalid rready awready wready arready bvalid rvalid bresp rresp rdata'.split()
dma='arvalid arready araddr arlen rvalid rready rlast rresp'.split()
v.append('peg_descriptor_control control(.clk,.resetn,'+', '.join(f'.{n}(desc_cfg_{n})' for n in cfg)+',')
v.append(', '.join(f'.dma_{n}(desc_dma_{n})' for n in dma)+',')
v.append('.busy,.owner_gid,.desc_gid,.bad_header,.expected_beats,.load,.idx,.tile_ready(pe_tile_ready),.tile_done(pe_tile_done),.tile_error(pe_tile_error),.parent_tag(pe_parent_tag),.finish(pe_finish),.tile_valid(pe_tile_valid));')
names='kind rows cols target_id eps src dst dst_u column_map cmd_index op_index cmd_valid cmd_key cmd_users cmd_rows op_valid op_seq op_col op_scalar op_rows amask lmask umask source_mask target_mask u_present u_value diag successor_valid successor_gid successor_kind successor_target chain_lookahead k j js'.split()
v.append('for(genvar p=0;p<P;p++)begin: descriptors')
v.append('peg_descriptor_tables tables(.clk,.load(load[p]),.idx,.data(desc_dma_rdata),.gid(desc_gid[p]),.source_base(source_base[p]),.bad_header(bad_header[p]),.expected_beats(expected_beats[p]),')
v.append(', '.join(f'.{n}(pe_{n}[p])' for n in names)+');\nend\nendmodule')
# The generated core exports pool AXI nets directly into the PS block design.
seen=set()
def unique(line):
    if not line.startswith('wire ') or line.count(';')!=1:return True
    n=line.split()[-1]
    if n in seen:return False
    seen.add(n)
    return True
(work/'peg4_p15.sv').write_text('\n'.join(l for l in v if unique(l))+'\n')

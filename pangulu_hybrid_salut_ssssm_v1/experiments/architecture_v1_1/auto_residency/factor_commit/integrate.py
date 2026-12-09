"""Route only GETRF factor commits to the streaming CSC writer."""
from pathlib import Path

def replace_once(path, old, new):
    path = Path(path)
    text = path.read_text()
    if text.count(old) != 1:
        raise ValueError(f"{path}: expected one occurrence of {old[:50]}")
    path.write_text(text.replace(old, new))

tile = Path("ssssm_memory_tile.sv")
text = tile.read_text()
start = text.index("factor_csc_store factor_writer")
stop = text.index(".*);", start) + 4
instance = text[start:stop].replace("factor_csc_store", "factor_stream_writer")
instance = "\n".join(line for line in instance.splitlines() if
                     ".m_axi_ddr_AR" not in line and ".m_axi_ddr_RREADY" not in line)
replace_once(tile, text[start:stop], instance)

replace_once("service.cpp", "if(c.group->size()==1)c.tx.commit();", """if(c.group->size()==1){
        if(c.op.kind==0){
            Tile a=*c.op.a, l=*c.op.l, u=*c.op.u;
            Op expected=c.op;
            expected.a=&a; expected.l=&l; expected.u=&u;
            evaluate(expected);
            if(c.tx.mem[1]!=Transfer::pack(l) || c.tx.mem[2]!=Transfer::pack(u))
                throw std::runtime_error("GETRF L/U complete CSC image mismatch");
            std::printf("FACTOR_IMAGE_PASS gid=%u target=%u l_beats=%zu u_beats=%zu\\n",
                        c.gid,c.op.target_id,c.tx.mem[1].size(),c.tx.mem[2].size());
        }
        c.tx.commit();
    }""")
anchor = "        task automatic prepare;"
monitor = Path(__file__).with_name("monitor.svh").read_text()
replace_once("tb.sv", anchor, monitor+"\n"+anchor)

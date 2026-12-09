"""Apply the generic scheduler and CSC routing to the validated PEG sources."""
import os
from pathlib import Path
import shutil
import subprocess
import sys

root = Path(sys.argv[1])
source = Path(__file__).resolve().parent
verified = root / "artifacts/architecture_v1_1/gid284_full_csc44_verified"
driver = source.parent / "m9_peg8"
for name in ("peg.sv", "peg_link.sv", "cluster.sv", "ssssm_memory_control.sv",
             "ssssm_memory_tile.sv", "tile_io.hpp"):
    shutil.copyfile(verified / name, name)
for name in ("service.cpp", "tb.sv", "dag_dispatch.sv"):
    shutil.copyfile(driver / name, name)
with (source / "integration.patch").open() as patch:
    subprocess.run(["patch", "-p1", "--batch", "--fuzz=0"], stdin=patch, check=True)

# The board wrapper may load a different predecessor table while the array is held in reset.
cluster = Path("cluster.sv")
rtl = cluster.read_text()
port = "    output logic [8:0] next_gid,"
if rtl.count(port) != 1:
    raise ValueError("missing cluster scheduler ports")
cluster.write_text(rtl.replace(port, """`ifdef PEG_BOARD_RUNTIME_DAG
    input logic dag_clear,dag_write,
    input logic [8:0] dag_index,
    input logic [26:0] dag_parents,
`endif
""" + port))

# The historical comparison may still select a full slice scan.
scale_mode = os.environ.get("AUTO_SKIP_EMPTY_SCALE", "1")
if scale_mode not in ("0", "1"):
    raise ValueError("AUTO_SKIP_EMPTY_SCALE must be 0 or 1")
overlap_mode = os.environ.get("AUTO_OVERLAP_GROUPS", "1")
if overlap_mode not in ("0", "1"):
    raise ValueError("AUTO_OVERLAP_GROUPS must be 0 or 1")
peg = Path("peg.sv")
instance = "panel_step #(.P(P),.L(L)) panel_control"
rtl = peg.read_text()
if rtl.count(instance) != 1:
    raise ValueError("expected one panel controller")
peg.write_text(rtl.replace(instance, f"panel_step #(.P(P),.L(L),.SKIP_EMPTY_SCALE(1'b{scale_mode}),.OVERLAP_GROUPS(1'b{overlap_mode})) panel_control"))

# An optional profiling build sends every child of one parent through RTL.
# The ordinary numerical model supplies all preceding DAG outputs.
if len(sys.argv)==3:
    gid=int(sys.argv[2])
    if not 0 <= gid < 511:
        raise ValueError("profile GID outside DAG tag range")
    service=Path("service.cpp")
    text=service.read_text()
    start=text.index("bool choose_group(")
    end=text.index('extern "C" int m9_stage', start)
    focus = os.environ.get("AUTO_PROFILE_TILE")
    selection = f"c.gid=={gid}"
    if focus:
        index = int(focus)
        if index < 1:
            raise ValueError("tile index must be positive")
        selection += f" && c.parent_tiles=={index-1} && c.group->size()==1"
    text = text[:start]+f"bool choose_group(Context& c){{return {selection};}}\n"+text[end:]
    if focus:
        mark_commit="    if(c.group->size()==1)c.tx.commit();"
        assert text.count(mark_commit)==1
        text=text.replace(mark_commit,'''        if(c.op.kind==1){
            Tile upper=*c.op.a; Op reference=c.op; reference.a=&upper; evaluate(reference);
            if(c.tx.mem[1]!=Transfer::pack(upper))throw std::runtime_error("GESSM full CSC output mismatch");
            std::printf("GESSM_IMAGE_PASS beats=%zu\\n", c.tx.mem[1].size());
        }
'''+mark_commit)
    service.write_text(text)
    bench=Path("tb.sv")
    text=bench.read_text()
    mark="for(genvar p=0;p<P;p++)begin: driver"
    if text.count(mark)!=1:raise ValueError("missing PEG driver")
    monitor=(source/"profile_tile.svh").read_text()
    if os.environ.get("AUTO_LOAD_TIMELINE") == "1":
        probe = (source/"target_load_probe.svh").read_text()
        monitor = monitor.replace("`undef CORE", probe + "\n`undef CORE")
    if focus:
        monitor=monitor.replace("`undef CORE",(source/"gessm_stream_load/tile_probe.svh").read_text()+"\n`undef CORE")
    bench.write_text(text.replace(mark,mark+f"\n`define PROFILE_GID {gid}\n"+monitor+"\n`undef PROFILE_GID\n"))

if os.environ.get("PEG_BOARD_DDR_SOURCE") == "1":
    bench = Path("tb.sv")
    text = bench.read_text()
    a = text.index("    assign pool.req_ready=source_owner<0;")
    b = text.index("\n", text.index("    assign pool.resp_value=source_data",a))
    text = text[:a] + (source.parent/"peg_board/source_replay.svh").read_text() + text[b:]
    a = text.index("        if(pool.req_valid && pool.req_ready)begin")
    b = text.index("        if(done)begin",a)
    text = text[:a] + """        if(pool.req_valid && pool.req_ready)source_owner<=pool.req_owner;
        if(pool.resp_valid && pool.resp_ready)begin
            source_beats++;
            if(pool.resp_last)source_owner<=-1;
        end
""" + text[b:]
    bench.write_text(text)

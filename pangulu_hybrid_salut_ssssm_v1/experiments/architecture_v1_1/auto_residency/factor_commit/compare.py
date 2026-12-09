"""Check that GID 284 differs only in GETRF Store, then report the paired measurements."""
import csv
import re
import sys
from pathlib import Path

baseline, candidate = map(Path, sys.argv[1:])

def table(folder, name):
    with (folder / name).open() as source:
        return list(csv.DictReader(source))

def write(name, rows):
    with (candidate / name).open("w") as output:
        writer = csv.DictWriter(output, fieldnames=rows[0].keys())
        writer.writeheader()
        writer.writerows(rows)

tiles_before = table(baseline, "per_tile.csv")
tiles_after = table(candidate, "per_tile.csv")
parent_before, = table(baseline, "parent_timing.csv")
parent_after, = table(candidate, "parent_timing.csv")
assert len(tiles_before) == len(tiles_after) == 96
for key in ("gid", "peg", "tiles", "dispatch", "first_tile", "inter_tile_gaps"):
    assert parent_before[key] == parent_after[key], key
assert parent_after["gid"] == "284"

original_log = (baseline / "console.log").read_text()
log = (candidate / "console.log").read_text()
def invocation(text):
    return next(line for line in text.splitlines() if line.startswith("# xsim {cluster} -testplusarg"))
assert invocation(original_log)==invocation(log), "input, golden or simulation configuration changed"
for name in ("peg.sv","cluster.sv","peg_link.sv","dag_dispatch.sv","m9_parents.mem",
             "ssssm_memory_control.sv","sparse_dma/tile_io.v","sparse_dma/sparse_column_load.v"):
    assert (baseline/name).read_bytes()==(candidate/name).read_bytes(), name

def records(prefix):
    return [dict((k,int(v)) for k,v in re.findall(r"(\w+)=(\d+)", line))
            for line in log.splitlines() if line.startswith(prefix+" ")]

transfers = records("FACTOR_COMMIT")
images = records("FACTOR_IMAGE_PASS")
assert len(transfers) == 14 and len(images) == 7
assert 'M9_WORDS words=2944080 mismatches=0' in log
factor_rows, tile_rows = [], []
fixed_fields = ("seq peg kind target group_len step rows cols load run issue lanes source_wait "
                "drain divide scale group_setup other_run overhead target_r target_w source_req source_beats").split()
for prev, cur in zip(tiles_before, tiles_after):
    for field in fixed_fields:
        assert prev[field] == cur[field], (cur["seq"], field, prev[field], cur[field])
    saved = int(prev["store"])-int(cur["store"])
    assert saved == int(prev["cycles"])-int(cur["cycles"])
    if cur["opcode"] != "GETRF":
        assert saved == 0
        continue
    index = len(tile_rows)
    l, u = transfers[2*index:2*index+2]
    image = images[index]
    assert l["upper"]==0 and u["upper"]==1
    for factor, role in ((l,"L"),(u,"U")):
        assert factor["gid"] == image["gid"] == 284
        assert factor["target"] == image["target"] == int(cur["target"])
        assert factor["stripes"]==512 and factor["aw"]==factor["b"]
        assert factor["w"]==image[role.lower()+"_beats"]
        factor_rows.append(dict(seq=cur["seq"], factor=role, **factor))
    assert l["w"]+u["w"] == int(cur["target_w"])
    tile_rows.append(dict(seq=cur["seq"],target=cur["target"],baseline_store=int(prev["store"]),
                          streaming_store=int(cur["store"]),saved=saved,l_beats=l["w"],u_beats=u["w"]))

parent_saving = int(parent_before["dispatch_to_final_ack"])-int(parent_after["dispatch_to_final_ack"])
assert parent_saving == sum(tile["saved"] for tile in tile_rows)
write("factor_streams.csv", factor_rows)
write("getrf_tile_comparison.csv", tile_rows)
before = {r["opcode"]:r for r in table(baseline,"per_opcode.csv")}
after = {r["opcode"]:r for r in table(candidate,"per_opcode.csv")}
summary = []
def add(metric, old, new):
    summary.append(dict(metric=metric,baseline=int(old),streaming=int(new),saved=int(old)-int(new)))
for op, field in (("GETRF","store"),("GETRF","cycles"),("ALL","load"),("ALL","run"),("ALL","store"),
                  ("GETRF","target_w"),("ALL","target_r"),("ALL","target_w"),("ALL","source_beats")):
    add(op+"_"+field,before[op][field],after[op][field])
add("dispatch_to_final_ack",parent_before["dispatch_to_final_ack"],parent_after["dispatch_to_final_ack"])
aw_pattern = r"^M9_CLUSTER_PASS .*? aw=(\d+)"
add("AXI_AW_bursts",re.search(aw_pattern,original_log,re.M)[1],re.search(aw_pattern,log,re.M)[1])
write("comparison.csv",summary)
print("GETRF_COMMIT_AB_PASS tiles=96 factors=14 parent_saved=",parent_saving,sep="")

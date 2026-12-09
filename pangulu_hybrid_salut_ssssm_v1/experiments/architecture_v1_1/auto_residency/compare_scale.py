"""Compare one profiled parent with the full and sparse scale-slice scans."""
import csv
import re
import sys
from pathlib import Path

baseline, candidate = map(Path, sys.argv[1:])

def table(run, name):
    with (run/name).open() as f:
        return list(csv.DictReader(f))

def entries(log, prefix):
    return [dict((k, int(v)) for k, v in re.findall(r"(\w+)=(\d+)", line))
            for line in log.splitlines() if line.startswith(prefix+" ")]

logs = [(run/"console.log").read_text() for run in (baseline, candidate)]
for prefix in ("# xsim {cluster} -testplusarg", "M9_WORDS ", "M9_PREFETCH "):
    lines = [[line for line in log.splitlines() if line.startswith(prefix)] for log in logs]
    assert lines[0] == lines[1] and len(lines[0]) == 1, prefix
assert entries(logs[0], "FACTOR_IMAGE_PASS") == entries(logs[1], "FACTOR_IMAGE_PASS")
old_parent, = table(baseline, "parent_timing.csv")
new_parent, = table(candidate, "parent_timing.csv")
for key in ("gid", "peg", "tiles", "dispatch", "inter_tile_gaps"):
    assert old_parent[key] == new_parent[key], key
before = table(baseline, "per_tile.csv")
after = table(candidate, "per_tile.csv")
assert len(before) == len(after) == int(new_parent["tiles"])
scale = iter(entries(logs[1], "SCALE_CHECK"))
fixed = ("seq peg kind group_len target step rows cols issue lanes load store overhead "
         "source_wait drain divide group_setup target_r target_w source_req source_beats").split()
detail = []
for old, new in zip(before, after):
    for key in fixed:
        assert old[key] == new[key], (key, new["seq"])
    if new["opcode"] not in ("GETRF", "TSTRF"):
        assert old["run"] == new["run"]
        continue
    sc = next(scale)
    assert sc["gid"] == int(new_parent["gid"]) and sc["kind"] == int(new["kind"])
    assert int(new["scale"]) == 2*sc["sends"]
    detail.append(dict(seq=new["seq"], opcode=new["opcode"], original_scale=int(old["scale"]),
                       new_scale=int(new["scale"]), slice_sends=sc["sends"], scaled_rows=sc["rows"],
                       publish_wait=sc["publish_wait"], saved_run=int(old["run"])-int(new["run"])))
assert next(scale, None) is None
saved = int(old_parent["dispatch_to_final_ack"]) - int(new_parent["dispatch_to_final_ack"])
assert sum(row["saved_run"] for row in detail) == saved
def emit(name, rows):
    with (candidate/name).open("w") as f:
        writer = csv.DictWriter(f, fieldnames=rows[0].keys())
        writer.writeheader()
        writer.writerows(rows)

emit("scale_per_panel.csv", detail)
old_stats = {r["opcode"]:r for r in table(baseline,"per_opcode.csv")}
new_stats = {r["opcode"]:r for r in table(candidate,"per_opcode.csv")}
summary = []
def metric(name, old, new):
    summary.append(dict(metric=name, baseline=int(old), scale_skip=int(new), saved=int(old)-int(new)))
for op in ("GETRF", "TSTRF", "ALL"):
    for field in ("scale","run","other_run"):
        metric(op+"_"+field,old_stats[op][field],new_stats[op][field])
metric("parent_dispatch_to_final_ack",old_parent["dispatch_to_final_ack"],new_parent["dispatch_to_final_ack"])
emit("scale_comparison.csv", summary)
print(f"SCALE_AB_PASS parent={new_parent['gid']} panels={len(detail)} tiles={len(after)} saved_cycles={saved}")

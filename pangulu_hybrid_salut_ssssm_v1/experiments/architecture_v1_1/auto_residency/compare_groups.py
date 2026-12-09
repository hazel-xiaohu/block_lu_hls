"""Check the paired XSim profiles for enabling same-pivot column-group overlap."""
import csv
import re
import sys
from collections import Counter
from pathlib import Path

baseline, overlap = map(Path, sys.argv[1:])
def rows(run, name):
    with (run/name).open() as f:
        return list(csv.DictReader(f))

def emit(name, data):
    with (overlap/name).open("w") as f:
        w = csv.DictWriter(f, fieldnames=data[0])
        w.writeheader()
        w.writerows(data)

logs = [(p/"console.log").read_text() for p in (baseline, overlap)]
for prefix in ("# xsim {cluster} -testplusarg", "M9_WORDS ", "M9_PREFETCH ",
               "FACTOR_IMAGE_PASS ", "SCALE_CHECK "):
    old, new = ([s for s in log.splitlines() if s.startswith(prefix)] for log in logs)
    assert old == new, prefix
for log in logs:
    assert "M9_CLUSTER_PASS" in log and re.search(r"^M9_WORDS .* mismatches=0$", log, re.M)
    assert not re.search(r"^(Fatal|Error):",log,re.M)
parent0, parent1 = (rows(p,"parent_timing.csv")[0] for p in (baseline,overlap))
for key in ("gid","peg","dispatch","tiles","inter_tile_gaps"):
    assert parent0[key] == parent1[key], key
tables = [rows(p,"per_tile.csv") for p in (baseline,overlap)]
assert len(tables[0]) == len(tables[1]) == int(parent1["tiles"])

def monitors(log):
    for line in log.splitlines():
        if line.startswith("GROUP_CHECK "):
            yield {k:int(v) for k,v in re.findall(r"(\w+)=(\d+)",line)}
traces = list(map(monitors,logs))
detail = []
fixed = ("seq opcode peg kind target group_len step rows cols load store overhead issue lanes "
         "source_wait divide scale group_setup other_run target_r target_w source_req source_beats").split()
for old,new in zip(*tables):
    assert all(old[k] == new[k] for k in fixed), new["seq"]
    if new["opcode"] not in ("GETRF","TSTRF"):
        assert old["run"] == new["run"] and old["drain"] == new["drain"]
        continue
    prev,cur = (next(trace) for trace in traces)
    for record,tile in ((prev,old),(cur,new)):
        assert record["gid"] == int(parent1["gid"]) and record["kind"] == int(tile["kind"])
        assert record["inner_drain"]+record["pivot_drain"] == int(tile["drain"])
    assert prev["prep_inflight"]==0 and cur["inner_drain"]==0
    saved=int(old["run"])-int(new["run"])
    assert saved==int(old["drain"])-int(new["drain"])
    detail.append(dict(seq=int(new["seq"]),opcode=new["opcode"],old_run=int(old["run"]),
                       new_run=int(new["run"]),saved=saved,old_inner=prev["inner_drain"],
                       new_inner=cur["inner_drain"],old_pivot=prev["pivot_drain"],
                       new_pivot=cur["pivot_drain"],prep_inflight=cur["prep_inflight"],
                       prep_writeback=cur["prep_writeback"],coeff_inflight=cur["coeff_inflight"]))
assert all(next(trace,None) is None for trace in traces)
summary = []
for opcode in ("GETRF","TSTRF","ALL_PANELS"):
    c=Counter()
    for panel in detail:
        if opcode in (panel["opcode"],"ALL_PANELS"):
            c.update({k:v for k,v in panel.items() if k not in ("seq","opcode")})
    summary.append(dict(opcode=opcode,**c))
assert summary[-1]["saved"]==int(parent0["dispatch_to_final_ack"])-int(parent1["dispatch_to_final_ack"])
emit("group_comparison.csv",summary)
emit("group_per_panel.csv",detail)
print(f"GROUP_AB_PASS parent={parent1['gid']} tiles={len(tables[1])} panels={len(detail)} saved={summary[-1]['saved']}")

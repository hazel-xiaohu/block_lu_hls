"""Compare the same two mapped M9 parents under the same AXI model."""
import csv
import re
import sys
from pathlib import Path

root = Path(sys.argv[1])
results = []
for enabled in (0, 1):
    case = root / f"prefetch_{enabled}"
    with (case / "per_parent.csv").open() as f:
        jobs = {int(row["gid"]): row for row in csv.DictReader(f)}
    a, b = jobs[70], jobs[71]
    assert len(jobs)==285 and all(x["peg"]=="0" and x["rtl_tiles"]=="1" for x in (a,b))
    lines = (case / "console.log").read_text().splitlines()
    assert "M9_WORDS words=2944080 mismatches=0" in lines
    def counters(prefix):
        row, = (line for line in lines if line.startswith(prefix))
        return {k:int(v) for k,v in re.findall(r"(\w+)=(\d+)",row)}
    stage = counters("M9_PREFETCH ")
    perf = counters("M9_CLUSTER_PASS ")
    first, last = int(a["dispatch_tick"]), int(b["retire_tick"])
    results.append(dict(prefetch=enabled, gid70_dispatch=first,
                        gid70_retire=int(a["retire_tick"]), gid71_dispatch=int(b["dispatch_tick"]),
                        gid71_retire=last, pair_cycles=last-first,
                        staged_beats=stage["external_beats"], local_beats=stage["replay_beats"],
                        same_peg_compute=stage["same_peg_compute"], same_peg_issue=stage["same_peg_issue"],
                        axi_ar=perf["ar"], axi_rbeats=perf["rbeats"]))
assert results[0]["staged_beats"]==0
assert results[1]["staged_beats"]==results[1]["local_beats"] and results[1]["same_peg_issue"]>0
assert results[0]["axi_rbeats"]==results[1]["axi_rbeats"]
with (root / "comparison.csv").open("w", newline="") as f:
    writer=csv.DictWriter(f, fieldnames=results[0])
    writer.writeheader()
    writer.writerows(results)
print("M9_PAIR_PASS cycles_off=%d cycles_on=%d" % tuple(row["pair_cycles"] for row in results))

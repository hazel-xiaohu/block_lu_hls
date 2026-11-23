"""Compare empty-only, unit-diagonal bypass, and certified sparse-k experiments."""
import csv
from pathlib import Path
import sys

from gessm_empty510 import table, require


def read(run, name):
    with (run / name).open() as f:
        return list(csv.DictReader(f))


def compare(empty, unit, active):
    runs = [empty, unit, active]
    labels = ["empty_only", "unit", "unit_active"]
    for run in runs[1:]:
        require((empty / "inputs.sha256").read_bytes() == (run / "inputs.sha256").read_bytes(),
                "unpaired inputs")
    task_rows = [read(r, "gessm_tasks.csv") for r in runs]
    details = []
    for a,b,c in zip(*task_rows):
        require(all(len(z)==104 for z in task_rows) and all(a[k]==b[k]==c[k] for k in
                ("task_id","transaction","cols","empty_cols","nnz","compared_64bit_words")), "task mismatch")
        x,y,z=[int(row["new_cycles"]) for row in (a,b,c)]
        details.append(dict(task_id=a["task_id"],empty_cols=a["empty_cols"],nnz=a["nnz"],
                            empty_only_cycles=x,unit_cycles=y,unit_active_cycles=z,
                            bypass_saved=x-y,active_saved=y-z))
    require(len(details)==len({x["task_id"] for x in details})==104,"missing task")
    dense_checks=sum((int(t["cols"])-int(t["empty_cols"]))*16 for t in task_rows[0])
    active_checks=sum(int(t["nnz"]) for t in task_rows[0])
    require((dense_checks,active_checks)==(4240,1458), "wrong fixture")
    require("GESSM_CLOSURE_VERIFIED 104" in
            (active/"probe/solution1/csim/report/pb_dag_compute_probe_csim.log").read_text(),"no closure evidence")
    totals=[]
    for r,label in zip(runs,labels):
        s,=[v for v in read(r,"summary.csv") if v["case"]=="optimized"]
        g,d=int(s["gessm_total"]),int(s["issue_to_final_commit_ack"])
        prev=totals[-1] if totals else dict(gessm_cycles=g,dag_cycles=d)
        totals.append(dict(variant=label,run=str(r.resolve()),gessm_cycles=g,dag_cycles=d,
                           median=s["gessm_median"],compute_critical_path=s["compute_critical_path"],
                           k_checks=active_checks if label=="unit_active" else dense_checks,
                           incremental_gessm_saved=prev["gessm_cycles"]-g,incremental_dag_saved=prev["dag_cycles"]-d,
                           checked_edges=s["edges_checked"],checked_words=s["frozen_words"]))
    table(active/"ablation_tasks.csv",details)
    table(active/"ablation.csv",totals)
    print((active/"ablation.csv").read_text())


if __name__=="__main__":
    compare(*(Path(x) for x in sys.argv[1:]))

"""Paired NB16 numerical RTL comparison by actual RHS column patterns."""
import sys
import re
from pathlib import Path

from gessm_empty510 import frozen, require, table
from report_gessm_ablation import read


def audit_shared_update(run):
    """Count actual Verilog instances below one GESSM, not module definitions."""
    rtl = run / "probe/solution1/syn/verilog"
    prefix = "pb_dag_compute_probe_"
    def instances(parent, child):
        verilog = (rtl / (prefix + parent + ".v")).read_text()
        return len(re.findall(r"^" + re.escape(prefix + child) +
                              r"\s+\w+\s*\(", verilog, re.M))
    parent = "pb_gessm_packed_policy"
    panel = "pb_gessm4_prefetch_compute_packed"
    update = "pb_gessm4_apply_packed_direct"
    rows = [(parent, panel), (panel, update), (parent, "pb_gessm_nonunit_divide")]
    rows.extend((update, f"pb_lane{i}_mul") for i in range(4))
    counts = [dict(parent=p, child=c, instances=instances(p,c)) for p,c in rows]
    require(all(row["instances"] == 1 for row in counts), "GESSM sharing regression")
    rpt = (run / "probe/solution1/syn/report/pb_gessm_packed_policy_csynth.rpt").read_text()
    require(all(name in rpt for name in ("GESSM_SEQUENTIAL_K","GESSM_INDEXED_K")),
            "missing separate address loops")
    table(run / "gessm_shared_instances.csv", counts)


def compare(before, after):
    require((before / "inputs.sha256").read_bytes() == (after / "inputs.sha256").read_bytes(),
            "unpaired inputs")
    def version(run):
        # V2 predates variant.txt; only the frozen reference gets this fallback.
        if run.name == "gessm_v2_510.bnJWzkD3" and not (run/"variant.txt").exists():
            return 2
        with (run/"variant.txt").open() as f:
            config=dict(line.strip().split("=",1) for line in f)
        require(config["predicated_div"]=="0","nonstandard divide policy")
        return int(config["variant"])
    v0,v1=version(before),version(after)
    require((v0,v1) in ((2,3),(3,4)), "expected consecutive full-column experiments")
    if v1==4:
        audit_shared_update(after)
    old_cycles,new_cycles=f"v{v0}_cycles",f"v{v1}_cycles"
    full_metric="bypassed_k_indices" if v0==2 else "full_k_steps"
    art = Path(__file__).resolve().parents[2] / "artifacts"
    mats, tasks, _, _, ptr, _ = frozen(art / "rolling_top1024_nb16.flat.bin",
                                      art / "target_fabric/dag510.xiOhvcVF/rtl_latencies.tsv")
    gs = [t for t, task in enumerate(tasks) if task[0] == 1]
    per_task = []
    pairs = [read(d, "gessm_tasks.csv") for d in (before, after)]
    for p in pairs:
        require([int(r["task_id"]) for r in p] == gs and len(gs) == 104, "task pairing")
    for t, prev, new in zip(gs, *pairs):
        q = tasks[t]
        m = mats[q[1]]
        c = ptr[m[4]:m[4] + m[5]]
        sizes = [b-a for a,b in zip(c,c[1:])]
        full = sizes.count(q[6])
        sparse = sum(0 < n < q[6] for n in sizes)
        require(sizes.count(0) + full + sparse == q[7], "column shape")
        group = ("mixed" if full and sparse else "full_only" if full else
                 "sparse_only" if sparse else "empty_only")
        old, now = int(prev["new_cycles"]), int(new["new_cycles"])
        per_task.append(dict(task_id=t, group=group, full_cols=full, sparse_cols=sparse,
                             empty_cols=sizes.count(0), **{full_metric:full*q[6],
                             old_cycles:old, new_cycles:now}, saved=old-now))
    table(after / "paired_full_columns_tasks.csv", per_task)
    out = []
    for group in ["all"] + sorted({r["group"] for r in per_task}):
        rows = [r for r in per_task if group == "all" or r["group"] == group]
        out.append(dict(group=group, tasks=len(rows), **{
            k: sum(r[k] for r in rows) for k in
            ("full_cols", "sparse_cols", full_metric, old_cycles, new_cycles, "saved")},
            faster=sum(r["saved"] > 0 for r in rows), tied=sum(r["saved"] == 0 for r in rows),
            slower=sum(r["saved"] < 0 for r in rows)))
    table(after / "paired_full_columns.csv", out)
    for r, col in [(before,old_cycles),(after,new_cycles)]:
        opt, = [s for s in read(r,"summary.csv") if s["case"] == "optimized"]
        require(int(opt["gessm_total"]) == out[0][col], "cycle sum")
        print(r.name, "DAG issue to commit ack:", opt["issue_to_final_commit_ack"])
    print((after / "paired_full_columns.csv").read_text())


if __name__ == "__main__":
    compare(*(Path(x) for x in sys.argv[1:]))

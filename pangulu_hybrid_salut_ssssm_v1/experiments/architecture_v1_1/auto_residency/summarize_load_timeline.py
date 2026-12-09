"""Join passive GID 284 XSim probes to the archived per-tile calibration."""
import csv
import re
import sys
from pathlib import Path


def read(path):
    with path.open() as f:
        return list(csv.DictReader(f))


def write(path, rows):
    with path.open("w") as f:
        writer=csv.DictWriter(f,fieldnames=rows[0])
        writer.writeheader()
        writer.writerows(rows)


def summarize(out, calibration):
    log=(out/"console.log").read_text()
    assert "M9_WORDS words=2944080 mismatches=0" in log
    final=re.search(r"M9_CLUSTER_PASS mode=2 cycles=(\d+) .*?rbeats=(\d+) ",log)
    assert final and tuple(map(int,final.groups()))==(630424,22717)
    traces={(int(r["peg"]),int(r["seq"])):{k:int(v) for k,v in r.items()}
            for path in sorted(out.glob("target_load_[0-9]*.csv")) for r in read(path)}
    reference=read(calibration/"per_tile.csv")
    rows=[]
    for r in reference:
        v=traces.pop((int(r["peg"]),int(r["seq"])))
        for local,base in (("kind","kind"),("dispatch","start"),("target_ready_run","first_run"),
                           ("r_beats","target_r"),("target","target"),("group_len","group_len")):
            assert v[local]==int(r[base]),(local,v,r)
        ar,first,last,we,run,ready=[v[k] for k in
                ("ar_first","r_first","r_last","acc_last_write","target_ready_run","inputs_ready")]
        assert ready==max(run,v["source_last_fill"]) and ready<=int(r["done"])
        fetched=v["r_beats"]>0
        if fetched:
            assert v["dispatch"]<=ar<=first<=last==v["last_rlast"]<=run
            assert v["dispatch"]<=we<=run and v["acc_writes"]>0
        else:
            assert ar==first==last==we==-1 and v["acc_writes"]==0
        rows.append(dict(opcode=r["opcode"],**v,
                         dispatch_to_ar=ar-v["dispatch"] if fetched else "",
                         ar_to_first_r=first-ar if fetched else "",
                         first_to_last_r=last-first if fetched else "",
                         last_r_to_acc_write=we-last if fetched else "",
                         acc_write_to_inputs_ready=ready-we if fetched else "",
                         acc_write_to_target_ready=run-we if fetched else "",
                         target_ready_to_inputs_ready=ready-run,
                         load_to_run=run-v["dispatch"],dispatch_to_inputs_ready=ready-v["dispatch"]))
    assert not traces and len(rows)==96 and sum(r["r_beats"] for r in rows)==22717
    assert sum(r["r_beats"]>0 for r in rows)==69
    write(out/"target_load_timeline.csv",rows)
    totals=[]
    for name in ["GETRF","GESSM","TSTRF","SSSSM","ALL"]:
        sample=[r for r in rows if name=="ALL" or r["opcode"]==name]
        fetched=[r for r in sample if r["r_beats"]]
        phases=("dispatch_to_ar","ar_to_first_r","first_to_last_r","last_r_to_acc_write",
                "acc_write_to_target_ready","load_to_run","target_ready_to_inputs_ready")
        sums={k:sum(r[k] for r in fetched) for k in phases}
        assert sum(sums[k] for k in phases[:5])==sums["load_to_run"]
        totals.append(dict(opcode=name,tiles=len(sample),with_reads=len(fetched),
                  retained=len(sample)-len(fetched),r_beats=sum(r["r_beats"] for r in sample),
                  bursts=sum(r["ar_bursts"] for r in sample),acc_writes=sum(r["acc_writes"] for r in sample),
                  clear_writes=sum(r["clear_writes"] for r in sample),**sums))
    write(out/"target_load_by_opcode.csv",totals)


if __name__=="__main__":
    summarize(*(Path(p) for p in sys.argv[1:]))

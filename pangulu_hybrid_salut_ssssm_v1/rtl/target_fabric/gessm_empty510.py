"""Validate the subset against frozen vectors, remap ordinal -> DAG ID, audit both replays."""
import csv
import hashlib
import re
import statistics
import struct
import sys
from pathlib import Path


def require(ok, msg):
    if not ok:
        raise ValueError(msg)


def table(path, rows):
    with path.open("w", newline="") as f:
        writer = csv.DictWriter(f, fieldnames=rows[0])
        writer.writeheader()
        writer.writerows(rows)


def frozen(flat, old):
    require(hashlib.sha256(old.read_bytes()).hexdigest() ==
            "f736c9d8ab6593484a09e142d8cd330dc467eeeef6227a0b53d49f9317dadcf1", "wrong baseline timings")
    rows = [tuple(map(int,s.split())) for s in old.read_text().splitlines()]
    require([i for i,n in rows] == list(range(510)) and all(n>0 for i,n in rows), "old table")
    with flat.open("rb") as f:
        require(struct.unpack("<9I", f.read(36))[2:] == (1024,16,64,272,400,510,922), "wrong DAG")
        def vec(fmt):
            n, = struct.unpack("<Q",f.read(8))
            return list(struct.iter_unpack(fmt,f.read(n*struct.calcsize(fmt))))
        mats=vec("<10I"); tasks=vec("<10I")
        ptr=[x for x, in vec("<I")]; succ=[x for x, in vec("<I")]; cols=[x for x, in vec("<I")]
    return mats,tasks,ptr,succ,cols,[n for i,n in rows]


def merge(run, flat, old):
    mats,tasks,_,_,cols,baseline = frozen(flat,old)
    sol=run/"probe/solution1"
    rpt=(sol/"sim/report/pb_dag_compute_probe_cosim.rpt").read_text()
    require(re.search(r"\|\s*Verilog\|\s*Pass\|",rpt), "RTL cosim not PASS")
    with (run/"probe.log").open() as f:
        post=any("Starting C post checking" in line for line in f)
        require(post and any("DAG_COMPUTE_104_WORDS_PASS" in line for line in f), "RTL word check not found")
    raw=(sol/"sim/verilog/pb_dag_compute_probe.performance.result.transaction.xml").read_text()
    readings=[(int(i),int(c)) for i,c in re.findall(r"^transaction\s+(\d+):\s+(\d+)\s+(?:\d+|x)\s*$",raw,re.M)]
    require([i for i,c in readings]==list(range(104)) and all(c>0 for i,c in readings),"RTL trace")
    k=0; comparison=[]; mixed=[]
    # Same frozen record ordering and kind filter as tb_dag_compute.cpp. Also
    # verify each RHS column pointer against the original flat matrix descriptor.
    record_bytes=20+3*(2*33*4+2*4*64*8)
    with (run/"vectors.bin").open("rb") as v:
        for t,q in enumerate(tasks):
            data=v.read(record_bytes)
            require(len(data)==record_bytes and struct.unpack_from("<4I",data)==(q[0],*q[6:9]),f"vector/task {t}")
            new=baseline[t]
            if q[0]==1:
                m=mats[q[1]]; cp=cols[m[4]:m[4]+m[5]]
                require(cp==list(struct.unpack_from(f"<{len(cp)}I",data,20)),"RHS column mismatch")
                empty=sum(a==b for a,b in zip(cp,cp[1:]))
                new=readings[k][1]
                comparison.append(dict(transaction=k,task_id=t,cols=q[7],empty_cols=empty,
                                       nnz=m[2],compared_64bit_words=256,old_cycles=baseline[t],
                                       new_cycles=new,saved_cycles=baseline[t]-new))
                k+=1
            mixed.append(new)
        require(not v.read(1) and k==104 and len(mixed)-k==406, "subset mismatch")
    require(sum(r['empty_cols'] for r in comparison)==1399, "empty column count")
    table(run/"gessm_tasks.csv",comparison)
    (run/"mixed_latencies.tsv").write_text("".join(f"{i} {n}\n" for i,n in enumerate(mixed)))


def report(run,flat,old):
    _,tasks,ptr,succ,_,base=frozen(flat,old)
    new=[int(s.split()[1]) for s in (run/"mixed_latencies.tsv").read_text().splitlines()]
    require(len(new)==510 and all(new[i]==base[i] for i,q in enumerate(tasks) if q[0]!=1),"non-GESSM latency drift")
    out=[]
    for label,lat in [('baseline',base),('optimized',new)]:
        log=(run/f"{label}.log").read_text()
        def rec(tag):
            line,=[s for s in log.splitlines() if s.startswith(tag+" ")]
            return {k:int(v) for k,v in re.findall(r"(\w+)=(\d+)",line)}
        require("DAG_COMPUTE_TIMING rtl_per_task_local_ram" in log,"no calibration")
        passed=rec("DAG510_PASS"); vis=rec("DAG_VISIBLE")
        require((passed["issued"],passed["completed"],passed["banks"],passed["control"])==(510,510,4,0)
                and (vis["checked"],vis["stale"],vis["frozen_words"])==(684,0,18120),"golden / run incomplete")
        g=[lat[t] for t,q in enumerate(tasks) if q[0]==1]
        with (run/f"tasks_{label}.csv").open() as f: ev=list(csv.DictReader(f))
        ts={k:{int(e["task"]):int(e["cycle"]) for e in ev if e["event"]==k} for k in ("issue","retire")}
        require(len(ev)==1020 and all(set(m)==set(range(510)) for m in ts.values()),"incomplete event trace")
        require(all((int(e["worker"])>=4)==(tasks[int(e["task"])][0]==3) for e in ev),"worker mapping mismatch")
        require(all(ts["retire"][t]>ts["issue"][t] and all(ts["retire"][t]<ts["issue"][s]
                    for s in succ[ptr[t]:ptr[t+1]]) for t in range(510)), "early release")
        d=[0]*510
        for i in range(510):
            d[i]+=lat[i]
            for s in succ[ptr[i]:ptr[i+1]]:d[s]=max(d[i],d[s])
        out.append(dict(case=label,gessm_tasks=len(g),gessm_total=sum(g),gessm_median=statistics.median(g),
                        gessm_min=min(g),gessm_max=max(g),all_compute=sum(lat),compute_critical_path=max(d),
                        issue_to_final_commit_ack=max(ts["retire"].values())-min(ts["issue"].values()),
                        scheduler_cycles=passed["cycles"],edges_checked=len(succ),**vis))
    require(out[0]["issue_to_final_commit_ack"]==464638 and out[0]["gessm_total"]==562312,"baseline drift")
    table(run/"summary.csv",out)
    print((run/"summary.csv").read_text())


if __name__=="__main__":
    mode,run,flat,old=sys.argv[1:]
    {"merge":merge,"report":report}[mode](Path(run),Path(flat),Path(old))

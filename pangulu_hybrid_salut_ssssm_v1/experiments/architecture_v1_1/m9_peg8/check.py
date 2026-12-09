"""Audit the parent ownership trace against the actual M9 CSR graph."""
import csv
import sys
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[2]/'block_task_v1/csc_io'))
from m9_tiles import read_image
_,job,_,_,_,sp,si=read_image(Path(sys.argv[1]),with_dag=True)
parents=[set() for _ in job]
for gid in range(len(job)):
    for s in si[sp[gid]:sp[gid+1]]: parents[s].add(gid)
started={}; finished={}; owners={}; peak=0
with open(sys.argv[2]) as f:
    for row in csv.DictReader(f):
        gid,pe,cycle=map(int,(row['gid'],row['peg'],row['cycle']))
        assert 0<=gid<len(job) and 0<=pe<8
        if row['event']=='dispatch':
            assert gid not in started and pe not in owners
            assert all(g in finished and finished[g]<cycle for g in parents[gid]),gid
            owners[pe]=gid;started[gid]=(pe,cycle)
            peak=max(peak,len(owners))
        else:
            assert row['event']=='retire' and owners.pop(pe)==gid and gid not in finished
            assert started[gid][0]==pe and started[gid][1]<=cycle
            finished[gid]=cycle
assert not owners and len(started)==len(finished)==285 and sum(map(len,parents))==590
print(f'M9_OWNERSHIP jobs={len(finished)} edges={len(si)} peak={peak} PASS')

# DPI printf goes to the XSim console. The kernel log also contains the SV PASS.
import re
log=Path(sys.argv[2]).with_name('console.log').read_text().splitlines()
def fields(line):
    return {k:v for k,v in re.findall(r'(\w+)=([\d,]+)',line)}
cluster=[fields(l) for l in log if l.startswith('M9_CLUSTER_PASS ')]
assert len(cluster)==1
mode=int(cluster[0]['mode'])
assert int(cluster[0]['peak'])==peak
assert 'M9_WORDS words=2944080 mismatches=0' in log
counts={}
for l in log:
    if l.startswith('M9_PARENT '):
        v=fields(l);g=int(v['gid']);p=int(v['peg'])
        assert g not in counts and p==started[g][0]
        counts[g]=(int(v['tiles']),int(v['rtl']))
assert len(counts)==len(job)
assert all(0<=r<=n for n,r in counts.values())
if mode==2: assert all(n==r for n,r in counts.values())
if mode==3: assert all(counts[g][0]==counts[g][1]>0 for g in (15,26,159,284))
workers=[fields(l) for l in log if l.startswith('M9_WORKER ')]
assert len(workers)==8 and {int(v['peg']) for v in workers}==set(range(8))
out=Path(sys.argv[2]).parent
with (out/'per_parent.csv').open('w',newline='') as f:
    w=csv.writer(f);w.writerow(('gid','opcode','peg','dispatch_tick','retire_tick','tiles','rtl_tiles'))
    for g,q in enumerate(job): w.writerow((g,('GETRF','GESSM','TSTRF','SSSSM')[q[0]],*started[g],finished[g],*counts[g]))
with (out/'per_peg.csv').open('w',newline='') as f:
    w=csv.writer(f);w.writerow(('peg','parent_tasks','tiles','rtl_tiles','getrf','gessm','tstrf','ssssm','rtl_getrf','rtl_gessm','rtl_tstrf','rtl_ssssm'))
    for v in workers:
        pe=int(v['peg']); sub=list(map(int,v['tiles'].split(',')));rtl=list(map(int,v['rtl'].split(',')))
        owned=[g for g in started if started[g][0]==pe]
        assert owned and sum(sub)==sum(counts[g][0] for g in owned) and sum(rtl)==sum(counts[g][1] for g in owned)
        if mode in (1,2,3): assert sum(rtl)>0
        w.writerow((pe,len(owned),sum(sub),sum(rtl),*sub,*rtl))
print('M9_TILES total=%d rtl=%d mode=%d'%(sum(n for n,_ in counts.values()),sum(r for _,r in counts.values()),mode))

if mode==4:
    assert started[70][0]==started[71][0]==0 and counts[70][1]==counts[71][1]==1
    assert sum(r for _,r in counts.values())==2

# Audit the earliest observed prefetched data against retirement of every
# predecessor, even when a busy PEG holds the previous parent at that time.
trace = out/'prefetch_trace.csv'
if trace.exists():
    prefetched = {}
    promoted = set()
    with trace.open() as f:
        for row in csv.DictReader(f):
            event = row['event'].strip()
            gid, pe, tick, beats = (int(row[k]) for k in ('next_gid','peg','tick','beats'))
            assert started[gid][0] == pe
            assert all(finished[p] < tick for p in parents[gid])
            if event == 'promote':
                assert gid not in promoted and int(row['busy'])==0
                assert tick < started[gid][1]+1
                if beats:
                    assert prefetched[gid] == ('last_R' if beats>1 else 'first_R')
                promoted.add(gid)
            elif event in ('first_R','last_R'):
                assert gid not in promoted and tick < started[gid][1]
                if event=='first_R':
                    assert gid not in prefetched
                else:
                    assert prefetched[gid]=='first_R'
                prefetched[gid]=event
            else:
                raise ValueError(event)
    assert set(prefetched)<=promoted
    print(f'M9_RESERVATIONS reserved={len(promoted)} fetched={len(prefetched)} dependency_audit=PASS')

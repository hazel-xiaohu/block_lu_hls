"""Build the existing three-predecessor hardware ROM from the supplied flat image."""
from pathlib import Path
from graphlib import TopologicalSorter
import sys
sys.path.insert(0,str(Path(__file__).resolve().parents[2]/'block_task_v1/csc_io'))
from m9_tiles import read_image

_,jobs,_,_,_,sp,si=read_image(Path(sys.argv[1]),with_dag=True)
n=len(jobs)
if not 1<=n<=511 or len(sp)!=n+1 or sp[0]!=0 or sp[-1]!=len(si) or any(sp[1:]<sp[:-1]):
    raise ValueError("DAG size / successor pointers")
parents={g:[] for g in range(n)}
for g in range(n):
    for child in si[sp[g]:sp[g+1]]:parents[int(child)].append(g)
order=TopologicalSorter(parents).static_order()
anc={};access={}
for g in order:
    kind,a,l,u,_,degree,*_=map(int,jobs[g])
    pred=parents[g]
    if len(set(pred))!=len(pred) or len(pred)!=degree or degree>3:raise ValueError(("predecessors",g))
    anc[g]=set(pred).union(*(anc[i] for i in pred))
    reads=({a},{a,l},{a,u},{a,l,u})[kind]
    writes=({l,u},{a},{a},{a})[kind]
    for old,(r,w) in access.items():
        if (writes&(r|w) or reads&w) and old not in anc[g]:
            raise ValueError(("unordered matrix access",old,g))
    access[g]=(reads,writes)
with open("m9_parents.mem","w") as f:
    for g in range(n):
        tags=parents[g]+[511]*(3-len(parents[g]))
        print(f'{sum(t<<(9*i) for i,t in enumerate(tags)):07x}',file=f)


if len(sys.argv)==3:
    import csv
    active={};finished={};started=set()
    with open(sys.argv[2]) as f:
        for event in csv.DictReader(f):
            g,p,t=(int(event[k]) for k in ('gid','peg','cycle'))
            if event['event']=='dispatch':
                assert g in parents and g not in started and p not in active
                assert all(d in finished and finished[d]<t for d in parents[g])
                started.add(g);active[p]=g
            else:
                assert event['event']=='retire' and active.pop(p)==g and g not in finished
                finished[g]=t
    assert not active and len(finished)==n
    print(f'DAG_TRACE_PASS parents={n} edges={len(si)}')

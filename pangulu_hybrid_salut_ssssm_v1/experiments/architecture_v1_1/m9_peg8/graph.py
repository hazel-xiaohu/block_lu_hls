"""Validate the actual M9 dependencies and emit the synthesis-time parent ROM."""
import sys
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[2]/'block_task_v1/csc_io'))
from m9_tiles import read_image
_,jobs,_,_,_,sp,si=read_image(Path(sys.argv[1]),with_dag=True)
assert len(jobs)==285 and len(si)==590
parents=[[] for _ in jobs]
for g in range(len(jobs)):
    for s in si[sp[g]:sp[g+1]]:
        assert g<s
        parents[s].append(g)
anc=[];access=[]
for g,(kind,a,l,u,_,degree,*_) in enumerate(jobs):
    incoming=parents[g]
    assert len(set(incoming))==len(incoming)==degree<=3
    anc.append(set(incoming).union(*(anc[p] for p in incoming)))
    reads=({a},{a,l},{a,u},{a,l,u})[kind]
    writes=({l,u},{a},{a},{a})[kind]
    for old,(r,w) in enumerate(access):
        if writes&(r|w) or reads&w: assert old in anc[g],(g,old)
    access.append((reads,writes))

# In the reachability graph a matching links adjacent members of disjoint
# dependency chains. The minimum chain cover gives the exact DAG width.
child_of = {}
def extend_chain(child, visited):
    for predecessor in sorted(anc[child]):
        if predecessor in visited:
            continue
        visited.add(predecessor)
        if predecessor not in child_of or extend_chain(child_of[predecessor], visited):
            child_of[predecessor] = child
            return True
    return False

for gid in range(len(jobs)):
    extend_chain(gid, set())
print(f'M9_DAG parents={len(jobs)} edges={len(si)} width={len(jobs)-len(child_of)} unordered_matrix_hazards=0')

with open('m9_parents.mem','w') as f:
    for p in parents:
        tags=p+[511]*(3-len(p))
        print(f'{sum(t<<(9*i) for i,t in enumerate(tags)):07x}',file=f)

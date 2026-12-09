"""Independent FP64 product check of packed FP32 factors against the numerical input pool."""
import argparse
import csv
import struct
import numpy as np
from scipy.sparse import bmat, csc_matrix
from scipy.sparse.linalg import norm

p=argparse.ArgumentParser(description=__doc__)
p.add_argument("flat"); p.add_argument("lanes"); p.add_argument("--tolerance",type=float,default=1e-3)
p.add_argument("--map",help="active block coordinates from the matching pack")
a=p.parse_args()
with open(a.flat,"rb") as f:
    magic,version,n,nb,nbk,_,nm,nt,ne=struct.unpack("<9I",f.read(36))
    assert (magic,version)==(0x50424641,2)
    def vec(dtype):
        count,=struct.unpack("<Q",f.read(8))
        z=np.fromfile(f,dtype,count=count)
        if z.size!=count: raise ValueError("truncated vector")
        return z
    def rec(count):
        size,=struct.unpack("<Q",f.read(8)); assert size==count
        return np.fromfile(f,"<u4",count=10*size).reshape(-1,10).astype("int64")
    m=rec(nm); tasks=rec(nt);vec("<u4");vec("<u4")
    ptr=vec("<u4"); pack=vec("<u4"); orig=np.stack([vec("<u8") for _ in range(4)])
    assert not f.read(1)
y=np.fromfile(a.lanes,"<u8").reshape(orig.shape)
def mat(index,h,w,lanes):
    _,_,_,_,po,_,ko,_,offset,_=m[index]
    pt=ptr[po:po+w+1].astype("int64")
    lengths=np.diff(pt); col=np.repeat(np.arange(w),lengths)
    pos=np.arange(len(col))-pt[col]
    words=lanes[pos%4,offset+pack[ko+col]+pos//4]
    row=(words & 0xffffffff).astype("int32")
    if np.any(row>=h): raise ValueError("active row beyond logical dimensions")
    value=(words>>32).astype("<u4").view("<f4").astype("float64")
    return csc_matrix((value,row,pt),(h,w))
g=[t for t in tasks if t[0]==0]; assert len(g)==nbk
A=[[None]*nbk for _ in g]; L=[[None]*nbk for _ in g]; U=[[None]*nbk for _ in g]
for i,t in enumerate(g):
    h=t[6]; A[i][i]=mat(t[1],h,h,orig)
    L[i][i]=mat(t[2],h,h,y); U[i][i]=mat(t[3],h,h,y)
if a.map:
    with open(a.map) as file: mapping=list(csv.DictReader(file))
    assert len(mapping)==nm-2*nbk
    seen=set()
    for rec in mapping:
        k,i,j=(int(rec[s]) for s in ("id","bi","bj"))
        assert (i,j) not in seen and k==len(seen); seen.add((i,j))
        if i==j:
            assert g[i][1]==k
            continue
        h,w=min(nb,n-i*nb),min(nb,n-j*nb)
        A[i][j]=mat(k,h,w,orig)
        (L if i>j else U)[i][j]=mat(k,h,w,y)
elif nbk==2:
    for kind,i,j,D in [(1,0,1,U),(2,1,0,L)]:
        t,=[q for q in tasks if q[0]==kind]
        A[i][j]=mat(t[1],t[6],t[7],orig);D[i][j]=mat(t[1],t[6],t[7],y)
elif nbk!=1: raise ValueError("need --map for multi-block residual")
A,L,U=[bmat(d,format="csc") for d in (A,L,U)]
assert A.shape==L.shape==U.shape==(n,n)
bad=sum(np.count_nonzero(~np.isfinite(d.data)) for d in (L,U))
err=L@U-A; den=norm(A); rel=norm(err)/den if den and not bad else float("nan")
print(f"PB_PILOT_RESIDUAL status={'PASS' if rel<=a.tolerance else 'FAIL'} nonfinite_factors={bad} relative_frobenius={rel:.9g} max_abs={abs(err).max():.9g} tolerance={a.tolerance:g} reference=normalized_reordered_A")
raise SystemExit(int(not rel<=a.tolerance))

"""Independent FP32-exact CSC vectors for normal dispatch with two PEGs."""
from pathlib import Path
import struct
import sys
out=Path(sys.argv[1]);out.mkdir(exist_ok=True,parents=True)
desc=[];jobs=[];ptr=[];pk=[];lanes=[[] for _ in range(4)];gold=[[] for _ in range(4)]
def matrix(h,w,cols,expect):
    p=[0];q=[0];base=len(lanes[0]);id=len(desc)
    for c,entries in enumerate(cols):
        p.append(p[-1]+len(entries));n=(len(entries)+3)//4;q.append(q[-1]+n)
        for i in range(4*n):
            word=ref=0
            if i<len(entries):
                row,val=entries[i]
                word=row|(int.from_bytes(struct.pack('<f',val),'little')<<32)
                ref=row|(int.from_bytes(struct.pack('<f',expect(c,row,val)),'little')<<32)
            lanes[i%4].append(word);gold[i%4].append(ref)
    desc.append([h,w,p[-1],0,len(ptr),0,len(pk),0,base,0]);ptr.extend(p);pk.extend(q)
    return id
ident=lambda c,r,v:v
# Distinct parents can run in parallel. A second writer of target 0 waits for GID 0.
for g,(n,full) in enumerate([(1,True),(3,False),(6,True),(2,False),(4,False)]):
    c=g+2;r=g+3
    ac=[[(i,8.) for i in range(64)] if full else ([(r,8.)] if j==c else []) for j in range(64)]
    first=g==0
    a=matrix(64,64,ac,lambda j,i,v:v-(n+int(first)) if (j,i)==(c,r) else v)
    l=matrix(64,64*n,[[(r,1.)] if k%64==5 else [] for k in range(64*n)],ident)
    u=matrix(64*n,64,[[(k*64+5,1.) for k in range(n)] if j==c else [] for j in range(64)],ident)
    jobs.append([3,a,l,u,0,0,64,64,64*n,0])
jobs.append(jobs[0].copy());jobs[-1][5]=1
def write(f,fmt,data):f.write(struct.pack('<'+fmt*len(data),*data))
with (out/'pb_flat.bin').open('wb') as f:
    write(f,'I',[1346520641,2,0,0,0,0,len(desc),len(jobs),1])
    for v,width in [(desc,10),(jobs,10),([0]+[1]*len(jobs),1),([len(jobs)-1],1),(ptr,1),(pk,1)]:
        write(f,'Q',[len(v)]);write(f,'I',v if width==1 else [x for row in v for x in row])
    for v in lanes:write(f,'Q',[len(v)]);write(f,'Q',v)
with (out/'pb_gold.bin').open('wb') as f:
    for v in gold:write(f,'Q',v)


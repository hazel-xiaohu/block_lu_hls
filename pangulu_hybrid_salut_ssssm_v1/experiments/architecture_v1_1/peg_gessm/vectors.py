from pathlib import Path
from struct import pack, unpack
from plan_gessm import schedule

def hexfile(name):
    return [int(s,16) for s in Path(name).read_text().splitlines()]

def emit(name, rows):
    Path(name).write_text(''.join(' '.join(f'{v:x}' for v in row)+'\n' for row in rows))

def value(stripes,r,c):
    return (stripes[r//8*64+c]>>(32*(r%8))) & 0xffffffff

def csc(stripes,masks):
    ptr=[0]; records=[]
    for c,mask in enumerate(masks):
        for r in range(64):
            if mask>>r & 1:
                records.append((value(stripes,r,c)<<32)|r)
        ptr.append(len(records))
    def pack(a,n,w):
        return [sum(v<<(w*t) for t,v in enumerate(a[i:i+n])) for i in range(0,len(a),n)]
    return pack(ptr,8,32)+pack(records,4,64),len(records)

def fixture(gid,rows,cols,a,l,pa,pl,gold):
    physical,commands,ops=schedule(pa,pl,rows,cols)
    emit(f'{gid}.map',((slot,) for slot in physical))
    emit(f'{gid}.plan',commands)
    for p,lst in enumerate(ops): emit(f'{gid}.op{p}',lst)
    emit(f'{gid}.left',((0,r,k,value(l,r,k)) for k in range(rows)
                         for r in range(rows) if pl[k]>>r & 1))
    before,nnz=csc(a,pa);after,_=csc(gold,pa)
    for suffix,buf in [('input',before),('output',after),('ref',gold),('fills',[])]:
        emit(f'io_{1000+gid}.{suffix}',((v,) for v in buf))
    # Deliberately assert the SSSSM identity hint on solves; the opcode must suppress it.
    Path(f'{gid}.identity').write_text('1\n')
    return f'{1000+gid} {gid} 2 {len(before)} {len(after)} 0 {nnz} 0 0\n'

solves=[]
for idx,rows,cols in [(1,13,5),(4,64,5),(7,64,64)]:
    a,l,pa,pl,gold=(hexfile(f'{idx}.{ext}') for ext in ('a','l','pa','pl','ga'))
    solves.append(fixture(100+idx,rows,cols,a,l,pa,pl,gold))

# One PE skips a shared source while another consumes it; row 1 is normalized
# even though L(:,1) has no subdiagonal entries. Exercise a missing diagonal as well.
for gid in (109,110):
    a=[0]*512;l=[0]*512;gold=[0]*512;pa=[0]*64;pl=[0]*64
    pa[:2]=[3,3];pl[:2]=[3,2 if gid==109 else 0]
    l[0]=(0x3f800000<<32)|0x3f800000
    l[1]=0x40000000<<32
    a[0]=(0x40800000<<32)|0x40000000
    a[1]=0x40c00000<<32
    gold[0]=(0x3f800000<<32)|0x40000000
    gold[1]=0x40400000<<32
    solves.append(fixture(gid,2,2,a,l,pa,pl,gold))

# Four RHS columns with an intermediate structurally absent row:
# W[1,j] = -2*W[0,j], W[2,j] = -4*W[1,j]. Only rows 0 and 2 are stored.
def fp32(x):
    return unpack('<I',pack('<f',x))[0]
a=[0]*512;l=[0]*512;gold=[0]*512;pa=[0]*64;pl=[0]*64
for j in range(4):
    pa[j]=5
    a[j]=fp32(j+1)
    gold[j]=fp32(j+1) | (fp32(8*(j+1))<<64)
pl[:3]=[3,6,4]
l[0]=fp32(1) | (fp32(2)<<32)
l[1]=(fp32(1)<<32) | (fp32(4)<<64)
l[2]=fp32(1)<<64
solves.append(fixture(111,3,4,a,l,pa,pl,gold))

p=Path('io_cases.txt')
original=p.read_text().splitlines(keepends=True)
p.write_text(''.join(original[:1]+solves+original[1:]))

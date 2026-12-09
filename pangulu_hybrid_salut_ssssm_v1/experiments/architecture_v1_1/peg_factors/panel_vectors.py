"""Build physical CSC images and logical-column mappings from frozen factor fixtures."""
from pathlib import Path
from vectors import csc,emit,hexfile
cases=[]
for idx in (0,2,3,5,6,8):
    gid=100+idx
    aid=2000+gid
    is_getrf=idx%3==0
    a,pa,pl,pu=[hexfile(f'{idx}.{s}') for s in ('a','pa','pl','pu')]
    mats=['gl','gu'] if is_getrf else ['ga']
    before,nnz=csc(a,pa)
    after=[]
    lens=[]
    for name,mask in zip(mats,(pl,pu) if is_getrf else (pa,)):
        packed,_=csc(hexfile(f'{idx}.{name}'),mask)
        lens.append(len(packed));after+=packed
    Path(f'{gid}.lengths').write_text(' '.join(map(str,lens))+'\n')
    for ext,words in [('input',before),('output',after),('ref',hexfile(f'{idx}.{mats[0]}')),('fills',[])]:
        emit(f'io_{aid}.{ext}',((v,) for v in words))
    # A nontrivial bijection exercises cross-owner forwarding and logical commit order.
    emit(f'{gid}.map',((((1 if gid==105 else 5)*j+3)%64,) for j in range(64)))
    for ext in ['left','plan','op0','op1','op2','op3']: Path(f'{gid}.{ext}').write_text('')
    Path(f'{gid}.identity').write_text('1\n')
    cases.append(f'{aid} {gid} 2 {len(before)} {len(after)} 0 {nnz} 0 0\n')
p=Path('io_cases.txt')
prev=p.read_text().splitlines(keepends=True)
p.write_text(''.join(prev[:1]+cases+prev[1:]))
# Verify failure recovery with a TSTRF and the last frozen SSSSM case.
Path('fault_cases.txt').write_text(cases[0]+cases[1]+prev[-1])

Path("tstrf_cases.txt").write_text("".join(c for c in cases if int(c.split()[1]) in (102,105,108))+prev[-1])
Path("fixed_faults.txt").write_text(cases[-1]+cases[1]+prev[-1])
edge=[]
# Full occupancy followed by a structurally empty task in the same workspace.
# U=I. The full block includes explicitly stored zero values.
for gid,full in ((113,True),(112,False)):
    aid=2000+gid
    idx=gid-100
    mask=[(1<<64)-1 if full else 0]*64
    data=[sum((0x40000000 if full and (s+b)%3 else 0)<<(32*b) for b in range(8)) for s in range(512)]
    diag=[(1<<c) for c in range(64)]
    upper=[0]*512
    for c in range(64): upper[(c//8)*64+c]=0x3f800000<<(32*(c%8))
    image,nnz=csc(data,mask)
    for suffix,words in [('pa',mask),('pu',diag),('pl',diag),('u',upper)]:
        emit(f'{idx}.{suffix}',((v,) for v in words))
    for suffix,words in [('input',image),('output',image),('ref',data),('fills',[])]:
        emit(f'io_{aid}.{suffix}',((v,) for v in words))
    for suffix in ['map','identity','left','plan','op0','op1','op2','op3']:
        Path(f'{gid}.{suffix}').write_bytes(Path(f'108.{suffix}').read_bytes())
    edge.append(f'{aid} {gid} 2 {len(image)} {len(image)} 0 {nnz} 0 0\n')
Path('edge_cases.txt').write_text(''.join(edge)+prev[-1])

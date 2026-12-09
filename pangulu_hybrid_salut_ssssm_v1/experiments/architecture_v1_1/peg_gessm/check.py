"""Cross-check the solve measurements and each original SSSSM tile."""
from pathlib import Path
import csv
import sys

base,work,out=map(Path,sys.argv[1:])
out.mkdir(exist_ok=True,parents=True)
with (base/'reports/per_tile.csv').open() as f:
    reference=list(csv.DictReader(f))

def fields(line):
    return dict(token.split('=') for token in line.split()[1:])

def events(lines,name):
    return [list(map(int,l.split()[1].split(','))) for l in lines if l.startswith(name+' ')]

def write(name, rows):
    with (out/name).open('w',newline='') as f:
        w=csv.DictWriter(f,fieldnames=rows[0])
        w.writeheader()
        w.writerows(rows)

solves=[];regression=[]
for mode in ('copy','inplace'):
    lines=(work/f'{mode}.log').read_text().splitlines()
    assert 'MEMORY_INTEGRATION_XSIM PASS' in lines and 'GESSM_ERROR gid=110 status=4 ack=0 writes=0 PASS' in lines
    results=events(lines,'MEM_RESULT')
    expected={int(r['tile']):r for r in reference if r['mode']==mode}
    old=[r for r in results if r[0] in expected]
    assert len(old)==len({r[0] for r in old})==len(expected)==46
    for gid,_,_,_,ar,rb,load,aw,wb,commit,_,wall in old:
        assert (ar,rb,load,aw,wb,commit,wall)==tuple(int(expected[gid][k]) for k in
                ('ar','rbeats','load','aw','wbeats','commit','dispatch_ack'))
    regression.append(dict(mode=mode,tiles=len(old),dispatch_ack=sum(r[-1] for r in old)))
    steps=[fields(l) for l in lines if l.startswith('GESSM_RESULT ')]
    assert [int(s['gid']) for s in steps]==[101,104,107,109,111]
    for step in steps:
        gid=int(step['gid'])
        req=next(r for r in events(lines,'PEG_TILE') if r[0]==gid)
        total=next(r for r in results if r[0]==gid)
        engines=[r for r in events(lines,'PEG_PE') if r[0]==gid]
        assert len(engines)==4 and int(step['cycles'])==total[-1]
        assert int(step['pe_mask'],16)==sum(1<<r[2] for r in engines if r[-1])
        if gid in (101,104):
            assert int(step['divisions'])>0 and int(step['pe_mask'],16)==15
        if gid==111: assert int(step['peak_issue_pes'])==4 and req[2]==3
        if gid==109: assert int(step['skipped'])>0
        solves.append(dict(mode=mode,gid=gid,dispatch_ack=total[-1],load=total[6],compute=req[5],
                           commit=total[9],requests=req[2],source_beats=req[3],updates=sum(r[-1] for r in engines),
                           divisions=step['divisions'],skipped=step['skipped'],issuing_pes=step['pe_mask'],
                           peak_simultaneous_pes=step['peak_issue_pes'],checked_fp32=4096))
write('gessm.csv',solves)
write('ssssm_regression.csv',regression)

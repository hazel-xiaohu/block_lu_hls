"""Verify a single-parent RTL measurement and emit a reproducible cycle breakdown."""
import argparse
import csv
import re
from collections import Counter
from pathlib import Path

parser=argparse.ArgumentParser()
parser.add_argument('run',type=Path)
parser.add_argument('gid',type=int)
args=parser.parse_args()
d=args.run
opnames=('GETRF','GESSM','TSTRF','SSSSM')
def read(path):
    with path.open() as f:return list(csv.DictReader(f))
def write(name,rows):
    with (d/name).open('w') as f:
        writer=csv.DictWriter(f,fieldnames=list(rows[0]))
        writer.writeheader();writer.writerows(rows)
log=(d/'console.log').read_text()
assert re.search(r'^M9_WORDS words=\d+ mismatches=0$',log,re.M)
assert 'M9_CLUSTER_PASS' in log and 'DAG_TRACE_PASS' in (d/'dag_audit.log').read_text()
parents=[e for e in read(d/'parents.csv') if int(e['gid'])==args.gid]
start,end=(int(e['cycle']) for e in parents)
assert [e['event'] for e in parents]==['dispatch','retire']
tiles=[]
for path in sorted(d.glob('tile_profile_*.csv')):
    tiles.extend({k:int(v) for k,v in row.items()} for row in read(path))
tiles.sort(key=lambda t:t['start'])
summaries={name:Counter() for name in opnames}
keys='tiles cycles load run store overhead issue lanes source_wait drain divide scale group_setup other_run target_r target_w source_req source_beats'.split()
entries=re.findall(r'^M9_PARENT gid=(\d+) peg=(\d+) tiles=(\d+) rtl=(\d+)$',log,re.M)
assert sum(int(e[3]) for e in entries)==len(tiles)
parent=next(e for e in entries if int(e[0])==args.gid)
assert len(tiles)==int(parent[2])==int(parent[3]) and tiles
for i,t in enumerate(tiles):
    assert t['seq']==i+1 and t['peg']==int(parent[1])
    t['cycles']=t['done']-t['start']+1
    t['load']=t['first_run']-t['start']
    if t['step'] in (1,2,3):
        assert t['first_store']==t['ack']==-1 and t['target_w']==0
        t['store']=0
    else:
        assert t['first_run']<=t['first_store']<=t['ack']<=t['done']
        t['store']=t['ack']-t['first_store']
    if t['step'] in (2,3,4):assert t['target_r']==0
    assert t['load']>=0 and sum(t[k] for k in ('issue','source_wait','drain','divide','scale','group_setup','other_run'))==t['run']
    assert (1 if t['issue'] else 0)<=t['lanes']<=16*t['issue']
    t['overhead']=t['cycles']-sum(t[k] for k in ('load','run','store'))
    assert t['overhead']>=0 and (i==0 or tiles[i-1]['done']<t['start'])
    name=opnames[t['kind']];t['opcode']=name
    counter=summaries[name];counter.update({k:t[k] for k in keys if k!='tiles'})
    counter['tiles']+=1
total=sum(summaries.values(),Counter())
bus=re.search(r'^M9_CLUSTER_PASS .*rbeats=(\d+) .*wbeats=(\d+) source_beats=(\d+)$',log,re.M)
assert tuple(map(int,bus.groups()))==tuple(total[k] for k in ['target_r','target_w','source_beats'])
assert tiles[0]['start']>=start and end>=tiles[-1]['ack']>=start
states=[dict((k,int(v)) for k,v in re.findall(r'(\w+)=(\d+)',line)) for line in log.splitlines() if line.startswith('AUTO_TILE ')]
updates=[t for t in tiles if t['opcode']=='SSSSM']
assert len(states)==len(updates)
groups=[]
for state,t in zip(states,updates):
    assert state['gid']==args.gid and state['target']==t['target'] and state['step']==t['step']
    if t['step'] in (0,1):
        groups.append(dict(target=t['target'],first_seq=t['seq'],last_seq=t['seq'],length=t['group_len'],full=state['full'],steps=0,acks=0,
                           cycles=0,load=0,run=0,store=0,issue=0,source_wait=0,lanes=0,target_r=0,target_w=0,source_req=0,source_beats=0))
    g=groups[-1]
    assert g['target']==t['target'] and g['full']==state['full']
    if g['steps']:assert t['seq']==g['last_seq']+1
    g['last_seq']=t['seq'];g['steps']+=1;g['acks']+=state['ack']
    for key in ('cycles','load','run','store','issue','source_wait','lanes','target_r','target_w','source_req','source_beats'):
        g[key]+=t[key]
assert all(g['steps']==g['length'] and g['acks']==1 for g in groups)
if groups:write('ssssm_groups.csv',groups)
write('per_tile.csv',tiles)
write('per_opcode.csv',[dict(opcode=op,**{k:cnt[k] for k in keys}) for op,cnt in [*summaries.items(),('ALL',total)]])
write('parent_timing.csv',[dict(gid=args.gid,peg=parent[1],tiles=len(tiles),dispatch=start,first_tile=tiles[0]['start'],
    final_ack=tiles[-1]['ack'],retire=end,dispatch_to_final_ack=tiles[-1]['ack']-start,
    dispatch_to_retire=end-start,inter_tile_gaps=sum(b['start']-a['done']-1 for a,b in zip(tiles,tiles[1:])))])
print(f"PROFILE_PASS gid={args.gid} tiles={len(tiles)} cycles={tiles[-1]['ack']-start} updates={total['lanes']}")

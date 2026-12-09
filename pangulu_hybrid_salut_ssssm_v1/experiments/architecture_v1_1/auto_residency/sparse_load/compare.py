"""Audit the controlled A/B and report signed cycle savings (old minus new)."""
import csv
import re
import sys
from pathlib import Path

baseline,trial=map(Path,sys.argv[1:3])
def rows(d,name):
    with (d/name).open() as f:
        return [{k:(v if k=='opcode' else int(v)) for k,v in row.items()} for row in csv.DictReader(f)]

def save(name,data):
    with (trial/name).open('w') as f:
        w=csv.DictWriter(f,fieldnames=list(data[0]));w.writeheader();w.writerows(data)

def check_pass(d):
    log=(d/'console.log').read_text()
    assert 'M9_PARENT gid=284 peg=0 tiles=96 rtl=96' in log and 'M9_WORDS words=2944080 mismatches=0' in log
    assert 'DAG_TRACE_PASS parents=285 edges=590' in (d/'dag_audit.log').read_text()
    return log
old_log=check_pass(baseline)
new_log=check_pass(trial)
def simulation_args(log):
    line=next(line for line in log.splitlines() if line.startswith('# xsim {'))
    return dict(re.findall(r'-testplusarg (\w+)=(\S+)',line))
args=simulation_args(old_log)
assert args==simulation_args(new_log) and args['prefetch']=='0'
for name in ('peg.sv','cluster.sv','dag_dispatch.sv','ssssm_memory_control.sv','m9_parents.mem'):
    assert (baseline/name).read_bytes()==(trial/name).read_bytes(),name
checks=[{k:int(v) for k,v in re.findall(r'(\w+)=(\d+)',l)} for l in new_log.splitlines() if l.startswith('SPARSE_LOAD_CHECK ')]
before,after=(rows(d,'ssssm_groups.csv') for d in (baseline,trial))
assert len(before)==len(after)==28
local=[x for x in after if not x['full']]
assert len(checks)==len(local)==25
assert [x['target'] for x in checks]==[x['target'] for x in local]
assert all(x['gid']==284 and x['zero_local']==512 for x in checks)
old_tiles,new_tiles=(rows(d,'per_tile.csv') for d in (baseline,trial))
assert len(old_tiles)==len(new_tiles)==96
sparse_starts={g['first_seq'] for g in local}
sparse_members={i for g in local for i in range(g['first_seq'],g['last_seq']+1)}
for a,b in zip(old_tiles,new_tiles):
    for key in ('seq','kind','target','group_len','step','rows','cols','lanes','target_r','target_w','store','overhead'):
        assert a[key]==b[key],(b['seq'],key,a[key],b[key])
    if b['seq'] not in sparse_starts:assert a['load']==b['load']
    if b['seq'] not in sparse_members:assert a['cycles']==b['cycles'],(b['seq'],a,b)
groups=[]
for a,b in zip(before,after):
    for k in ('target','first_seq','last_seq','length','full','acks'):assert a[k]==b[k]
    record={k:b[k] for k in ('target','first_seq','last_seq','length','full')}
    for k in ('load','run','store','cycles','source_wait'):
        record.update({k+'_baseline':a[k],k+'_new':b[k],k+'_saved':a[k]-b[k]})
    groups.append(record)
save('group_comparison.csv',groups)
a,b=(rows(d,'parent_timing.csv')[0] for d in (baseline,trial))
assert (a['gid'],a['tiles'],a['dispatch'],a['inter_tile_gaps'])==(b['gid'],b['tiles'],b['dispatch'],b['inter_tile_gaps'])
stats=[]
def metric(name,x,y):stats.append(dict(metric=name,baseline=x,new=y,saved=x-y))
metric('nonfull_25_groups_load',sum(g['load'] for g in before if not g['full']),sum(g['load'] for g in local))
metric('parent_dispatch_to_final_ack',a['dispatch_to_final_ack'],b['dispatch_to_final_ack'])
assert stats[0]['baseline']==102618 and stats[1]['baseline']==796120
for key in ('load','run','source_wait','issue','lanes','store','target_r','target_w','source_req','source_beats'):
    metric('parent_'+key,sum(t[key] for t in old_tiles),sum(t[key] for t in new_tiles))
metric('nonfull_input_stripes',25*512,sum(e['input_stripes'] for e in checks))
assert stats[1]['saved']==sum(g['cycles_saved'] for g in groups)
save('comparison.csv',stats)
print('AB_PASS',stats[:2])

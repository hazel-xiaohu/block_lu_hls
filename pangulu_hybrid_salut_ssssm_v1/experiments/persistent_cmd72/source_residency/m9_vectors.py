"""Make XSim AXI transactions from task-boundary captures; check all four lane memories and the report."""
import json,re,shutil,struct,sys
from pathlib import Path
import numpy as np

END=bytes.fromhex('5a5aa5a50f0ff0f0')
PORTS=('dag','desc','meta','lane0','lane1','lane2','lane3')
def vec(f,width):
    n=struct.unpack('<Q',f.read(8))[0]
    return np.fromfile(f,'<u4',n*width).reshape(n,width)
def load_task(q,ds,ptr,pk,data):
    offset=0; mats=[]
    for idx in q[1:4]:
        d=ds[idx]; n=int(d[9]); payload=data[offset:offset+4*n].reshape(4,n);offset+=4*n
        mats.append((d.copy(),ptr[d[4]:d[4]+d[5]],pk[d[6]:d[6]+d[7]],payload))
    assert offset==len(data)
    return mats
def leading(m,n):
    d,ptr,pk,data=m; pp=[0]; qq=[0]; entries=[]
    for c in range(n):
        col=data[:,pk[c]:pk[c+1]].T.flatten()[:ptr[c+1]-ptr[c]]
        col=col[(col & np.uint64(0xffffffff))<n]
        pp.append(pp[-1]+len(col))
        col=np.pad(col,(0,(-len(col))%4),constant_values=0xa55aa55a)
        qq.append(qq[-1]+len(col)//4);entries.append(col)
    data=np.concatenate(entries).reshape(-1,4).T.copy()
    return (np.array([n,n,pp[-1],qq[-1],0,n+1,0,n+1,0,qq[-1]],dtype='u4'),np.array(pp),np.array(qq),data)
def transaction(q, mats, golden, alias=False, same_id=False):
    ds=[]; ptr=[];pk=[]; lane=[];gold=[];nw=0
    for role,((d,p,k,a),(_,_,_,b)) in enumerate(zip(mats,golden)):
        d=list(d)+[0]*6
        if alias and role==1:
            ds+=ds[:16]; continue
        d[4]=len(ptr);d[6]=len(pk);d[8]=nw;ds+=d
        ptr.extend(p);pk.extend(k);lane.append(a);gold.append(b);nw+=a.shape[1]
    # Each job runs in isolation. Role IDs, dependency state and local offsets are rebased.
    job=[int(q[0]),0,0 if same_id else 1,2,0,0,*map(int,q[6:9])]
    scalar=dict(jobs=0,bind_jobs=0,desc_offset=36,sp=36,si=44,rem_r=48,report_r=52,
                nt=1,ne=0,nm=3,eps_bits=int(q[9]),ptr=0,np=len(ptr),pk=4*len(ptr),nk=len(pk),
                x0=0,x1=0,x2=0,x3=0,nl=nw,read_bytes=0,write_bytes=0)
    dag=job+[0,0,0,0]+[0xffffffff]*7
    data=dict(dag=dag,desc=job+ds,meta=ptr+pk);expected=dict(dag=dag[:13]+[0,1,1,1,0,0xffffffff,0xffffffff])
    for i in range(4):
        data[f'lane{i}']=np.concatenate([a[i] for a in lane])
        expected[f'lane{i}']=np.concatenate([a[i] for a in gold])
    return scalar,data,expected
def alias_case(same_id):
    def pack(v,row): return (int.from_bytes(struct.pack('<f',v),'little')<<32)|row
    a=np.array([[pack(1,0),pack(3,0)],[pack(2,1),pack(4,1)],[77,77],[88,88]],dtype='u8')
    b=a.copy();b[0,0]=pack(0,0);b[1,0]=pack(0,1)
    u=np.array([[pack(1,0)]*2,[77]*2,[88]*2,[99]*2],dtype='u8')
    def mat(data,nn):return [np.array([2,2,2*nn,2,0,3,0,3,0,2]),[0,nn,2*nn],[0,1,2],data]
    return transaction([3,0,1,2,0,0,2,2,2,897988541],[mat(a,2),mat(a,2),mat(u,1)],
                       [mat(b,2),mat(b,2),mat(u,1)],alias=True,same_id=same_id)
def encode(seq,depth,width):
    buf=bytearray()
    for words in seq:
        buf+=struct.pack('>Q',depth);buf+=np.asarray(words,dtype=f'>u{width}').tobytes()
        buf+=bytes((depth-len(words))*width)
    return bytes(buf)+END
def make(sd,snap,orig,out,mode):
    f=(sd/'pb_flat.bin').open('rb');h=np.fromfile(f,'<u4',9); assert h[1]==2
    ds=vec(f,10);jobs=vec(f,10);vec(f,1);vec(f,1);ptr=vec(f,1).ravel();pk=vec(f,1).ravel()
    tx=[];names=[]
    for gid in ((0,3,159,15) if mode=="make" else ()):
        q=jobs[gid].copy()
        pair=[load_task(q,ds,ptr,pk,np.fromfile(snap/f'gid_{gid}_{which}.bin','<u8')) for which in ('in','out')]
        name=f'M9_gid{gid}'
        if gid==0:
            n=96;pair=[[leading(m,n) for m in mats] for mats in pair];q[6:9]=n;name+=f'_leading{n}'
        tx.append(transaction(q,*pair));names.append(name)
    same_id=mode!='make-alias-diagnostic'
    tx.append(alias_case(same_id));names.append('SSSSM_A_L_same_id' if same_id else 'SSSSM_overlapping_A_L')
    write_vectors(tx,names,orig,out)

def write_vectors(tx,names,orig,out):
    out.mkdir(); v=out/'verilog';v.mkdir(); dest=out/'tv/cdatafile';dest.mkdir(parents=True)
    (out/'transactions').write_text(str(len(tx)))
    (out/'names.json').write_text(json.dumps(names))
    for p in ['ip','glbl.v','pb_persistent64.tcl','run_xsim.sh']:
        (v/p).symlink_to(orig/'verilog'/p)
    ctrl=(orig/'verilog/AESL_axi_slave_control.v').read_text()
    ctrl,count=re.subn(r'write_start_count >= \d+', f'write_start_count >= {len(tx)}', ctrl)
    assert count==1
    (v/'AESL_axi_slave_control.v').write_text(ctrl)
    tb=(orig/'verilog/pb_persistent64.autotb.v').read_text()
    tb=re.sub(r'parameter AUTOTB_TRANSACTION_NUM = \d+;',f'parameter AUTOTB_TRANSACTION_NUM = {len(tx)};',tb)
    (v/'pb_persistent64.autotb.v').write_text(tb)
    for port in PORTS:
        width=8 if port.startswith('lane') else 4
        depth=max(len(t[1][port]) for t in tx)
        rtl=orig/'verilog'/f'AESL_axi_master_{port}.v';s=rtl.read_text()
        s,count=re.subn(rf"parameter {port}_mem_depth = 32'd\s*\d+;",f"parameter {port}_mem_depth = 32'd {depth};",s)
        assert count==1; (v/rtl.name).write_text(s)
        for io,ii in [('in',1),('out',2)]:
            if port not in tx[0][ii]:continue
            data=encode([t[ii][port] for t in tx],depth,width)
            (dest/f'c.pb_persistent64.autotv{io}_{port}.dat').write_bytes(data)
    for k in tx[0][0]:
        for io in (('in','out') if k.endswith('bytes') else ('in',)):
            width=16 if k.endswith('bytes') else 8
            lines=['[[[runtime]]]']
            for i,t in enumerate(tx):lines.extend([f'[[transaction]] {i}',f'0x{t[0][k]:0{width}x}','[[/transaction]]'])
            lines+=['[[[/runtime]]]'];(dest/f'c.pb_persistent64.autotv{io}_{k}.dat').write_text('\n'.join(lines)+'\n')
def check(vectors,rtl,diagnose_alias=False):
    names=json.loads((vectors/'names.json').read_text()); bufs=[]
    for port in ('dag','lane0','lane1','lane2','lane3'):
        actual=(rtl/f'rtl.pb_persistent64.autotvout_{port}.dat').read_bytes()
        gold=(vectors/f'tv/cdatafile/c.pb_persistent64.autotvout_{port}.dat').read_bytes()
        assert actual[-8:]==gold[-8:]==END and len(actual)==len(gold),port
        bufs.append((port,actual,gold,4 if port=='dag' else 8))
    for i,name in enumerate(names):
        differences={}
        for port,actual,gold,width in bufs:
            depth=struct.unpack_from('>Q',gold)[0]; step=8+depth*width; a=actual[i*step:(i+1)*step]; b=gold[i*step:(i+1)*step]
            if a!=b:
                if diagnose_alias and name=='SSSSM_overlapping_A_L':
                    assert a[:8]==b[:8]
                    for index in np.flatnonzero(np.frombuffer(a[8:],dtype=f'>u{width}')!=np.frombuffer(b[8:],dtype=f'>u{width}')):
                        pos=8+int(index)*width
                        differences[(port,int(index))]=(int.from_bytes(a[pos:pos+width],'big'),int.from_bytes(b[pos:pos+width],'big'))
                else:
                    off=next(j for j in range(len(b)) if a[j]!=b[j])
                    raise ValueError((name,port,(off-8)//width,a[off:off+8].hex(),b[off:off+8].hex()))
        if diagnose_alias and name=='SSSSM_overlapping_A_L':
            assert differences=={('lane0',1):(0x4000000000000000,0x4040000000000000),
                                 ('lane1',1):(0x4000000000000001,0x4080000000000001)},differences
            print(name,'status=0 completed=1 known_baseline_alias_failure=1 mismatches=2')
            continue
        print(name,'status=0 completed=1 mismatches=0')
if __name__=='__main__':
    if sys.argv[1] in ('make','make-alias','make-alias-diagnostic'): make(*map(Path,sys.argv[2:]),mode=sys.argv[1])
    elif sys.argv[1]=='check': check(Path(sys.argv[2]),Path(sys.argv[3]),sys.argv[4:]==['--diagnose-alias'])

"""Retile the actual flat image, preserving stored zeros, FP bits and CSC order."""
from pathlib import Path
import csv
import sys
import numpy as np

POOL = Path(__file__).resolve().parents[2] / "persistent_cmd72/source_residency"
sys.path.insert(0, str(POOL))
from m9_vectors import vec, load_task


def read_image(path, with_dag=False):
    with path.open('rb') as f:
        header=np.fromfile(f,'<u4',9)
        assert tuple(header[:2])==(1346520641,2)
        ds,jobs=vec(f,10),vec(f,10)
        sp,si=vec(f,1),vec(f,1)
        ptr,pk=vec(f,1).ravel(),vec(f,1).ravel()
        lanes=[]
        for _ in range(4):
            n=int(np.fromfile(f,'<u8',1)[0])
            lanes.append(np.fromfile(f,'<u8',n))
        assert f.read()==b'' and len(ds)==header[6] and len(jobs)==header[7]
    image=ds,jobs,ptr,pk,np.stack(lanes)
    return (*image,sp.ravel(),si.ravel()) if with_dag else image


def split(d,ptr,pk,lanes):
    counts=np.diff(ptr).astype(int)
    col=np.repeat(np.arange(len(counts)),counts)
    pos=np.arange(len(col))-np.repeat(ptr[:-1],counts)
    word=lanes[pos%4,pk[col]+pos//4]
    row=(word & 0xffffffff).astype(int)
    assert len(word)==d[2] and np.all(row<d[0])
    key=(row//64)*32+col//64
    order=np.argsort(key,kind='stable')
    keys,begins=np.unique(key[order],return_index=True)
    tiles={}
    for k,idx in zip(keys,np.split(order,begins[1:]) if len(keys) else []):
        c=(col[idx]%64).astype(int)
        p=np.r_[0,np.cumsum(np.bincount(c,minlength=64))].astype('<u4')
        local=(word[idx] & np.uint64(0xffffffff00000000)) | (row[idx]%64).astype('<u8')
        tiles[divmod(int(k),32)]=(p,local)
        # Reconstruct global row, column, and FP bits for every stored entry.
        reconstructed=local + np.uint64((k//32)*64)
        assert np.array_equal(reconstructed,word[idx])
        assert np.array_equal(np.repeat(np.arange(64),np.diff(p))+k%32*64,col[idx])
    return tiles


def export(flat,out):
    ds,jobs,ptr,pk,lanes,sp,si=read_image(flat,with_dag=True)
    keys=[]; pointers=[]; payload=[]; totals=[]
    for mid,d in enumerate(ds):
        tiles=split(d,ptr[d[4]:d[4]+d[5]],pk[d[6]:d[6]+d[7]],lanes[:,d[8]:d[8]+d[9]])
        logical=((int(d[0])+63)//64)*((int(d[1])+63)//64)
        totals.append((mid,*map(int,d[:3]),logical,len(tiles)))
        for (r,c),(p,words) in tiles.items():
            keys.append((mid,r,c)); pointers.append(p);payload.append(words)
    out.mkdir(exist_ok=True,parents=True)
    # AXI image accepted directly by tile_io. Boundary padding is local to
    # each burst-aligned tile. Jobs resolve an absent key as an empty tile.
    address=[]
    with (out/'m9_csc_ddr.bin').open('wb') as image:
        for p,words in zip(pointers,payload):
            address.append(image.tell())
            image.write(p.astype('<u4',copy=False).tobytes())
            image.write(bytes(7*4))
            image.write(words.astype('<u8',copy=False).tobytes())
            image.write(bytes((-len(words)%4)*8))
    np.savez_compressed(out/'m9_tiles.npz',keys=np.array(keys,dtype='<u2'),
                        ptr=np.array(pointers),offset=np.r_[0,np.cumsum([len(v) for v in payload])],
                        ddr_byte_offset=np.array(address,dtype='<u8'),entries=np.concatenate(payload),jobs=jobs,successor_ptr=sp,successor_id=si,descriptors=ds)
    with (out/'m9_tile_counts.csv').open('w') as f:
        w=csv.writer(f);w.writerow(('matrix','rows','cols','stored','logical_tiles','present_tiles'));w.writerows(totals)
    print('M9_SPLIT matrices=%d jobs=%d logical=%d present=%d stored=%d'%(
        len(ds),len(jobs),sum(t[4] for t in totals),len(keys),sum(t[3] for t in totals)))


if __name__=='__main__':
    export(Path(sys.argv[1]),Path(sys.argv[2]))

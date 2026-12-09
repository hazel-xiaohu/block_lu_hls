"""Check that both focused RTL replays used the original timing and data."""
import csv
import re
import sys
from pathlib import Path


def rows(path):
    with path.open() as f:
        return list(csv.DictReader(f))


def check(out):
    summary=[]
    axi_reference=None
    for mode in ("base","stream"):
        d=out/mode
        log=(d/"console.log").read_text()
        assert "M9_WORDS words=2944080 mismatches=0" in log and "M9_CLUSTER_PASS" in log
        assert "GESSM_LOAD_CHECK stripes=512 words=4096 ar=62 r=963" in log
        assert "GESSM_IMAGE_PASS beats=963" in log
        assert re.search(r"M9_PARENT gid=284 peg=\d+ tiles=96 rtl=1\b",log)
        rec,=[r for p in d.glob("target_load_[0-9]*.csv") for r in rows(p)]
        tile,=[r for p in d.glob("tile_profile_[0-9]*.csv") for r in rows(p)]
        assert rec['kind']==tile['kind']=='1' and rec['gid']=='284' and rec['source_commands']=='960'
        archive = Path(__file__).resolve().parents[4] / "artifacts/architecture_v1_1/auto_residency"
        expected=rows(archive/"gid284_load_timeline/target_load_timeline.csv")[49]
        assert all(rec[k]==expected[k] for k in ("kind","source_commands","ar_bursts","r_beats","acc_writes"))
        trace=(d/f"focus_axi_{rec['peg']}.csv").read_bytes()
        assert sum(line.startswith(b'R,') for line in trace.splitlines())==963
        assert sum(line.startswith(b'AR,') for line in trace.splitlines())==62
        if axi_reference is None: axi_reference=trace
        else: assert trace==axi_reference,"AR/R handshake time, address, length, payload or RLAST changed"
        def delta(x,y):
            return int(rec[x])-int(rec[y])
        item=dict(mode=mode,last_r_to_first_write=delta("acc_first_write","r_last"),
                  first_write_to_last_write=delta("acc_last_write","acc_first_write"),
                  dispatch_to_last_r=delta("r_last","dispatch"),dispatch_to_run=delta("target_ready_run","dispatch"),
                  dispatch_to_inputs_ready=delta("inputs_ready","dispatch"),
                  dispatch_to_ack=int(tile['ack'])-int(rec['dispatch']),ar_bursts=62,r_beats=963,
                  checked_load_words=4096,checked_output_beats=963,golden_words=2944080,mismatches=0)
        if mode=="base":
            assert item["last_r_to_first_write"]==8150 and item["dispatch_to_run"]==10233
        else:
            assert 0 <= item["last_r_to_first_write"] <= 7
            assert item["dispatch_to_ack"] < summary[0]["dispatch_to_ack"]
        assert item["first_write_to_last_write"]==511
        summary.append(item)
    with (out/"comparison.csv").open("w") as f:
        w=csv.DictWriter(f,fieldnames=summary[0]);w.writeheader();w.writerows(summary)
    print(summary)


if __name__=="__main__":
    check(Path(sys.argv[1]))

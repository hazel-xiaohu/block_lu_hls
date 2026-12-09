"""Check panel results against the frozen factor fixtures and the preceding PEG."""
import csv
import gzip
import sys
from pathlib import Path

work, out, previous = map(Path, sys.argv[1:])
cases = {100: ("GETRF", 13, 13), 102: ("TSTRF", 13, 10),
         103: ("GETRF", 64, 64), 105: ("TSTRF", 64, 10),
         106: ("GETRF", 64, 64), 108: ("TSTRF", 64, 64)}


def numeric(lines, name, gid):
    return [list(map(int, line.split()[1].split(","))) for line in lines
            if line.startswith(f"{name} {gid},")]


def rows(path):
    with path.open() as f:
        return list(csv.DictReader(f))


def symbolic_group_counts(gid, opcode, height, width):
    def read_words(name):
        return [int(line, 16) for line in (work / name).read_text().splitlines()]

    index = gid - 100
    mapping = read_words(f"{gid}.map")
    a = read_words(f"{index}.pa")
    u = read_words(f"{index}.pu")
    source = read_words(f"{index}.pl") if opcode == "GETRF" else a
    unvisited = empty = 0
    for k in range(width):
        rows_k = source[k] & ((1 << height) - 1)
        if opcode == "GETRF":
            rows_k &= ~((1 << (k + 1)) - 1)
        if not rows_k or k + 1 == width:
            unvisited += 16
            continue
        groups = {mapping[j] // 4 for j in range(k + 1, width)
                  if opcode == "GETRF" or (u[j] & (1 << k) and a[j] & rows_k)}
        empty += 16 - len(groups)
    return unvisited, empty


for filename in ("gessm.csv", "ssssm_regression.csv"):
    assert rows(previous / filename) == rows(out / filename), filename

baseline = {(r["mode"], int(r["gid"])): r for r in
            rows(previous.parent / "peg_factors_group_skip" / "panels.csv")}
records = []
stages = []
def check_stage(lines, mode, gid):
    old = baseline["copy",gid]
    (_, options, loads, stores, solved, skipped, divisions, scaled, wall), = numeric(lines,"TSTRF_STAGES",gid)
    (_, _, _, load_count, reads, read_beats, load, writes, write_beats, commit, _, end), = numeric(lines,"MEM_RESULT",gid)
    (peg,) = numeric(lines,"PEG_TILE",gid)
    lanes = sum(pe[-1] for pe in numeric(lines,"PEG_PE",gid))
    assert scaled == load_count == int(old["scaled"]) and lanes == int(old["updates"])
    assert (read_beats,write_beats) == (int(old["axi_read_beats"]),int(old["axi_write_beats"]))
    masks=[int(x,16) for x in (work/f"{gid-100}.pa").read_text().splitlines()]
    ncols=int(old["cols"])
    nstripes=sum(bool((m>>(8*g)) & 255) for m in masks for g in range(8))
    assert loads == (nstripes if options&1 else 512)
    assert stores == (nstripes if options&2 else 512)
    assert skipped == (masks[:ncols].count(0) if options&4 else 0)
    assert solved == divisions == ncols-skipped and wall == end
    if skipped == 0:
        assert peg[5]==int(old["compute"])
    stages.append(dict(mode=mode,gid=gid,options=options,load_stripes=loads,commit_stripes=stores,
                       axi_ar=reads,axi_rbeats=read_beats,axi_aw=writes,axi_wbeats=write_beats,
                       published=solved,skipped_empty=skipped,divisions=divisions,scaled=scaled,
                       updates=lanes,load=load,compute=peg[5],commit=commit,dispatch_ack=wall))

tstrf_ids = (102,105,108)
with gzip.open(previous.parent/"peg_factors_group_skip"/"copy.xsim.log.gz","rt") as f:
    baseline_lines=[line for line in f if line.startswith("MEM_RESULT ")]
baseline_run=(work/"baseline.log").read_text().splitlines()
assert "MEMORY_INTEGRATION_XSIM PASS" in baseline_run
for gid in tstrf_ids:
    check_stage(baseline_run,"group_skip_baseline",gid)
    assert numeric(baseline_lines,"MEM_RESULT",gid)==numeric(baseline_run,"MEM_RESULT",gid)
for mode in ("load_only","commit_only","both_io"):
    lines=(work/f"{mode}.log").read_text().splitlines()
    assert "MEMORY_INTEGRATION_XSIM PASS" in lines
    for gid in tstrf_ids: check_stage(lines,mode,gid)

for mode in ("copy", "inplace"):
    lines = (work / f"{mode}.log").read_text().splitlines()
    panels = [dict(field.split("=") for field in line.split()[1:]) for line in lines
              if line.startswith("PANEL_RESULT ")]
    assert [int(p["gid"]) for p in panels] == list(cases)
    for panel in panels:
        gid = int(panel["gid"])
        op, height, width = cases[gid]
        (mem,) = numeric(lines, "MEM_RESULT", gid)
        (peg,) = numeric(lines, "PEG_TILE", gid)
        (path,) = numeric(lines, "TILE_PATH", gid)
        engines = numeric(lines, "PEG_PE", gid)
        images = 2 if op == "GETRF" else 1
        assert len(engines) == 4 and path[1:3] == [0,0] and path[-1] == 1
        if op == "TSTRF":
            check_stage(lines,mode,gid)
            assert path[3:5] == [stages[-1]["load_stripes"],stages[-1]["commit_stripes"]]
        else:
            assert path[3:5] == [512,512*images]
        assert peg[2:5] == [0, 0, 0] and int(panel["cycles"]) == mem[-1]
        assert int(panel["columns"]) == (stages[-1]["published"] if op=="TSTRF" else width) and int(panel["images"]) == images
        assert int(panel["cross_cycles"]) > 0
        if gid == 103:
            assert int(panel["peak"]) == 4, panel
        if gid == 105:
            assert int(panel["peak"]) >= 3, panel
        records.append(dict(mode=mode, gid=gid, opcode=op, rows=height, cols=width,
                            dispatch_ack=mem[-1], load=mem[6], compute=peg[5], commit=mem[9],
                            solved_columns=int(panel["columns"]), scaled=int(panel["scaled"]),
                            updates=sum(p[-1] for p in engines), cross_owner_issue_cycles=int(panel["cross_cycles"]),
                            peak_issuing_pes=int(panel["peak"]), external_source_beats=peg[3],
                            axi_read_beats=mem[5], axi_write_beats=mem[8], images=images,
                            checked_fp32=8*path[4]))
        (group_counts,) = numeric(lines, "PANEL_GROUPS", gid)
        _, unvisited, structural, numeric_empty, issued = group_counts
        assert (unvisited, structural) == symbolic_group_counts(gid, op, height, width)
        assert sum(group_counts[1:]) == width * 16
        assert op == "GETRF" or numeric_empty == 0
        before = baseline[mode, gid]
        after = records[-1]
        changed = {"dispatch_ack","compute","load","commit","solved_columns","checked_fp32"} if op=="TSTRF" else set()
        for key in after.keys()-changed:
            assert str(after[key]) == before[key], (mode,gid,key)
for mode, flags in (("fixed_read_error","read=1 write=0"),("fixed_write_error","read=0 write=1")):
    lines=(work/f"{mode}.log").read_text().splitlines()
    assert f"FIXED_ERROR {flags} ack=0 PASS" in lines and "MEMORY_INTEGRATION_XSIM PASS" in lines
    for gid in (102,150994): assert numeric(lines,"TILE_PATH",gid)[0][-1]==1
invalid=(work/"bad_csc.log").read_text().splitlines()
assert "FIXED_PATTERN_ERROR ack=0 PASS" in invalid and "MEMORY_INTEGRATION_XSIM PASS" in invalid
assert numeric(invalid,"TILE_PATH",102)[0][-1]==1
alias=(work/"fixed_alias.log").read_text().splitlines()
assert "MEMORY_INTEGRATION_XSIM PASS" in alias and numeric(alias,"TILE_PATH",108)[0][-1]==1
edge=(work/"edge_suite.log").read_text().splitlines()
assert "MEMORY_INTEGRATION_XSIM PASS" in edge
assert numeric(edge,"TSTRF_STAGES",112)[0][2:8] == [0,0,0,64,0,0]
assert numeric(edge,"TSTRF_STAGES",113)[0][2:8] == [512,512,64,0,64,4096]
for gid in tstrf_ids:
    io=next(r for r in stages if r["mode"]=="both_io" and r["gid"]==gid)
    final=next(r for r in stages if r["mode"]=="copy" and r["gid"]==gid)
    for key in ("load","commit","load_stripes","commit_stripes","axi_rbeats","axi_wbeats","updates","scaled"):
        assert io[key]==final[key]
    assert io["dispatch_ack"]-final["dispatch_ack"] == io["compute"]-final["compute"]
for mode, phase in (("fail_l", 0), ("fail_u", 1)):
    lines = (work / f"{mode}.log").read_text().splitlines()
    assert f"FACTOR_WRITE_ERROR gid=100 second={phase} ack=0 PASS" in lines
    assert "MEMORY_INTEGRATION_XSIM PASS" in lines
    assert not numeric(lines, "TILE_PATH", 100)
    for gid in (102, 150994):
        (recovery,) = numeric(lines, "TILE_PATH", gid)
        assert recovery[-1] == 1
with (out / "panels.csv").open("w", newline="") as f:
    writer = csv.DictWriter(f, fieldnames=records[0])
    writer.writeheader()
    writer.writerows(records)
with (out / "tstrf_stages.csv").open("w", newline="") as f:
    writer = csv.DictWriter(f, fieldnames=stages[0])
    writer.writeheader()
    writer.writerows(stages)
print("PANEL_XSIM PASS: six panels per mode, L/U fault recovery and prior PEG regressions")

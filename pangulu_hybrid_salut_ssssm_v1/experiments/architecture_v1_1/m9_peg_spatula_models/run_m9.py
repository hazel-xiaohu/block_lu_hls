"""Run the NB=2048 M9 trace and report five dispatch-to-final-ACK comparisons."""

import csv
import heapq
import os
import subprocess
import sys
import tempfile
from collections import Counter, defaultdict
from dataclasses import dataclass
from pathlib import Path

os.environ["OPENBLAS_NUM_THREADS"] = "1"
from peg_model import fit_stages, group_service
from spatula_like import compute_cycles, kernel_costs

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
ARCH = ROOT / "experiments/architecture_v1_1"
PROFILE = ROOT / "artifacts/architecture_v1_1/auto_residency/group_overlap_gid284"
DATA = ROOT / ("artifacts/compact_lu/gessm_stage3/products8/direct_base/banks8/"
               "shared4/profile3/board150/delivery/sd_M9")


@dataclass
class Tile:
    op: int
    rows: int
    cols: int
    issued: int
    nonzero: int
    calls: tuple
    active: tuple
    gemm_destinations: int
    bank_waves: int
    active_groups: int
    scale_groups: int
    nonempty_cols: int
    nnz: int
    read_beats: int
    first_output_beats: int
    write_beats: int
    requests: int
    source_beats: int


def replay():
    with tempfile.TemporaryDirectory(prefix="m9-peg-spatula-") as scratch:
        exe = Path(scratch) / "m9_trace"
        subprocess.run(["g++", "-O2", "-std=c++20", "-ffp-contract=off",
                        "-I", str(PROFILE), "-I", str(ARCH / "m9_peg8"),
                        "-I", str(ARCH / "auto_residency"), str(HERE / "m9_trace.cpp"),
                        "-o", str(exe)], check=True)
        return subprocess.check_output([str(exe), str(DATA / "pb_flat.bin"),
                                        str(DATA / "pb_gold.bin")], text=True)


def parse(trace, *, m9=True, node_tags=None):
    events, tiles, groups, calibration = [], {}, [], []
    successors, parents = defaultdict(list), {}
    operands = {}
    edge_count = 0
    gid = None

    def node(pred, group=None):
        if node_tags is not None:
            node_tags.append((tag, gid))
        events.append((set(pred), group))
        return len(events) - 1

    def access(read, write, group=None):
        pred = {start} | {writers[k] for k in read | write if k in writers}
        for k in write:
            pred.update(readers[k])
        index = node(pred, group)
        local.append(index)
        for k in write:
            writers[k] = index
            readers[k].clear()
        for k in read - write:
            readers[k].add(index)

    for line in trace.splitlines():
        tag, *values = line.split()
        values = list(map(int, values))
        if tag == "P":
            if gid is not None:
                tag = "end"
                parents[gid] = node(local or [start])
                tag = "P"
            gid, _, *following = values
            for child in following:
                successors[child].append(gid)
            edge_count += len(following)
            start = node(parents[p] for p in successors[gid])
            local, writers, readers = [], {}, defaultdict(set)
        elif tag == "T":
            target, left, upper, rd, wr1, wr2, req, beats, _ = values
        elif tag == "K":
            seq, op, rows, cols, issued, nonzero = values[:6]
            tile = Tile(op, rows, cols, issued, nonzero, tuple(values[6:10]),
                        tuple(values[10:14]), *values[14:], rd, wr1, wr1+wr2, req, beats)
            tiles[seq] = tile
            operands[seq] = (target, left, upper)
            if gid == 284:
                calibration.append(tile)
        elif tag == "C":
            dest, src = values
            access({src}, {dest})
        elif tag == "G":
            first, count = values
            read, write = set(), set()
            members = []
            for seq in range(first, first + count):
                ids = operands[seq]
                read.update(k for k in ids if k >= 0)
                write.add(ids[0])
                if tiles[seq].op == 0:
                    write.update(ids[1:])
                members.append(tiles[seq])
            access(read, write, len(groups))
            groups.append(members)
        else:
            raise ValueError(f"Unexpected trace record {tag}")
    tag = "end"
    parents[gid] = node(local or [start])
    if m9 and (len(parents), edge_count, len(tiles), len(groups)) != (285, 590, 36431, 16515):
        raise ValueError("Unexpected M9 workload")
    return events, groups, calibration


def completion_cycles(events, costs, compute_units):
    """Four resident groups; load, source and store each have one shared server."""
    load, source, compute, store, release = range(5)
    ready, pending, active = [], [], []
    children = [[] for _ in events]
    missing = []
    for i, (pred, _) in enumerate(events):
        missing.append(len(pred))
        for p in pred:
            children[p].append(i)
        if not pred:
            heapq.heappush(ready, i)

    waiting = [[] for _ in range(4)]
    free = [1, 1, compute_units, 1]
    inputs_done = Counter()
    slots, tick, completed, last_ack = 4, 0, 0, 0
    first_dispatch = None

    def finish(i):
        nonlocal completed
        completed += 1
        for child in children[i]:
            missing[child] -= 1
            if not missing[child]:
                heapq.heappush(ready, child)

    def queue(stage, i):
        heapq.heappush(waiting[stage], (tick, i))

    while completed < len(events):
        while active and active[0][0] == tick:
            _, stage, i = heapq.heappop(active)
            if stage == release:
                slots += 1
                continue
            free[stage] += 1
            if stage in (load, source):
                inputs_done[i] += 1
                if inputs_done[i] == 2:
                    queue(compute, i)
            elif stage == compute:
                queue(store, i)
            else:
                last_ack = tick
                finish(i)
                heapq.heappush(active, (tick + 3, release, i))
        while ready:
            i = heapq.heappop(ready)
            if events[i][1] is None:
                finish(i)
            else:
                heapq.heappush(pending, i)
        while slots and pending:
            i = heapq.heappop(pending)
            slots -= 1
            if first_dispatch is None:
                first_dispatch = tick
            queue(load, i)
            if costs[events[i][1]][source]:
                queue(source, i)
            else:
                inputs_done[i] = 1
        for stage in range(4):
            while free[stage] and waiting[stage]:
                _, i = heapq.heappop(waiting[stage])
                duration = max(1, costs[events[i][1]][stage])
                heapq.heappush(active, (tick + duration, stage, i))
                free[stage] -= 1
        if completed < len(events):
            if not active:
                raise RuntimeError("Blocked M9 DAG")
            tick = active[0][0]
    return last_ack - first_dispatch


def predictions(events, groups, coefficients):
    common = [group_service(group, coefficients) for group in groups]
    nonzero = sum(t.nonzero for group in groups for t in group)
    wave = {folded: kernel_costs(folded) for folded in (False, True)}
    for name, lanes, optimistic in (("peg4", 64, False),
                                    ("spatula_folded", 64, False),
                                    ("spatula_folded_optimistic", 64, True),
                                    ("spatula_native", 256, False),
                                    ("spatula_native_optimistic", 256, True)):
        peg = name == "peg4"
        costs = []
        for group, (ld, src, pg, st) in zip(groups, common):
            ticks = pg if peg else sum(compute_cycles(t, wave[lanes == 64], optimistic)
                                       for t in group)
            costs.append((ld, src, ticks + 3 * (len(group) - 1), st))
        elapsed = completion_cycles(events, costs, 4 if peg else 1)
        yield name, lanes, elapsed, nonzero, nonzero/elapsed


def main():
    events, groups, calibration = parse(replay())
    with (PROFILE / "per_tile.csv").open() as profile:
        coefficients = fit_stages(calibration, list(csv.DictReader(profile)))
    writer = csv.writer(sys.stdout, lineterminator="\n")
    writer.writerow(("model", "physical_lanes", "dispatch_to_ack_cycles",
                     "nonzero_updates", "updates_per_cycle"))
    for name, lanes, elapsed, nonzero, rate in predictions(events, groups, coefficients):
        writer.writerow((name, lanes, elapsed, nonzero, f"{rate:.9f}"))


if __name__ == "__main__":
    main()

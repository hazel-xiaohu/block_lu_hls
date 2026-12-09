"""Validate additional SALUT matrices with the M9 calibration frozen."""
import argparse
import csv
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

from run_m9 import (ARCH, DATA, HERE, PROFILE, ROOT, fit_stages, parse, predictions)

CASES = ROOT / "experiments/salut15_nb2048"
INPUT = ROOT / "artifacts/salut15_nb2048_metis"
DIRECT = ROOT / "artifacts/compact_lu/gessm_stage3/products8/direct_base/banks8/shared4/direct_reference"
FIELDS = ("id", "matrix", "status", "parents", "edges", "tiles", "residual", "mismatches",
          "model", "cycles", "nonzero_updates", "updates_per_cycle")
EXTRA = {
    "add20": "data1/add20/add20.mtx", "add32": "data3/add32/add32.mtx",
    "circuit_1": "data3/circuit_1/circuit_1.mtx",
    "sherman3": "data2/sherman3/sherman3/sherman3.mtx",
    "sit100": "data2/sit100/sit100.mtx",
}


def make_order(matrix, work):
    from scipy.io import mmread
    a = mmread(matrix).tocsr()
    a.eliminate_zeros()
    a.data[:] = 1
    graph = a.maximum(a.T).tocsr()
    graph.setdiag(0)
    graph.eliminate_zeros()
    graph.sort_indices()
    path = work / "graph"
    with path.open("w") as f:
        print(graph.shape[0], graph.nnz // 2, file=f)
        for begin, end in zip(graph.indptr, graph.indptr[1:]):
            print(*(graph.indices[begin:end] + 1), file=f)
    subprocess.run(["/output/PanguLU-main/metis/build/Linux-x86_64/programs/ndmetis",
                    path], check=True,
                   stdout=subprocess.DEVNULL)
    return Path(str(path) + ".iperm")


def build(work):
    trace = work / "trace"
    subprocess.run(["g++", "-O2", "-std=c++20", "-ffp-contract=off",
                    "-I", str(PROFILE), "-I", str(ARCH / "m9_peg8"),
                    "-I", str(ARCH / "auto_residency"), str(HERE / "m9_trace.cpp"),
                    "-o", str(trace)], check=True)
    return trace


def prepare_input(case, work):
    ident = case["id"]
    flat, blocks, raw = (work / s for s in ("flat", "blocks.csv", "raw"))
    packed = INPUT / f"{ident}.flat.bin"
    if packed.exists():
        flat, blocks = packed, INPUT / f"{ident}.blocks.csv"
    else:
        matrix = Path("/output/SALUT") / case["path"]
        order = INPUT / f"{ident}.ord"
        if not order.exists():
            order = make_order(matrix, work)
        subprocess.run([ROOT / "host_adapter/build/mtx_to_flat_abi",
                        matrix, flat, "2048", order, "8192", blocks],
                       check=True, stdout=subprocess.DEVNULL)
    with flat.open("rb") as f:
        magic, version, n, nb, _, _, _, parents, edges = struct.unpack("<9I", f.read(36))
        for width in (40, 40, 4, 4, 4, 4):
            count, = struct.unpack("<Q", f.read(8))
            f.seek(width * count, 1)
        # The independent direct-base oracle checks incoming row indices and
        # writes all computed lanes. Supply the input structure as its template.
        template = work / "row_template"
        with template.open("wb") as out:
            for _ in range(4):
                count, = struct.unpack("<Q", f.read(8))
                data = f.read(count * 8)
                assert len(data) == count * 8
                out.write(data)
        assert not f.read(1)
    assert (magic, version, n, nb) == (0x50424641, 2, int(case["n"]), 2048)
    return flat, blocks, template, raw, parents, edges


def validate(case, trace, coefficients, work):
    ident = case["id"]
    flat, blocks, template, raw, parents, edges = prepare_input(case, work)
    row = dict(id=ident, matrix=case["matrix"], parents=parents, edges=edges)
    result = subprocess.run([DIRECT, "network-compare", flat, template, raw],
                            capture_output=True, text=True)
    if result.returncode:
        print(ident, result.stdout[-450:], result.stderr[-450:], file=sys.stderr)
        yield dict(row, status="reference_failed")
        return
    check = subprocess.run([sys.executable, "-B", CASES / "residual.py", flat, raw,
                            "--map", blocks], capture_output=True, text=True)
    print(ident, check.stdout.strip(), file=sys.stderr, flush=True)
    row["residual"] = re.search(r"relative_frobenius=(\S+)", check.stdout)[1]
    if not re.search(r"nonfinite_factors=0\b", check.stdout):
        yield dict(row, status="residual_fail")
        return
    assert raw.stat().st_size % 32 == 0
    sim = subprocess.run([trace, flat, raw, "--external"], capture_output=True, text=True)
    print(ident, sim.stderr.strip()[-650:], file=sys.stderr, flush=True)
    counts = re.search(r"words=(\d+) mismatches=(\d+) tiles=(\d+)", sim.stderr)
    if counts:
        words, bad, tiles = map(int, counts.groups())
        assert words == raw.stat().st_size//8
        row.update(mismatches=bad, tiles=tiles)
    if sim.returncode:
        yield dict(row, status="word_mismatch" if counts else "replay_failed")
        return
    assert counts and not bad
    ev, groups, _ = parse(sim.stdout, m9=False)
    assert sum(len(g) for g in groups) == tiles
    assert sum(line.startswith("P ") for line in sim.stdout.splitlines()) == parents
    for name, _, cycles, updates, rate in predictions(ev, groups, coefficients):
        yield dict(row, status="pass" if check.returncode == 0 else "word_only", model=name, cycles=cycles,
                   nonzero_updates=updates, updates_per_cycle=f"{rate:.9f}")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("ids", nargs="*", default=["M1","M2","M3","M4","M5","M6","M7"])
    args = parser.parse_args()
    with (CASES / "matrices.csv").open() as f:
        manifest = {r["id"]:r for r in csv.DictReader(f)}
    for name, path in EXTRA.items():
        if name in args.ids:
            with (Path("/output/SALUT") / path).open() as f:
                size = next(s for s in f if s.strip() and not s.startswith("%")).split()[0]
            manifest[name] = dict(id=name, matrix=name, role="numerical", path=path, n=size)
    if any(i not in manifest or manifest[i]["role"] != "numerical" for i in args.ids):
        parser.error("Choose numerical matrix IDs from the SALUT manifest.")
    writer = csv.DictWriter(sys.stdout, fieldnames=FIELDS, lineterminator="\n")
    writer.writeheader()
    with tempfile.TemporaryDirectory(prefix="peg-matrix-validation-") as tmp:
        work = Path(tmp)
        trace = build(work)
        text = subprocess.check_output([trace, DATA / "pb_flat.bin", DATA / "pb_gold.bin"], text=True)
        _, _, calibration = parse(text)
        with (PROFILE / "per_tile.csv").open() as f:
            coefficients = fit_stages(calibration, list(csv.DictReader(f)))
        for ident in args.ids:
            with tempfile.TemporaryDirectory(dir=work) as sub:
                writer.writerows(validate(manifest[ident], trace, coefficients, Path(sub)))
                sys.stdout.flush()


if __name__ == "__main__":
    main()

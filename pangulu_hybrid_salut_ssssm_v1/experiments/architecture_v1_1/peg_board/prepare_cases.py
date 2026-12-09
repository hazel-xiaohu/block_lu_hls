"""Stage flat inputs, independent golden lane words and parent tables for board tests."""
import csv
import hashlib
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "m9_peg_spatula_models"))
from validate_matrices import CASES, DATA, DIRECT, INPUT, ROOT, prepare_input


def main(out):
    out.mkdir(exist_ok=True, parents=True)
    with (CASES / "matrices.csv").open() as f:
        manifest = {r["id"]: r for r in csv.DictReader(f)}
    manifest["add20"] = dict(id="add20", n=2395, path="data1/add20/add20.mtx")
    rows = []
    for ident in ("M2", "add20", "M9"):
        dest = out / ident
        dest.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory() as tmp:
            flat = dest / "pb_flat.bin"
            gold = dest / "pb_gold.bin"
            if ident == "M9":
                shutil.copyfile(DATA / flat.name, flat)
                shutil.copyfile(DATA / gold.name, gold)
                blocks = INPUT / "M9.blocks.csv"
            else:
                image, blocks, template, raw, _, _ = prepare_input(manifest[ident], Path(tmp))
                subprocess.run([DIRECT, "network-compare", image, template, raw], check=True,
                               stdout=subprocess.DEVNULL)
                shutil.copyfile(image, flat)
                shutil.copyfile(raw, gold)
            hashes = [hashlib.sha256(p.read_bytes()).hexdigest() for p in (flat, gold)]
            if ident != "M9":
                archive = ROOT / "artifacts/architecture_v1_1/multi_matrix_residency" / ident
                expected = [l.split()[0] for l in (archive/"inputs.sha256").read_text().splitlines()[:2]]
                if hashes != expected:
                    raise ValueError(f"{ident}: input or golden differs from validated case")
            status = subprocess.check_output([sys.executable, CASES/"residual.py", flat, gold,
                                               "--map", blocks], text=True)
            if "status=PASS nonfinite_factors=0 " not in status:
                raise ValueError(status)
            (dest / "residual.log").write_text(status)
            subprocess.run([sys.executable, HERE.parent/"auto_residency/graph.py", flat],
                           cwd=dest, check=True)
            with flat.open("rb") as f:
                _, _, n, nb, _, _, _, parents, edges = struct.unpack("<9I", f.read(36))
            rows.append((ident, n, nb, parents, edges, gold.stat().st_size//8, *hashes))
    with (out/"manifest.csv").open("w") as f:
        w = csv.writer(f)
        w.writerow(("case","n","nb","parents","edges","golden_64bit_words","flat_sha256","gold_sha256"))
        w.writerows(rows)


if __name__ == "__main__":
    main(Path(sys.argv[1]).resolve())

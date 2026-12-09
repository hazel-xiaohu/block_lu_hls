"""Apply banked source reads to a working copy of the four-task PEG RTL."""
from pathlib import Path
import shutil
import subprocess
import sys

here = Path(__file__).resolve().parent
rtl = here.parent.parent
output = Path(sys.argv[1]).resolve()
output.mkdir(parents=True, exist_ok=True)
for src in (Path(sys.argv[2]), rtl/"peg_factors/panel_step.sv",
            rtl/"peg_gessm/gessm_step.sv", rtl/"peg_factors/peg_source_load.sv"):
    if src.resolve() != output/src.name:
        shutil.copyfile(src, output/src.name)
peg_patch = "peg_unified.patch" if "update_request_t" in (output/"peg.sv").read_text() else "peg_legacy.patch"
for name in ("banked.patch", peg_patch):
    subprocess.run(["patch", "-p1", "--batch", "--fuzz=0", "--no-backup-if-mismatch",
                "-i", str(here/name)], cwd=output, check=True)

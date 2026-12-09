#!/usr/bin/env bash
# After the integrated Vivado run: release.sh WORK DESTINATION
set -eo pipefail
src=$(cd "$(dirname "$0")" && pwd); root=$(realpath "$src/../../../..")
work=$(realpath "${1:?board build directory}"); dest=$(realpath -m "${2:?artifact directory}")
source /output/xilinx_compat/xilinx_compat.sh
source /output/x11_display/x11_env.sh
# XSCT's 2022.2 platform generator initializes SWT even in batch mode.
if [[ -z ${DISPLAY:-} && -S /tmp/.X11-unix/X99 ]]; then export DISPLAY=:99; fi
cd "$work"
test -s peg4_p15.xsa && test -s peg4_p15.bit && test -s system_routed.dcp
if ! rg -q '^All user specified timing constraints are met\.' system_timing.rpt; then
    echo "Routed design did not pass timing. See $work/system_timing.rpt" >&2
    exit 1
fi
for check in no_clock unconstrained_internal_endpoints; do
    rg -q "^([0-9]+\\.)? ?checking $check \\(0\\)$" system_timing.rpt || exit 1
done
python3 - <<'PY'
from zipfile import ZipFile
from pathlib import Path
import re
import xml.etree.ElementTree as ET
with ZipFile('peg4_p15.xsa') as f:
    bits=[p for p in f.namelist() if p.endswith('.bit')]
    assert len(bits)==1 and f.read(bits[0])==Path('peg4_p15.bit').read_bytes()
    handoffs=[ET.fromstring(f.read(p)) for p in f.namelist() if p.endswith('.hwh')]
    actual={float(x.attrib['VALUE']) for h in handoffs for x in h.iter('PARAMETER')
            if x.get('NAME')=='PSU__CRL_APB__PL0_REF_CTRL__ACT_FREQMHZ'}
    assert len(actual)==1, 'Missing or ambiguous PS clock in XSA'
    clock=actual.pop()
    match=re.search(r'^clk_pl_0\s+\{[^}]+\}\s+([\d.]+)\s+',Path('system_timing.rpt').read_text(),re.M)
    assert match and abs(float(match[1])-1000/clock)<0.005, 'PL clock differs between XSA and timing report'
    bases={int(x.get('BASEVALUE'),0) for h in handoffs for x in h.iter('MEMRANGE') if x.get('BASEVALUE')}
    assert {0xa0000000,0xa1000000}<=bases, 'Missing PS mailbox in XSA address map'
    print(f'PEG_BOARD_HANDOFF_PASS pl_mhz={clock:.6f} sta_period_ns={match[1]}')
PY
ws=$(mktemp -d "$work/platform.XXXXXXXX")
if ! timeout -k 10s 8m xsct -nodisp "$root/vitis_paged_w64/platform.tcl" "$work/peg4_p15.xsa" "$ws" >"$ws/bsp.log" 2>&1;then
    rg -q 'channel "tcfchan#0" closed' "$ws/bsp.log"
fi
platform="$ws/pb_paged_w64/export/pb_paged_w64"
test -s "$platform/pb_paged_w64.xpfm"
test -s "$platform/sw/pb_paged_w64/standalone_domain/bsplib/lib/libxilffs.a"
cmp "$work/peg4_p15.xsa" "$platform/hw/peg4_p15.xsa"
bash "$src/build_app.sh" "$platform/sw/pb_paged_w64/standalone_domain" "$work/peg4_p15.elf"
mkdir -p "$dest"
cp "$ws/bsp.log" "$platform/sw/pb_paged_w64/standalone_domain/bspinclude/include/xparameters.h" "$dest/"
cp peg4_p15.{xsa,bit,elf} peg4_p15.elf.layout.txt system_{area,timing,route,drc,capacity}.rpt "$dest/"
(cd "$dest" && sha256sum peg4_p15.{xsa,bit,elf} >SHA256SUMS && sha256sum -c SHA256SUMS)

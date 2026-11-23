"""Check four LU trajectories and fixed capacities on dense 4x4/8x8 workloads."""
import csv
import json
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def main():
    # An authoritative full-line return must not read the obsolete DDR copy.
    # A one-line shared store also exercises eviction followed by final flush.
    with tempfile.TemporaryDirectory(prefix="lu_full_line_return_") as tmp:
        source = Path(tmp) / "check.cpp"
        binary = Path(tmp) / "check"
        source.write_text(
            '#define main simulator_main\n'
            f'#include "{ROOT / "src/full_lu_inplace_lru.cpp"}"\n'
            '#undef main\n#include <cassert>\n'
            'int main() { ExactLru s(3, 1);\n'
            's.touch(0, AccessKind::LSource, false);\n'
            's.touch(0, AccessKind::LSource, false); assert(s.stats().reads() == 1);\n'
            's.touch(1, AccessKind::USource, false);\n'
            's.touch(0, AccessKind::MacTarget, true, false);\n'
            'assert(s.stats().reads() == 2 && s.contains(0));\n'
            's.touch(2, AccessKind::LSource, false);\n'
            'assert(s.stats().reads() == 3 && s.stats().writebacks == 1);\n'
            's.touch(1, AccessKind::DivTarget, true, false); s.flush();\n'
            'assert(s.stats().reads() == 3 && s.stats().writebacks == 2);\n'
            's.flush(); assert(s.stats().writebacks == 2); }\n')
        subprocess.run(['g++', '-std=c++17', '-pthread', str(source), '-o', str(binary)], check=True)
        subprocess.run([str(binary)], check=True)
    for line_bytes in (32, 64):
        with tempfile.TemporaryDirectory(prefix="lu_hierarchy_") as tmp:
            out = Path(tmp)
            subprocess.run([
                str(ROOT / "build/full_lu_inplace_lru"),
                str(ROOT / "tests/synthetic_full_lu_after_symbolic.mtx"),
                "2", "2", "64,128", str(out), str(line_bytes), "OC,SN,SL,BRJ",
            ], check=True)
            report = json.loads((out / "full_lu_inplace_report.json").read_text())
            assert report["macs"] == 14 and report["divisions"] == 6
            assert report["event_multisets_identical"] and report["address_sets_identical"]
            audit = list(csv.DictReader((out / "full_lu_inplace_event_audit.csv").open()))
            assert len(audit) == 4
            assert all(int(r["unique_events"]) == 20 and int(r["duplicate_events"]) == 0 for r in audit)
            rows = list(csv.DictReader((out / "full_lu_hierarchy_traffic.csv").open()))
            assert len(rows) == 8 and {r["method"] for r in rows} == {"OC", "SN", "SL", "BRJ"}
            assert any(int(r["split_tasks"]) > 0 for r in rows)
            for r in rows:
                assert r["status"] == "ok"
                assert int(r["input_batches"]) >= int(r["staging_tasks"])
                assert int(r["ddr_reload_bytes"]) == int(r["ddr_to_shared_bytes"]) - 128
                assert (int(r["split_tasks"]) > 0) == (int(r["local_capacity_required_bytes"]) > int(r["shared_capacity_bytes"]))
                assert int(r["local_to_pe_bytes"]) == (3 * 14 + 2 * 6) * 8
                assert int(r["pe_to_local_bytes"]) == (14 + 6) * 8
                assert int(r["ddr_shared_traffic_bytes"]) == int(r["ddr_to_shared_bytes"]) + int(r["shared_to_ddr_bytes"])
                if int(r["shared_capacity_bytes"]) == 128:
                    # All 16 eight-byte records fit: each line read once and
                    # each dirty line committed once, despite repeated use.
                    assert int(r["ddr_to_shared_bytes"]) == 128
                    assert int(r["shared_to_ddr_bytes"]) == 128
    # Dense 8x8: 140 MACs, 28 divisions. Force local spills while keeping
    # each scalar event intact; shared can be as small as one transfer line.
    for line_bytes in (32, 64):
        with tempfile.TemporaryDirectory(prefix="lu_fixed_total_") as tmp:
            out = Path(tmp)
            matrix = out / 'dense8_symbolic.mtx'
            matrix.write_text('%%MatrixMarket matrix coordinate pattern general\n8 8 64\n' +
                              ''.join(f'{i} {j}\n' for i in range(1,9) for j in range(1,9)))
            local = 3 * line_bytes
            totals = (4 * line_bytes, 512)
            command = [str(ROOT / 'build/full_lu_inplace_lru'), str(matrix), '4', '4',
                       ','.join(map(str,totals)), str(out), str(line_bytes), 'OC,SN,SL,BRJ', str(local)]
            subprocess.run(command, check=True)
            report = json.loads((out/'full_lu_inplace_report.json').read_text())
            assert report['hierarchy_schema'] == 'full-lu-fixed-total-v3'
            assert report['fixed_total_capacity'] and report['local_budget_bytes'] == local
            assert report['macs'] == 140 and report['divisions'] == 28
            rows = list(csv.DictReader((out/'full_lu_hierarchy_traffic.csv').open()))
            assert len(rows) == 8 and any(int(r['local_split_tasks']) > 0 for r in rows)
            for r in rows:
                assert r['status'] == 'ok'
                assert int(r['local_budget_bytes']) == local
                assert int(r['local_capacity_required_bytes']) <= local
                assert int(r['shared_capacity_bytes']) + local == int(r['total_capacity_bytes']) == int(r['cache_capacity_bytes'])
                assert int(r['local_chunks']) == int(r['staging_tasks']) + int(r['local_capacity_flushes'])
                assert int(r['local_to_pe_bytes']) == (3*140+2*28)*8
                assert int(r['pe_to_local_bytes']) == (140+28)*8
                assert int(r['ddr_shared_traffic_bytes']) == int(r['ddr_to_shared_bytes']) + int(r['shared_to_ddr_bytes'])
                assert int(r['ddr_reload_bytes']) == int(r['ddr_to_shared_bytes']) - 512
            cache = list(csv.DictReader((out/'full_lu_inplace_cache_traffic.csv').open()))
            assert all(int(r['data_bytes']) == 1024 for r in cache if int(r['capacity_bytes']) == 512)
            # Reject a local budget that cannot hold one complete MAC.
            bad = subprocess.run(command[:-1] + [str(line_bytes)], capture_output=True)
            assert bad.returncode != 0 and b'at least three lines' in bad.stderr
    print("FULL_LU_HIERARCHY_TEST_PASS")


if __name__ == "__main__":
    main()

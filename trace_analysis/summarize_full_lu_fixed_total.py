#!/usr/bin/env python3
"""Validate and compare equal-total cache/shared+local replay outputs."""
import argparse
import csv
import json
from pathlib import Path


def rows(path):
    with path.open(newline="") as f:
        return list(csv.DictReader(f))


def require(condition, message):
    if not condition:
        raise ValueError(message)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--baseline", type=Path,
                        help="Optional prior replay: require identical cache rows and event audits")
    args = parser.parse_args()
    out = args.output
    report = json.loads((out / "full_lu_inplace_report.json").read_text())
    require(report["hierarchy_schema"] == "full-lu-fixed-total-v3", "requires fixed-total v3")
    require(report["fixed_total_capacity"], "fixed total disabled")
    require(report["event_multisets_identical"] and report["address_sets_identical"], "audit failed")
    local = report["local_budget_bytes"]
    require(local > 0, "local budget must be positive")
    hierarchy = rows(out / "full_lu_hierarchy_traffic.csv")
    cache_rows = rows(out / "full_lu_inplace_cache_traffic.csv")
    audit = rows(out / "full_lu_inplace_event_audit.csv")
    cache = {(r["method"], int(r["capacity_bytes"])): r for r in cache_rows}
    methods = ("OC", "SN", "SL", "BRJ")
    require({r["method"] for r in hierarchy} == set(methods), "expected four methods")
    capacities = sorted({int(r["total_capacity_bytes"]) for r in hierarchy})
    require(len(hierarchy) == len(capacities) * 4 == len(cache), "incomplete capacity scan")
    events = report["macs"] + report["divisions"]
    for r in audit:
        require(int(r["unique_events"]) == events and int(r["duplicate_events"]) == 0,
                "event coverage failed")
    stable = {}
    comparison = []
    keys = set()
    for r in hierarchy:
        n = lambda key: int(r[key])
        total = n("total_capacity_bytes")
        key = (r["method"], total)
        require(key not in keys, "duplicate hierarchy row")
        keys.add(key)
        require(r["status"] == "ok", "non-numeric hierarchy result")
        require(n("local_budget_bytes") == local, "unequal local budgets")
        require(n("shared_capacity_bytes") + local == total == n("cache_capacity_bytes"),
                "capacity conservation failed")
        require(n("local_capacity_required_bytes") <= local, "local budget exceeded")
        require(n("local_chunks") == n("staging_tasks") + n("local_capacity_flushes"),
                "local chunk accounting failed")
        chunk_counts = tuple(n(k) for k in ("local_chunks", "local_capacity_flushes",
                                          "local_split_tasks", "staging_tasks",
                                          "shared_to_local_bytes", "local_to_shared_bytes"))
        require(stable.setdefault(r["method"], chunk_counts) == chunk_counts,
                "local chunking unexpectedly depends on shared capacity")
        require(n("local_to_pe_bytes") == (3 * report["macs"] + 2 * report["divisions"]) * 8,
                "PE read accounting failed")
        require(n("pe_to_local_bytes") == events * 8, "PE write accounting failed")
        traffic = n("ddr_shared_traffic_bytes")
        require(traffic == n("ddr_to_shared_bytes") + n("shared_to_ddr_bytes"), "DDR sum failed")
        require(n("ddr_reload_bytes") == n("ddr_to_shared_bytes") -
                report["unique_read_lines"] * n("transfer_bytes"), "reload accounting failed")
        c = cache[(r["trajectory"], total)]
        cache_bytes = int(c["data_bytes"])
        comparison.append(dict(method=r["method"], total_capacity_bytes=total,
                               shared_capacity_bytes=n("shared_capacity_bytes"), local_budget_bytes=local,
                               cache_ddr_bytes=cache_bytes, hierarchy_ddr_bytes=traffic,
                               cache_ddr_mib=cache_bytes / 2**20, hierarchy_ddr_mib=traffic / 2**20,
                               hierarchy_reduction_percent=100 * (1 - traffic / cache_bytes),
                               local_peak_bytes=n("local_capacity_required_bytes"),
                               local_chunks=n("local_chunks"), local_split_tasks=n("local_split_tasks")))
    if args.baseline:
        old_cache = rows(args.baseline / "full_lu_inplace_cache_traffic.csv")
        require(cache_rows == old_cache, "cache baseline changed")
        clean = lambda data: [{k: v for k, v in r.items() if k != "elapsed_seconds"} for r in data]
        require(clean(audit) == clean(rows(args.baseline / "full_lu_inplace_event_audit.csv")),
                "event audit changed")
    with (out / "fixed_total_comparison.csv").open("w", newline="") as f:
        writer = csv.DictWriter(f, fieldnames=list(comparison[0]))
        writer.writeheader()
        writer.writerows(comparison)
    validation = dict(status="pass", hierarchy_schema=report["hierarchy_schema"],
                      rows=len(hierarchy), methods=list(methods), total_capacities_bytes=capacities,
                      local_budget_bytes=local, events_per_method=events,
                      cache_and_event_baseline_identical=bool(args.baseline),
                      baseline=str(args.baseline) if args.baseline else None)
    (out / "replay_validation.json").write_text(json.dumps(validation, indent=2) + "\n")
    print("Total KiB | " + " | ".join(f"{m} cache -> hierarchy MiB" for m in methods))
    for total in capacities:
        data = {r["method"]: r for r in comparison if r["total_capacity_bytes"] == total}
        print(f"{total / 1024:9g} | " + " | ".join(
            f"{data[m]['cache_ddr_mib']:.2f} -> {data[m]['hierarchy_ddr_mib']:.2f}"
            for m in methods))
    print("FIXED_TOTAL_REPLAY_VALIDATION_PASS")


if __name__ == "__main__":
    main()

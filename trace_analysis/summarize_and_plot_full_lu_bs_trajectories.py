#!/usr/bin/env python3
"""Aggregate and plot complete-LU OC/SN/SL/BRJ data across B=S sizes."""

from __future__ import annotations

import csv
from pathlib import Path

import matplotlib.pyplot as plt


ROOT = Path(__file__).resolve().parent
OUTPUT_DIR = ROOT / "outputs/full_lu_bs_trajectory_comparison"
METHODS = ("OC", "SN", "SL", "BRJ")
METHOD_NAMES = {
    "operation-column-order": "OC",
    "segment-native": "SN",
    "segment-l-affinity": "SL",
    "block-kij-jki-inner": "BRJ",
}
METHOD_COLORS = {"OC": "#1f77b4", "SN": "#ff7f0e", "SL": "#2ca02c", "BRJ": "#d62728"}
METHOD_MARKERS = {"OC": "o", "SN": "s", "SL": "^", "BRJ": "D"}
BS_COLORS = {256: "#1f77b4", 512: "#ff7f0e", 1024: "#2ca02c"}
BS_MARKERS = {256: "o", 512: "s", 1024: "^"}


INPUTS = {
    (256, 32): ROOT / "outputs/full_lu_inplace_b256_four_traces_v1_line32/full_lu_inplace_cache_traffic.csv",
    (256, 64): ROOT / "outputs/full_lu_inplace_b256_four_traces_v1_line64/full_lu_inplace_cache_traffic.csv",
    (512, 32): ROOT / "outputs/full_lu_inplace_b512_line32_four_traces_v1/full_lu_inplace_cache_traffic.csv",
    (512, 64): ROOT / "outputs/full_lu_inplace_b512_eight_traces_v4/full_lu_inplace_cache_traffic.csv",
    (1024, 32): ROOT / "outputs/full_lu_inplace_b1024_four_traces_v1_line32/full_lu_inplace_cache_traffic.csv",
    (1024, 64): ROOT / "outputs/full_lu_inplace_b1024_four_traces_v1_line64/full_lu_inplace_cache_traffic.csv",
}


def read_rows(block_size: int, line_bytes: int, source: Path) -> list[dict[str, object]]:
    with source.open(newline="", encoding="utf-8") as handle:
        source_rows = list(csv.DictReader(handle))
    rows = []
    for source_row in source_rows:
        method = METHOD_NAMES.get(source_row["method"])
        if method is None:
            continue
        capacity_bytes = int(source_row["capacity_bytes"])
        rows.append({
            "block_size": block_size,
            "segment_height": block_size,
            "cache_line_bytes": line_bytes,
            "capacity_bytes": capacity_bytes,
            "capacity_mib": capacity_bytes / 2**20,
            "method": method,
            "data_gib": int(source_row["data_bytes"]) / 2**30,
            "traffic_amplification": float(source_row["traffic_amplification"]),
            "tasks": int(source_row["tasks"]),
            "dependencies": int(source_row["dependencies"]),
            "metadata_bytes": int(source_row["metadata_bytes"]),
            "event_count": int(source_row["macs"]) + int(source_row["divisions"]),
        })
    expected = {(capacity, method) for capacity in {row["capacity_bytes"] for row in rows} for method in METHODS}
    actual = {(row["capacity_bytes"], row["method"]) for row in rows}
    if actual != expected:
        raise ValueError(f"missing method/capacity records in {source}")
    return rows


def capacity_label(capacity_bytes: int) -> str:
    if capacity_bytes < 2**20:
        return f"{capacity_bytes // 2**10} KiB"
    return f"{capacity_bytes // 2**20} MiB"


def write_aggregate(rows: list[dict[str, object]]) -> Path:
    output = OUTPUT_DIR / "full_lu_oc_sn_sl_brj_bs_traffic.csv"
    fields = [
        "block_size", "segment_height", "cache_line_bytes", "capacity_bytes", "capacity_mib",
        "method", "data_gib", "traffic_amplification", "tasks", "dependencies",
        "metadata_bytes", "event_count",
    ]
    with output.open("w", newline="", encoding="utf-8") as handle:
        writer = csv.DictWriter(handle, fieldnames=fields, lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)
    return output


def write_markdown_tables(rows: list[dict[str, object]]) -> Path:
    output = OUTPUT_DIR / "complete_lu_bs_traffic_tables.md"
    lines = [
        "# Complete-LU OC/SN/SL/BRJ traffic tables across B=S",
        "",
        "单位：GiB。每个表中的三列分别对应 B=S=256、512、1024。",
        "",
    ]
    capacities = sorted({int(row["capacity_bytes"]) for row in rows})
    for line_bytes in (32, 64):
        lines.extend([
            f"## Cache line = {line_bytes} B",
            "",
            "| Cache capacity | Method | B=S=256 | B=S=512 | B=S=1024 |",
            "|---:|:---:|---:|---:|---:|",
        ])
        for capacity in capacities:
            label = capacity_label(capacity)
            for method in METHODS:
                values = {
                    int(row["block_size"]): float(row["data_gib"])
                    for row in rows
                    if int(row["cache_line_bytes"]) == line_bytes
                    and int(row["capacity_bytes"]) == capacity
                    and row["method"] == method
                }
                lines.append(
                    f"| {label} | {method} | {values[256]:.6f} | {values[512]:.6f} | {values[1024]:.6f} |"
                )
        lines.append("")
    output.write_text("\n".join(lines), encoding="utf-8")
    return output


def plot_bs_facets(rows: list[dict[str, object]]) -> None:
    capacities = sorted({int(row["capacity_bytes"]) for row in rows})
    x = list(range(len(capacities)))
    labels = [capacity_label(capacity) for capacity in capacities]
    fig, axes = plt.subplots(2, 3, figsize=(16, 8.8), sharex=True, sharey=True)
    for row_index, line_bytes in enumerate((32, 64)):
        for column, block_size in enumerate((256, 512, 1024)):
            axis = axes[row_index][column]
            for method in METHODS:
                points = sorted(
                    (int(item["capacity_bytes"]), float(item["data_gib"]))
                    for item in rows
                    if item["block_size"] == block_size
                    and item["cache_line_bytes"] == line_bytes
                    and item["method"] == method
                )
                axis.plot(
                    x,
                    [value for _, value in points],
                    color=METHOD_COLORS[method], marker=METHOD_MARKERS[method],
                    linewidth=1.6, markersize=4.5, label=method,
                )
            axis.set_yscale("log")
            axis.grid(True, which="major", linestyle=":", alpha=0.55)
            axis.grid(True, which="minor", linestyle=":", alpha=0.22)
            axis.set_axisbelow(True)
            axis.set_title(f"B = S = {block_size}, cache line = {line_bytes} B")
            axis.set_xticks(x, labels, rotation=35, ha="right")
            axis.set_xlabel("Cache capacity")
            if column == 0:
                axis.set_ylabel("Data traffic (GiB, log scale)")
    handles, legend_labels = axes[0][0].get_legend_handles_labels()
    fig.legend(handles, legend_labels, loc="upper center", ncol=4, frameon=False, bbox_to_anchor=(0.5, 1.0))
    fig.suptitle("Complete LU: OC / SN / SL / BRJ across B = S", y=1.035, fontsize=14)
    fig.tight_layout(rect=(0, 0, 1, 0.96))
    fig.savefig(OUTPUT_DIR / "complete_lu_bs_trajectory_facets.png", dpi=240, bbox_inches="tight")
    fig.savefig(OUTPUT_DIR / "complete_lu_bs_trajectory_facets.pdf", bbox_inches="tight")
    plt.close(fig)


def plot_bs_by_method(rows: list[dict[str, object]]) -> None:
    capacities = sorted({int(row["capacity_bytes"]) for row in rows})
    x = list(range(len(capacities)))
    labels = [capacity_label(capacity) for capacity in capacities]
    fig, axes = plt.subplots(1, 2, figsize=(14.5, 5.2), sharey=True)
    for axis, line_bytes in zip(axes, (32, 64)):
        for method in METHODS:
            for block_size in (256, 512, 1024):
                points = sorted(
                    (int(item["capacity_bytes"]), float(item["data_gib"]))
                    for item in rows
                    if item["block_size"] == block_size
                    and item["cache_line_bytes"] == line_bytes
                    and item["method"] == method
                )
                axis.plot(
                    x,
                    [value for _, value in points],
                    color=BS_COLORS[block_size], marker=BS_MARKERS[block_size],
                    linewidth=1.3, markersize=4, alpha=0.86,
                    linestyle={"OC": "-", "SN": "--", "SL": ":", "BRJ": "-."}[method],
                    label=f"{method}, B=S={block_size}",
                )
        axis.set_yscale("log")
        axis.grid(True, which="major", linestyle=":", alpha=0.55)
        axis.grid(True, which="minor", linestyle=":", alpha=0.22)
        axis.set_axisbelow(True)
        axis.set_xticks(x, labels, rotation=35, ha="right")
        axis.set_xlabel("Cache capacity")
        axis.set_title(f"Cache line = {line_bytes} B")
    axes[0].set_ylabel("Data traffic (GiB, log scale)")
    handles, legend_labels = axes[0].get_legend_handles_labels()
    fig.legend(handles, legend_labels, loc="upper center", ncol=4, frameon=False, bbox_to_anchor=(0.5, 1.16))
    fig.suptitle("Complete LU: impact of B = S on each trajectory", y=1.23, fontsize=14)
    fig.tight_layout(rect=(0, 0, 1, 0.92))
    fig.savefig(OUTPUT_DIR / "complete_lu_bs_trajectory_by_method.png", dpi=240, bbox_inches="tight")
    fig.savefig(OUTPUT_DIR / "complete_lu_bs_trajectory_by_method.pdf", bbox_inches="tight")
    plt.close(fig)


def main() -> None:
    OUTPUT_DIR.mkdir(parents=True, exist_ok=True)
    all_rows: list[dict[str, object]] = []
    for (block_size, line_bytes), source in INPUTS.items():
        if not source.exists():
            raise FileNotFoundError(source)
        all_rows.extend(read_rows(block_size, line_bytes, source))
    aggregate = write_aggregate(all_rows)
    tables = write_markdown_tables(all_rows)
    plot_bs_facets(all_rows)
    plot_bs_by_method(all_rows)
    print(f"rows={len(all_rows)}")
    print(f"aggregate={aggregate}")
    print(f"tables={tables}")
    print(f"output_dir={OUTPUT_DIR}")


if __name__ == "__main__":
    main()

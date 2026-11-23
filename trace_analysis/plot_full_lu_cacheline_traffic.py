#!/usr/bin/env python3
"""Plot complete-LU traffic versus cache capacity for 32-B and 64-B lines."""

from __future__ import annotations

import csv
from pathlib import Path

import matplotlib.pyplot as plt


METHODS = ("OC", "SN", "SL", "BRJ")
COLORS = {
    "OC": "#1f77b4",
    "SN": "#ff7f0e",
    "SL": "#2ca02c",
    "BRJ": "#d62728",
}
MARKERS = {
    "OC": "o",
    "SN": "s",
    "SL": "^",
    "BRJ": "D",
}


def load_rows(source: Path) -> list[dict[str, str]]:
    with source.open(newline="", encoding="utf-8") as handle:
        return list(csv.DictReader(handle))


def plot_panel(axis, rows: list[dict[str, str]], line_bytes: int) -> None:
    capacity_labels = []
    capacity_values = []
    for row in rows:
        if row["capacity_bytes"] not in capacity_values:
            capacity_values.append(row["capacity_bytes"])
            capacity_labels.append(row["capacity_label"])

    x_positions = list(range(len(capacity_values)))
    for method in METHODS:
        points = {
            row["capacity_bytes"]: float(row[f"data_gib_{line_bytes}"])
            for row in rows
            if row["method"] == method
        }
        values = [points[capacity] for capacity in capacity_values]
        axis.plot(
            x_positions,
            values,
            color=COLORS[method],
            marker=MARKERS[method],
            linewidth=1.8,
            markersize=5,
            label=method,
        )

    axis.set_yscale("log")
    axis.set_xticks(x_positions, capacity_labels, rotation=35, ha="right")
    axis.set_xlabel("Cache capacity")
    axis.set_ylabel("Total data traffic (GiB)")
    axis.set_title(f"Cache line = {line_bytes} B")
    axis.grid(True, which="major", linestyle=":", linewidth=0.8, alpha=0.55)
    axis.grid(True, which="minor", linestyle=":", linewidth=0.5, alpha=0.25)
    axis.set_axisbelow(True)


def main() -> None:
    root = Path(__file__).resolve().parent
    source = root / "outputs/full_lu_inplace_b512_line32_four_traces_v1/line32_four_trajectory_traffic.csv"
    output_dir = root / "outputs/full_lu_cacheline_traffic"
    output_dir.mkdir(parents=True, exist_ok=True)

    rows = load_rows(source)
    if {row["method"] for row in rows} != set(METHODS):
        raise ValueError("Input CSV does not contain exactly the expected four trajectories")

    fig, axes = plt.subplots(1, 2, figsize=(14.2, 5.1), sharey=True)
    for axis, line_bytes in zip(axes, (32, 64)):
        plot_panel(axis, rows, line_bytes)

    handles, labels = axes[0].get_legend_handles_labels()
    fig.legend(handles, labels, loc="upper center", ncol=4, frameon=False, bbox_to_anchor=(0.5, 1.02))
    fig.suptitle("Complete LU: cache-capacity-dependent data traffic", y=1.08, fontsize=14)
    fig.tight_layout()
    fig.savefig(output_dir / "complete_lu_cacheline_traffic.png", dpi=240, bbox_inches="tight")
    fig.savefig(output_dir / "complete_lu_cacheline_traffic.pdf", bbox_inches="tight")
    plt.close(fig)

    for line_bytes in (32, 64):
        fig, axis = plt.subplots(figsize=(7.4, 5.0))
        plot_panel(axis, rows, line_bytes)
        axis.legend(ncol=4, frameon=False, loc="best")
        fig.tight_layout()
        fig.savefig(output_dir / f"complete_lu_cacheline_{line_bytes}B_traffic.png", dpi=240, bbox_inches="tight")
        plt.close(fig)

    print(f"source={source}")
    print(f"output_dir={output_dir}")


if __name__ == "__main__":
    main()

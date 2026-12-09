"""Estimate PEG compute and common adapter service cycles from GID 284 XSim."""

import math
import numpy as np
from scipy.optimize import nnls


def features(tile, stage):
    if stage == "run":
        if tile.op in (0, 2):
            return [1, tile.bank_waves, tile.active_groups, tile.scale_groups,
                    tile.nonempty_cols, tile.rows]
        return [1, tile.bank_waves, tile.active_groups, tile.requests, tile.nonempty_cols]
    if stage == "load":
        return [1, tile.read_beats, tile.nonempty_cols, int(tile.read_beats == 1033)]
    return [1, tile.write_beats, tile.nonempty_cols, int(tile.first_output_beats == 1033)]


def fit_stages(tiles, profile):
    """Per-opcode, column-scaled nonnegative least squares; source service is separate."""
    if len(tiles) != len(profile) or len(tiles) != 96:
        raise ValueError("Expected the 96 GID 284 calibration tiles")
    for tile, row in zip(tiles, profile):
        if (tile.op, tile.rows, tile.cols, tile.nonzero) != tuple(
            int(row[field]) for field in ("kind", "rows", "cols", "lanes")
        ):
            raise ValueError("Calibration trace does not match M9 replay")
    coefficients = {}
    for stage in ("run", "load", "store"):
        for opcode in range(4):
            x, y = [], []
            for tile, row in zip(tiles, profile):
                if tile.op != opcode:
                    continue
                if stage == "load" and int(row["target_r"]) == 0:
                    continue
                if stage == "store" and int(row["target_w"]) == 0:
                    continue
                x.append(features(tile, stage))
                y.append(int(row[stage]) - (int(row["source_wait"]) if stage == "run" else 0))
            x = np.asarray(x, dtype=float)
            norm = np.maximum(np.linalg.norm(x, axis=0), 1)
            width = x.shape[1]
            design = np.vstack([x / norm, 1e-4 * np.eye(width)])
            coefficients[stage, opcode] = nnls(design, np.r_[y, np.zeros(width)])[0] / norm
    return coefficients


def estimate(tile, stage, coefficients):
    return max(1, round(np.dot(features(tile, stage), coefficients[stage, tile.op])))


def group_service(tiles, coefficients):
    first, last = tiles[0], tiles[-1]
    def adapter(tile, stage, beats):
        return max(estimate(tile, stage, coefficients), beats + 4 * math.ceil(beats / 16))
    load = adapter(first, "load", first.read_beats)
    store = adapter(last, "store", last.write_beats)
    source = sum(8 * tile.requests + 2 * tile.source_beats for tile in tiles)
    compute = sum(max(math.ceil(tile.issued / 16), estimate(tile, "run", coefficients))
                  for tile in tiles)
    return load, source, compute, store

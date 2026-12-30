# SPDX-License-Identifier: GPL-3.0-or-later
"""Numbers per point: noise, scanned heights and smooth steps. Needs numpy and scipy, not Blender."""

import math
import os
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass

import numpy as np
from scipy.ndimage import map_coordinates

NOISE_LATTICE = np.random.default_rng(5).uniform(-1.0, 1.0, (64, 64, 64)).astype(np.float32)


THREADS = ThreadPoolExecutor(os.cpu_count())


def noise(positions, feature_size_m, octaves=4, gain=0.5, ridged=False, seed=0):
    """About -1 to 1. A feature size per axis stretches the noise, as wood grain needs."""
    slices = np.array_split(positions, os.cpu_count())
    parts = THREADS.map(lambda part: _noise(part, feature_size_m, octaves, gain, ridged, seed), slices)
    return np.concatenate(list(parts))


def _noise(positions, feature_size_m, octaves, gain, ridged, seed):
    total = np.zeros(len(positions))
    amplitude = 1.0
    amplitude_sum = 0.0
    feature_size = np.asarray(feature_size_m, np.float64)
    for octave in range(octaves):
        cell = positions / feature_size * 2.0**octave + 17.3 * seed + 5.1 * octave
        corner = np.floor(cell)
        blend = cell - corner
        smooth = corner + blend * blend * (3.0 - 2.0 * blend)
        values = map_coordinates(NOISE_LATTICE, smooth.T, order=1, mode="grid-wrap")
        total += amplitude * ((1.0 - 2.0 * np.abs(values)) if ridged else values)
        amplitude_sum += amplitude
        amplitude *= gain
    return total / amplitude_sum


def smooth_step(values, start, end):
    """0 at `start`, 1 at `end`; a start above the end falls instead of rising."""
    blend = np.clip((values - start) / (end - start), 0.0, 1.0)
    return blend * blend * (3.0 - 2.0 * blend)


def angle_between(angles, reference):
    """The signed way from `reference` to `angles`, -pi to pi."""
    return (angles - reference + math.pi) % (2.0 * math.pi) - math.pi


@dataclass(frozen=True)
class HeightMap:
    """A scanned height, -1 to 1, that repeats every `size_m` meters."""

    values: np.ndarray
    size_m: float

    def sample(self, across_m, up_m):
        rows, columns = self.values.shape
        places = [(up_m / self.size_m * rows) % rows, (across_m / self.size_m * columns) % columns]
        return map_coordinates(self.values, places, order=1, mode="grid-wrap")


def normalized_height(values, size_m):
    """Without the few extreme texels of a scan, which would flatten the rest."""
    low, high = np.percentile(values, (1, 99))
    return HeightMap(np.clip((values - low) / (high - low), 0.0, 1.0) * 2.0 - 1.0, size_m)

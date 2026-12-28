"""Moving air in a box that wraps around. Lengths are in widths of the box; arrays are indexed [depth, up, right]."""

import math
import os

import numpy as np
import scipy.fft
from numba import njit, prange

WORKERS = os.cpu_count() or 1
VELOCITY_LOSS_PER_SEC = 0.25


@njit(inline="always")
def sample(field, z, y, x):
    """The field between its cells and the lowest and highest of the 8 cells around the point; the box wraps."""
    deep, high_cells, wide = field.shape
    z0, y0, x0 = int(np.floor(z)), int(np.floor(y)), int(np.floor(x))
    a, b, c = z - z0, y - y0, x - x0
    z0, y0, x0 = z0 % deep, y0 % high_cells, x0 % wide
    z1, y1, x1 = (z0 + 1) % deep, (y0 + 1) % high_cells, (x0 + 1) % wide
    v000, v001, v010, v011 = field[z0, y0, x0], field[z0, y0, x1], field[z0, y1, x0], field[z0, y1, x1]
    v100, v101, v110, v111 = field[z1, y0, x0], field[z1, y0, x1], field[z1, y1, x0], field[z1, y1, x1]
    near = (v000 * (1 - c) + v001 * c) * (1 - b) + (v010 * (1 - c) + v011 * c) * b
    far = (v100 * (1 - c) + v101 * c) * (1 - b) + (v110 * (1 - c) + v111 * c) * b
    low = min(v000, v001, v010, v011, v100, v101, v110, v111)
    high = max(v000, v001, v010, v011, v100, v101, v110, v111)
    return near * (1 - a) + far * a, low, high


@njit(parallel=True, fastmath=True)
def trace_paths(u, v, w, scale):
    """How many cells the air in each cell came along during one step (midpoint rule)."""
    deep, high, wide = u.shape
    path = np.empty((3, deep, high, wide), np.float32)
    for z in prange(deep):
        for y in range(high):
            for x in range(wide):
                half = 0.5 * scale
                at_z, at_y, at_x = z - half * w[z, y, x], y - half * v[z, y, x], x - half * u[z, y, x]
                path[0, z, y, x] = scale * sample(w, at_z, at_y, at_x)[0]
                path[1, z, y, x] = scale * sample(v, at_z, at_y, at_x)[0]
                path[2, z, y, x] = scale * sample(u, at_z, at_y, at_x)[0]
    return path


@njit(parallel=True, fastmath=True)
def advect(field, path):
    """MacCormack advection, falling back to the plain sample where the correction overshoots."""
    deep, high_cells, wide = field.shape
    moved = np.empty_like(field)
    out = np.empty_like(field)
    for z in prange(deep):
        for y in range(high_cells):
            for x in range(wide):
                moved[z, y, x] = sample(field, z - path[0, z, y, x], y - path[1, z, y, x], x - path[2, z, y, x])[0]
    for z in prange(deep):
        for y in range(high_cells):
            for x in range(wide):
                dz, dy, dx = path[0, z, y, x], path[1, z, y, x], path[2, z, y, x]
                plain, low, high = sample(field, z - dz, y - dy, x - dx)
                back = sample(moved, z + dz, y + dy, x + dx)[0]
                corrected = plain + 0.45 * (field[z, y, x] - back)
                out[z, y, x] = corrected if low <= corrected <= high else plain
    return out


@njit(parallel=True, fastmath=True)
def boost_vorticity(u, v, w, curl, density, strength):
    """Vorticity confinement: gives back the small swirls the grid smooths away."""
    deep, high, wide = u.shape
    size = np.empty_like(u)
    for z in prange(deep):
        for y in range(high):
            for x in range(wide):
                size[z, y, x] = np.sqrt(curl[0, z, y, x] ** 2 + curl[1, z, y, x] ** 2 + curl[2, z, y, x] ** 2)
    for z in prange(deep):
        for y in range(high):
            for x in range(wide):
                gx = size[z, y, (x + 1) % wide] - size[z, y, (x - 1) % wide]
                gy = size[z, (y + 1) % high, x] - size[z, (y - 1) % high, x]
                gz = size[(z + 1) % deep, y, x] - size[(z - 1) % deep, y, x]
                push = strength * min(density[z, y, x] * 4.0, 1.0) / (np.sqrt(gx * gx + gy * gy + gz * gz) + 1e-5)
                cx, cy, cz = curl[0, z, y, x], curl[1, z, y, x], curl[2, z, y, x]
                u[z, y, x] += push * (gy * cz - gz * cy)
                v[z, y, x] += push * (gz * cx - gx * cz)
                w[z, y, x] += push * (gx * cy - gy * cx)


class Box:
    """The grid, `height` times as tall as it is wide and deep, and its Fourier transforms."""

    def __init__(self, cells, seed, height=1):
        self.cells = cells
        self.shape = (cells, cells * height, cells)
        self.random = np.random.default_rng(seed)
        full = (np.fft.fftfreq(cells) * 2 * np.pi).astype(np.float32)
        full_up = (np.fft.fftfreq(cells * height) * 2 * np.pi).astype(np.float32)
        half = (np.fft.rfftfreq(cells) * 2 * np.pi).astype(np.float32)
        self.wave = (half[None, None, :], full_up[None, :, None], full[:, None, None])
        self.wave_squared = sum(axis**2 for axis in self.wave)
        self.wave_squared[0, 0, 0] = 1.0
        self.smoothing = np.exp(-8.0 * sum((np.abs(axis) / np.pi) ** 10 for axis in self.wave)).astype(np.float32)
        line = ((np.arange(cells) + 0.5) / cells - 0.5).astype(np.float32)
        up = ((np.arange(cells * height) + 0.5) / cells - 0.5 * height).astype(np.float32)
        self.place = (line[None, None, :], up[None, :, None], line[:, None, None])

    def forward(self, field):
        return scipy.fft.rfftn(field, workers=WORKERS)

    def backward(self, spectrum):
        return scipy.fft.irfftn(spectrum, s=self.shape, workers=WORKERS).astype(np.float32)

    def noise(self, low, high, falloff):
        """Random field whose swells are 1/low to 1/high of the box wide, with a standard deviation of 1."""
        spectrum = self.forward(self.random.standard_normal(self.shape).astype(np.float32))
        cycles = np.sqrt(self.wave_squared) * self.cells / (2 * np.pi)
        spectrum *= np.where((cycles >= low) & (cycles <= high), (cycles + 1e-3) ** falloff, 0.0)
        field = self.backward(spectrum)
        return field / field.std()

    def make_incompressible(self, velocity, expansion=None):
        """The part of the velocity that neither piles air up nor thins it out, and that part's curl. `expansion` is how
        much each cell swells per second, for burning gas."""
        kx, ky, kz = self.wave
        u, v, w = (self.forward(part) for part in velocity)
        gather = kx * u + ky * v + kz * w
        if expansion is not None:
            gather = gather + 1j * self.forward(expansion / self.cells)
        gather = gather / self.wave_squared
        u, v, w = ((part - k * gather) * self.smoothing for part, k in ((u, kx), (v, ky), (w, kz)))
        for part in (u, v, w):
            part[0, 0, 0] = 0.0
        curl = (1j * (ky * w - kz * v), 1j * (kz * u - kx * w), 1j * (kx * v - ky * u))
        return [self.backward(part) for part in (u, v, w)], np.stack([self.backward(part) for part in curl])


def lose(per_sec, step):
    """What is left after `step` seconds of something that decays."""
    return np.float32(math.exp(-per_sec * step))

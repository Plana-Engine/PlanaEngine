#!/usr/bin/env python3
"""Fits the lookup table that area lights shade specular with, and writes it as a DDS file.

Schlick's Fresnel splits the engine's GGX lobe in two: a part that scales with F0 and a part that scales with F90, which
points closer to the horizon. For each part, view angle and roughness it finds the matrix that turns a clamped cosine
into that lobe, and the energy of the lobe. After "Real-Time Polygonal-Light Shading with Linearly Transformed Cosines"
(Heitz, Dupuy, Hill, Neubelt, SIGGRAPH 2016).

    python scripts/content/fit_area_light_table.py

Needs NumPy. Run it again only when the GGX in PbrCommon.slang changes.
"""

import argparse
import struct
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

import numpy as np

TABLE_SIZE = 64
MINIMUM_ROUGHNESS = 0.045
SAMPLES_PER_AXIS = 40
OUTPUT = Path(__file__).resolve().parents[2] / "engine" / "render" / "shaders" / "AreaLightGgx.dds"
DXGI_FORMAT_R16G16B16A16_FLOAT = 10


def unit(vectors):
    return vectors / np.linalg.norm(vectors, axis=-1, keepdims=True)


def ggx_lobe(view, light, roughness, part):
    """One Fresnel part of BRDF times cosine, and the density of sampling it by half vectors, as in PbrCommon.slang."""
    alpha2 = roughness**4
    half = unit(view + light)
    n_dot_l, n_dot_v = np.maximum(light[..., 2], 0.0), view[..., 2]
    n_dot_h, v_dot_h = half[..., 2], np.maximum(np.sum(view * half, axis=-1), 1e-9)
    distribution = alpha2 / (np.pi * (n_dot_h**2 * (alpha2 - 1.0) + 1.0) ** 2)
    visibility = 0.5 / (
        n_dot_l * np.sqrt(n_dot_v**2 * (1.0 - alpha2) + alpha2)
        + n_dot_v * np.sqrt(n_dot_l**2 * (1.0 - alpha2) + alpha2)
        + 1e-12
    )
    fresnel = (1.0 - v_dot_h) ** 5
    scale = np.where(light[..., 2] > 0.0, fresnel if part == "f90" else 1.0 - fresnel, 0.0)
    return scale * distribution * visibility * n_dot_l, distribution * n_dot_h / (4.0 * v_dot_h)


def cosine_lobe(inverse, light):
    """Density of the transformed cosine, equation 1 of the paper."""
    original = light @ inverse.T
    length = np.linalg.norm(original, axis=-1)
    return np.maximum(original[:, 2] / length, 0.0) / np.pi * abs(np.linalg.det(inverse)) / length**3


def fit_roughness(roughness, part):
    """For every view angle at one roughness: the inverse matrix (m00, m02, m20, m22, over m11) and the energy."""
    grid = (np.arange(SAMPLES_PER_AXIS) + 0.5) / SAMPLES_PER_AXIS
    u, v = (axis.ravel() for axis in np.meshgrid(grid, grid))
    phi = 2.0 * np.pi * u
    cos_half = np.sqrt((1.0 - v) / (1.0 + (roughness**4 - 1.0) * v))
    sin_half = np.sqrt(1.0 - cos_half**2)
    half = np.stack([sin_half * np.cos(phi), sin_half * np.sin(phi), cos_half], axis=-1)
    cosine = np.stack([np.sqrt(v) * np.cos(phi), np.sqrt(v) * np.sin(phi), np.sqrt(1.0 - v)], axis=-1)

    # Each angle starts from the one before: the error has more than one minimum near grazing angles, and neighbors that
    # settle in different ones cannot be interpolated.
    shape = np.array([2.0 * np.log(roughness), 2.0 * np.log(roughness), 0.0])
    inverses, energies = [], []
    for row in range(TABLE_SIZE):
        cos_view = max(1.0 - (row / (TABLE_SIZE - 1)) ** 2, 1e-3)
        view = np.array([np.sqrt(1.0 - cos_view**2), 0.0, cos_view])
        from_ggx = 2.0 * (half @ view)[:, None] * half - view
        value, density = ggx_lobe(view, from_ggx, roughness, part)
        weight = value / np.maximum(density, 1e-30)
        energy = weight.mean()
        energies.append(energy)
        mean = unit(weight @ from_ggx * np.array([1.0, 0.0, 1.0]))
        frame = np.array([[mean[2], 0.0, mean[0]], [0.0, 1.0, 0.0], [-mean[0], 0.0, mean[2]]])

        def matrix(parameters, frame=frame):
            stretch_x, stretch_y = np.exp(parameters[:2])
            return frame @ np.array([[stretch_x, 0.0, parameters[2]], [0.0, stretch_y, 0.0], [0.0, 0.0, 1.0]])

        def error(parameters, view=view, energy=energy, from_ggx=from_ggx, matrix=matrix):
            transform = matrix(parameters)
            inverse = np.linalg.inv(transform)
            total = 0.0
            for light in (from_ggx, unit(cosine @ transform.T)):
                target, target_density = ggx_lobe(view, light, roughness, part)
                fitted = cosine_lobe(inverse, light)
                total += np.mean(np.abs(target / energy - fitted) ** 3 / (target_density + fitted + 1e-30))
            return total

        shape = minimize(error, shape, np.array([0.1, 0.1, 0.05 * roughness**2]))
        inverse = np.linalg.inv(matrix(shape))
        inverses.append(np.array([inverse[0, 0], inverse[0, 2], inverse[2, 0], inverse[2, 2]]) / inverse[1, 1])
    return np.array(inverses), np.array(energies)


def minimize(error, start, step, iterations=200):
    """Nelder-Mead."""
    points = [start] + [start + step * np.eye(len(start))[axis] for axis in range(len(start))]
    simplex = sorted(((error(point), tuple(point)) for point in points), key=lambda entry: entry[0])
    for _ in range(iterations):
        worst = np.array(simplex[-1][1])
        center = np.mean([point for _, point in simplex[:-1]], axis=0)

        def probe(factor, center=center, worst=worst):
            point = center + factor * (center - worst)
            return error(point), tuple(point)

        best = probe(1.0)
        if best[0] < simplex[0][0]:
            best = min(best, probe(2.0))
        elif best[0] >= simplex[-2][0]:
            best = probe(0.5 if best[0] < simplex[-1][0] else -0.5)
        if best[0] < simplex[-1][0]:
            simplex[-1] = best
        else:
            anchor = np.array(simplex[0][1])
            shrunk = [0.5 * (anchor + np.array(point)) for _, point in simplex[1:]]
            simplex[1:] = [(error(point), tuple(point)) for point in shrunk]
        simplex.sort(key=lambda entry: entry[0])
    return np.array(simplex[0][1])


def write_dds(path, table):
    """One RGBA16F mip."""
    height, width = table.shape[:2]
    header = struct.pack("<7I44x", 124, 0x100F, height, width, width * 8, 0, 1)
    header += struct.pack("<2I4s5I", 32, 0x4, b"DX10", 0, 0, 0, 0, 0) + struct.pack("<5I", 0x1000, 0, 0, 0, 0)
    header += struct.pack("<5I", DXGI_FORMAT_R16G16B16A16_FLOAT, 3, 0, 1, 0)
    path.write_bytes(b"DDS " + header + table.astype("<f2").tobytes())


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--output", type=Path, default=OUTPUT)
    arguments = parser.parse_args()
    roughness = np.maximum(np.arange(TABLE_SIZE) / (TABLE_SIZE - 1), MINIMUM_ROUGHNESS)
    with ProcessPoolExecutor() as pool:
        f0_lobes, f90_lobes = (list(pool.map(fit_roughness, roughness, [part] * TABLE_SIZE)) for part in ("f0", "f90"))
    # Columns are roughness and rows are sqrt(1 - NdotV), three tables side by side: both matrices, then both energies.
    f0_matrices, f0_energies = (np.stack(part, axis=1) for part in zip(*f0_lobes, strict=True))
    f90_matrices, f90_energies = (np.stack(part, axis=1) for part in zip(*f90_lobes, strict=True))
    unused = np.zeros_like(f0_energies)
    energies = np.stack([f0_energies, f90_energies, unused, unused], axis=-1)
    write_dds(arguments.output, np.concatenate([f0_matrices, f90_matrices, energies], axis=1))


if __name__ == "__main__":
    main()

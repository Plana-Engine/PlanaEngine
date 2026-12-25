#!/usr/bin/env python3
"""Simulates a billowing puff of smoke and bakes it into a flipbook for a particle's "six_way_light" (self-made, no
outside source). Writes three PNGs to content/particles/textures/, 64 frames in an 8 x 8 grid each:

- smoke_billow_8x8_positive.png: light from the right, above and the viewer in red, green, blue; opacity in alpha.
- smoke_billow_8x8_negative.png: light from the left, below and behind in red, green, blue.
- smoke_billow_8x8_motion.png: how far the smoke moves by the next frame, for the flipbook's "motion_texture".

Colors are sRGB, as in every particle texture. A light value of 1 is what a white surface facing the light would send
back, and smoke lit evenly from all sides comes out as bright as its surroundings.

Run from the repository root (about 8 minutes on 4 cores):
    pip install numpy scipy numba pillow
    python scripts/content/generate_smoke_textures.py
--cells 96 gives a quick, softer draft; --name writes another set beside this one, for example with another --seed.
"""

import argparse
import math
import os

import numpy as np
import scipy.fft
from numba import njit, prange
from PIL import Image
from scipy.ndimage import gaussian_filter, shift, zoom

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
OUTPUT_DIRECTORY = os.path.join(REPO_ROOT, "content", "particles", "textures")

GRID_SIDE = 8
FRAMES = GRID_SIDE * GRID_SIDE
FRAME_PIXELS = 256
STEPS_PER_FRAME = 4
# Lengths are in widths of the simulated box, which is one frame of the flipbook.
LENGTH_SEC = 4.0
START_RADIUS = 0.16
LUMPINESS = 0.16
BUOYANCY = 0.35
COOLING_PER_SEC = 0.45
STIR_SPEED = 0.2
STIR_FORCE = 0.45
VORTICITY_BOOST = 0.28
VELOCITY_LOSS_PER_SEC = 0.25
DENSITY_LOSS_PER_SEC = 0.1
THIN_SMOKE_LOSS_PER_SEC = 0.1

EXTINCTION = 80.0
# Opacity is stored for thinner smoke than the light sees, or most of a puff would be fully opaque and look flat.
OPACITY_EXTINCTION_SHARE = 0.25
SCATTER_FORWARD = 0.45
# Light that has scattered many times reaches deeper: (share, extinction left, spread in 1/128 of the box).
MANY_TIMES_SCATTERED = ((0.24, 0.45, 1.0), (0.08, 0.13, 3.0))
# Light from the viewer's side comes from a wide cone. Baked as one straight ray it lights every fold alike.
VIEWER_LIGHT_TILT = math.tan(math.radians(50.0))
# Without this blur the fine curls of many puffs add up to grain, and old smoke, which has mixed with air, to wool.
FRESH_SMOKE_BLUR_PIXELS = 0.5
OLD_SMOKE_BLUR_PIXELS = 0.8
STRAY_SMOKE_FADE = (2.1, 2.9)
# Depth stands out more in curls below CURL_PIXELS, light in whole billows. 0 strength leaves them as simulated.
CURL_PIXELS = 6.0
CURL_STRENGTH = 0.55
BILLOW_PIXELS = 22.0
BILLOW_STRENGTH = 0.75
# Smoke below about this optical depth is thinned, or the rim of a puff shows as a film with a sharp outline.
THIN_SMOKE_DEPTH = 0.75
# Contrast and gain of the light from every side but behind, and how much of the light from behind is kept.
SHADING_CONTRAST = 1.5
SHADING_GAIN = 2.25
BEHIND_LIGHT_SHARE = 0.6
# FlipbookMotionRange in engine/render/shaders/Particles.slang.
MOTION_RANGE = 0.1
WORKERS = os.cpu_count() or 1


@njit(inline="always")
def sample(field, z, y, x):
    """The field between its cells and the lowest and highest of the 8 cells around the point; the box wraps."""
    cells = field.shape[0]
    z0, y0, x0 = int(np.floor(z)), int(np.floor(y)), int(np.floor(x))
    a, b, c = z - z0, y - y0, x - x0
    z0, y0, x0 = z0 % cells, y0 % cells, x0 % cells
    z1, y1, x1 = (z0 + 1) % cells, (y0 + 1) % cells, (x0 + 1) % cells
    v000, v001, v010, v011 = field[z0, y0, x0], field[z0, y0, x1], field[z0, y1, x0], field[z0, y1, x1]
    v100, v101, v110, v111 = field[z1, y0, x0], field[z1, y0, x1], field[z1, y1, x0], field[z1, y1, x1]
    near = (v000 * (1 - c) + v001 * c) * (1 - b) + (v010 * (1 - c) + v011 * c) * b
    far = (v100 * (1 - c) + v101 * c) * (1 - b) + (v110 * (1 - c) + v111 * c) * b
    low = min(v000, v001, v010, v011, v100, v101, v110, v111)
    high = max(v000, v001, v010, v011, v100, v101, v110, v111)
    return near * (1 - a) + far * a, low, high


@njit(parallel=True, fastmath=True)
def trace_paths(u, v, w, scale):
    """How many cells the smoke in each cell came along during one step (midpoint rule)."""
    cells = u.shape[0]
    path = np.empty((3, cells, cells, cells), np.float32)
    for z in prange(cells):
        for y in range(cells):
            for x in range(cells):
                half = 0.5 * scale
                at_z, at_y, at_x = z - half * w[z, y, x], y - half * v[z, y, x], x - half * u[z, y, x]
                path[0, z, y, x] = scale * sample(w, at_z, at_y, at_x)[0]
                path[1, z, y, x] = scale * sample(v, at_z, at_y, at_x)[0]
                path[2, z, y, x] = scale * sample(u, at_z, at_y, at_x)[0]
    return path


@njit(parallel=True, fastmath=True)
def advect(field, path):
    """MacCormack advection, falling back to the plain sample where the correction overshoots."""
    cells = field.shape[0]
    moved = np.empty_like(field)
    out = np.empty_like(field)
    for z in prange(cells):
        for y in range(cells):
            for x in range(cells):
                moved[z, y, x] = sample(field, z - path[0, z, y, x], y - path[1, z, y, x], x - path[2, z, y, x])[0]
    for z in prange(cells):
        for y in range(cells):
            for x in range(cells):
                dz, dy, dx = path[0, z, y, x], path[1, z, y, x], path[2, z, y, x]
                plain, low, high = sample(field, z - dz, y - dy, x - dx)
                back = sample(moved, z + dz, y + dy, x + dx)[0]
                corrected = plain + 0.45 * (field[z, y, x] - back)
                out[z, y, x] = corrected if low <= corrected <= high else plain
    return out


@njit(parallel=True, fastmath=True)
def boost_vorticity(u, v, w, curl, density, strength):
    """Vorticity confinement: gives back the small swirls the grid smooths away."""
    cells = u.shape[0]
    size = np.empty_like(u)
    for z in prange(cells):
        for y in range(cells):
            for x in range(cells):
                size[z, y, x] = np.sqrt(curl[0, z, y, x] ** 2 + curl[1, z, y, x] ** 2 + curl[2, z, y, x] ** 2)
    for z in prange(cells):
        for y in range(cells):
            for x in range(cells):
                gx = size[z, y, (x + 1) % cells] - size[z, y, (x - 1) % cells]
                gy = size[z, (y + 1) % cells, x] - size[z, (y - 1) % cells, x]
                gz = size[(z + 1) % cells, y, x] - size[(z - 1) % cells, y, x]
                push = strength * min(density[z, y, x] * 4.0, 1.0) / (np.sqrt(gx * gx + gy * gy + gz * gz) + 1e-5)
                cx, cy, cz = curl[0, z, y, x], curl[1, z, y, x], curl[2, z, y, x]
                u[z, y, x] += push * (gy * cz - gz * cy)
                v[z, y, x] += push * (gz * cx - gx * cz)
                w[z, y, x] += push * (gx * cy - gy * cx)


class Box:
    """The periodic grid and its Fourier transforms. Arrays are indexed [depth, up, right]."""

    def __init__(self, cells, seed):
        self.cells = cells
        self.random = np.random.default_rng(seed)
        full = (np.fft.fftfreq(cells) * 2 * np.pi).astype(np.float32)
        half = (np.fft.rfftfreq(cells) * 2 * np.pi).astype(np.float32)
        self.wave = (half[None, None, :], full[None, :, None], full[:, None, None])
        self.wave_squared = sum(axis**2 for axis in self.wave)
        self.wave_squared[0, 0, 0] = 1.0
        self.smoothing = np.exp(-8.0 * sum((np.abs(axis) / np.pi) ** 10 for axis in self.wave)).astype(np.float32)
        line = ((np.arange(cells) + 0.5) / cells - 0.5).astype(np.float32)
        self.place = (line[None, None, :], line[None, :, None], line[:, None, None])

    def forward(self, field):
        return scipy.fft.rfftn(field, workers=WORKERS)

    def backward(self, spectrum):
        shape = (self.cells,) * 3
        return scipy.fft.irfftn(spectrum, s=shape, workers=WORKERS).astype(np.float32)

    def noise(self, low, high, falloff):
        """Random field whose swells are 1/low to 1/high of the box wide, with a standard deviation of 1."""
        spectrum = self.forward(self.random.standard_normal((self.cells,) * 3).astype(np.float32))
        cycles = np.sqrt(self.wave_squared) * self.cells / (2 * np.pi)
        spectrum *= np.where((cycles >= low) & (cycles <= high), (cycles + 1e-3) ** falloff, 0.0)
        field = self.backward(spectrum)
        return field / field.std()

    def make_incompressible(self, velocity):
        """The part of the velocity that neither piles smoke up nor thins it out, and that part's curl."""
        kx, ky, kz = self.wave
        u, v, w = (self.forward(part) for part in velocity)
        gather = (kx * u + ky * v + kz * w) / self.wave_squared
        u, v, w = ((part - k * gather) * self.smoothing for part, k in ((u, kx), (v, ky), (w, kz)))
        for part in (u, v, w):
            part[0, 0, 0] = 0.0
        curl = (1j * (ky * w - kz * v), 1j * (kz * u - kx * w), 1j * (kx * v - ky * u))
        return [self.backward(part) for part in (u, v, w)], np.stack([self.backward(part) for part in curl])


def simulate(cells, seed):
    """Yields (density, sideways velocity, upward velocity) for every frame."""
    box = Box(cells, seed)
    right, up, depth = box.place
    radius = np.sqrt(right**2 + up**2 + depth**2)
    surface = START_RADIUS * (1.0 + LUMPINESS * box.noise(2, 5, -1.0) + 0.12 * box.noise(5, 16, -1.3))
    density = np.clip((surface - radius) / 0.03, 0.0, 1.0).astype(np.float32)
    density *= np.clip(0.85 + 0.35 * box.noise(6, 40, -1.2), 0.2, 1.6)
    heat = density.copy()
    calm_outside = np.exp(-((radius / 0.24) ** 4))
    velocity = [STIR_SPEED * box.noise(2, 16, -1.75) * calm_outside for _ in range(3)]
    velocity, curl = box.make_incompressible(velocity)
    stir, _ = box.make_incompressible([box.noise(2, 7, -1.0) for _ in range(3)])
    farthest = np.maximum(np.maximum(np.abs(right), np.abs(up)), np.abs(depth))
    inside = np.clip((0.485 - farthest) / 0.05, 0.0, 1.0).astype(np.float32)

    step = LENGTH_SEC / (FRAMES * STEPS_PER_FRAME)
    for frame in range(FRAMES):
        yield density, velocity[0], velocity[1]
        for substep in range(STEPS_PER_FRAME):
            # The view follows the puff, so it stays in the middle of its frame.
            mass = float(density.sum()) + 1e-6
            for part, place in zip(velocity, box.place, strict=True):
                part -= float((density * part).sum() / mass) + 0.8 * float((density * place).sum() / mass)
            path = trace_paths(*velocity, np.float32(step * cells))
            density, heat = advect(density, path), advect(heat, path)
            velocity = [advect(part, path) for part in velocity]
            velocity[1] += np.float32(step * BUOYANCY) * heat
            heat *= inside * np.float32(math.exp(-COOLING_PER_SEC * step))
            density *= inside * np.float32(math.exp(-DENSITY_LOSS_PER_SEC * step))
            density = np.maximum(density - np.float32(THIN_SMOKE_LOSS_PER_SEC * step) * np.exp(-6.0 * density), 0.0)
            game_time = (frame + substep / STEPS_PER_FRAME) * LENGTH_SEC / FRAMES
            force = np.float32(STIR_FORCE * step * math.exp(-0.5 * game_time)) * np.minimum(density * 3.0, 1.0)
            for part, push in zip(velocity, stir, strict=True):
                part += force * push
                part *= np.float32(math.exp(-VELOCITY_LOSS_PER_SEC * step))
            boost_vorticity(*velocity, curl, density, np.float32(VORTICITY_BOOST * step))
            velocity, curl = box.make_incompressible(velocity)


def forward_phase(cosine, forward):
    """Henyey-Greenstein, 1 where light scatters evenly."""
    return (1 - forward**2) / (1 + forward**2 - 2 * forward * cosine) ** 1.5


def bake_frame(density, velocity_right, velocity_up):
    """[row, column, channel]: light from right, up, viewer, left, down, behind; opacity; motion right and down."""
    cells = density.shape[0]
    extinction = np.maximum(density - 0.004, 0.0) * (EXTINCTION / cells)

    def depth_from(axis, high_side):
        along = np.flip(extinction, axis) if high_side else extinction
        depth = np.cumsum(along, axis) - 0.5 * along
        return np.flip(depth, axis) if high_side else depth

    def depth_from_tilted_viewer(up, right):
        depth = np.empty_like(extinction)
        passed = np.zeros_like(extinction[0])
        way = (up * VIEWER_LIGHT_TILT, right * VIEWER_LIGHT_TILT)
        longer = math.hypot(1.0, VIEWER_LIGHT_TILT)
        for layer in range(cells - 1, -1, -1):
            depth[layer] = passed + 0.5 * longer * extinction[layer]
            passed = shift(passed + longer * extinction[layer], way, order=1)
        return depth

    seen = extinction * np.exp(-depth_from(0, True))
    seen_total = seen.sum(0) + 1e-6
    thick = 1.0 - np.exp(-gaussian_filter(extinction, 3.0 * cells / 128) * cells * 0.12)
    channels = []
    # (axis, light on its high side, cosine between the light's way and the way to the viewer)
    for axis, high_side, cosine in (
        (2, True, 0),
        (1, True, 0),
        (0, True, -1),
        (2, False, 0),
        (1, False, 0),
        (0, False, 1),
    ):
        if (axis, high_side) == (0, True):
            depths = [depth_from_tilted_viewer(*way) for way in ((1, 0), (-1, 0), (0, 1), (0, -1))]
        else:
            depths = [depth_from(axis, high_side)]
        light = 0.0
        for depth in depths:
            light += 0.25 * forward_phase(cosine, SCATTER_FORWARD) * np.exp(-depth)
            for share, left, spread in MANY_TIMES_SCATTERED:
                light += share * thick * gaussian_filter(np.exp(-left * depth), spread * cells / 128)
        light /= len(depths)
        channels.append((seen * light).sum(0) / seen_total)
    channels.append(1.0 - np.exp(-OPACITY_EXTINCTION_SHARE * extinction.sum(0)))
    frame_sec = LENGTH_SEC / FRAMES
    channels.append((seen * velocity_right).sum(0) / seen_total * frame_sec)
    channels.append(-(seen * velocity_up).sum(0) / seen_total * frame_sec)
    image = np.stack(channels, -1)[::-1]
    image = zoom(image, (FRAME_PIXELS / cells, FRAME_PIXELS / cells, 1), order=1)
    return spread_past_edges(image)


def spread_past_edges(image):
    """Fills texels without smoke from their neighbours, so filtering at an edge does not mix in black."""
    opacity = image[..., 6:7]
    light, weight = image[..., :6] * (opacity + 1e-5), opacity + 1e-5
    for reach in (2, 6, 16):
        light = light + 0.02 * gaussian_filter(image[..., :6] * opacity, (reach, reach, 0))
        weight = weight + 0.02 * gaussian_filter(opacity, (reach, reach, 0))
    motion = gaussian_filter(image[..., 7:] * opacity, (3, 3, 0)) / (gaussian_filter(opacity, (3, 3, 0)) + 1e-4)
    return np.concatenate([light / weight, opacity, motion], -1)


def fade_stray_smoke(image):
    """Fades arms that reach far out of the puff; distance counts in the puff's own spread along x and y."""
    opacity = image[..., 6]
    y, x = np.mgrid[0 : opacity.shape[0], 0 : opacity.shape[1]].astype(np.float32)

    def distance_along(axis):
        middle = np.average(axis, weights=opacity)
        return (axis - middle) / np.sqrt(np.average((axis - middle) ** 2, weights=opacity))

    start, end = STRAY_SMOKE_FADE
    kept = np.clip((end - np.hypot(distance_along(x), distance_along(y))) / (end - start), 0.0, 1.0)
    faded = image.copy()
    faded[..., 6] = opacity * kept * kept * (3 - 2 * kept)
    return faded


def soften_with_age(image, age):
    """Blurs light and opacity, age 0 to 1."""
    opacity = image[..., 6:7] + 1e-4
    reach = FRESH_SMOKE_BLUR_PIXELS + (OLD_SMOKE_BLUR_PIXELS - FRESH_SMOKE_BLUR_PIXELS) * age**0.6

    def blur(field):
        return gaussian_filter(field, (reach, reach, 0), mode="nearest")

    return np.concatenate([blur(image[..., :6] * opacity) / blur(opacity), blur(opacity) - 1e-4, image[..., 7:]], -1)


def bring_out_curls(image):
    """Raises depth and light against their local mean, because overlapping puffs average the shapes away."""

    def blur(field, pixels):
        return gaussian_filter(field, (pixels, pixels, 0))

    depth = -np.log(1 - np.clip(image[..., 6:7], 0.0, 0.996))
    curls = np.clip((depth + 0.02) / (blur(depth, CURL_PIXELS) + 0.02), 0.25, 4.0) ** CURL_STRENGTH
    opacity = 1 - np.exp(-depth * curls)
    weight = opacity + 1e-3
    mean_light = blur(image[..., :6] * weight, BILLOW_PIXELS) / blur(weight, BILLOW_PIXELS)
    billows = np.clip((image[..., :6] + 0.01) / (mean_light + 0.01), 0.4, 2.5) ** BILLOW_STRENGTH
    return np.concatenate([image[..., :6] * billows, opacity, image[..., 7:]], -1)


def thin_the_rim(image):
    depth = -np.log(1 - np.clip(image[..., 6], 0.0, 0.996))
    thinned = image.copy()
    thinned[..., 6] = 1 - np.exp(-depth * depth / (depth + THIN_SMOKE_DEPTH))
    return thinned


def deepen_shading(image):
    """Darkens the folds, because overlapping puffs average their shading away. Light from behind has no folds."""
    shaded = image.copy()
    shaded[..., :5] = SHADING_GAIN * np.maximum(image[..., :5], 0.0) ** SHADING_CONTRAST
    shaded[..., 5] *= BEHIND_LIGHT_SHARE
    return shaded


def to_srgb(linear):
    linear = np.clip(linear, 0.0, 1.0)
    return np.where(linear <= 0.0031308, 12.92 * linear, 1.055 * np.maximum(linear, 1e-9) ** (1 / 2.4) - 0.055)


def save_sheet(frames, path):
    side = frames.shape[1]
    grid = frames.reshape(GRID_SIDE, GRID_SIDE, side, side, -1).swapaxes(1, 2)
    pixels = np.clip(grid.reshape(GRID_SIDE * side, GRID_SIDE * side, -1) * 255 + 0.5, 0, 255).astype(np.uint8)
    Image.fromarray(pixels).save(path, optimize=True)
    print(path)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cells", type=int, default=160, help="cells along each side of the simulated box")
    parser.add_argument("--seed", type=int, default=11, help="another seed is another puff")
    parser.add_argument("--name", default="smoke_billow_8x8", help="start of the file names")
    parser.add_argument("--output", default=OUTPUT_DIRECTORY, help="folder to write to")
    args = parser.parse_args()

    frames = []
    for state in simulate(args.cells, args.seed):
        puff = fade_stray_smoke(bake_frame(*state))
        puff = bring_out_curls(soften_with_age(puff, len(frames) / (FRAMES - 1)))
        frames.append(deepen_shading(thin_the_rim(puff)))
        print(f"frame {len(frames)} of {FRAMES}", flush=True)
    frames = np.stack(frames)
    start = os.path.join(args.output, args.name)
    save_sheet(np.concatenate([to_srgb(frames[..., :3]), frames[..., 6:7]], -1), f"{start}_positive.png")
    save_sheet(to_srgb(frames[..., 3:6]), f"{start}_negative.png")
    motion = 0.5 + frames[:, ::2, ::2, 7:] / (2 * MOTION_RANGE)
    save_sheet(to_srgb(np.concatenate([motion, np.zeros_like(motion[..., :1])], -1)), f"{start}_motion.png")


if __name__ == "__main__":
    main()

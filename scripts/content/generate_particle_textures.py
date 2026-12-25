#!/usr/bin/env python3
"""Generates the engine's particle textures into content/particles/textures/ (self-made, CC0-equivalent).

The build cooks every PNG there to the texture key engine://particles/textures/<name>
(tools/cooker/CMakeLists.txt), which a `.particle.json` names in its render module: `"texture": "engine://particles/textures/smoke_puff_4x4.png"`.

- smoke_puff_4x4.png: 16-frame flipbook (4 x 4) of a billowing puff that thins out, shaded lighter on top.
- spark_streak.png: a glowing streak for velocity-stretched sparks, hot at the head (top) and fading to the tail.
- muzzle_flash.png: a star-shaped flash with a hot core.
- debris_chunk.png: an irregular rock chip with faceted shading.
- sparkle_star.png: a four-point glint.
- leaf.png: a leaf with a stem and a center vein, light green-white (the particle color tints it).
- metal_shard.png: a sharp sliver of metal with a bright edge glint.
- flame_4x4.png: 16-frame flipbook (4 x 4) of a flickering flame tongue, white-hot at the base (the particle color
  tints it).
- soft_circle.png: a round dot fading to the edge (glows, dust, bokeh, any blob).
- ring.png: a thin ring with a faint inner glow (shockwaves, ripples, magic circles).
- explosion_4x4.png: 16-frame flipbook (4 x 4) of a fireball that swells and breaks into smoke.
- lightning_4x4.png: 16 different jagged bolts with a side branch, top to bottom.
- noise_perlin.png / noise_voronoi.png: tiling cloudy and cell noise, opaque (wisps, masks).

Run from the repository root: python scripts/content/generate_particle_textures.py
The output is deterministic (fixed seeds), so running it again rewrites the same files.
"""

import math
import os
import random
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from generate_toon_test_kit import smoothstep, to_byte  # noqa: E402
from png_writer import write_png  # noqa: E402

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
OUTPUT_DIRECTORY = os.path.join(REPO_ROOT, "content", "particles", "textures")


def _lattice(seed, x, y):
    value = (x * 374761393 + y * 668265263 + seed * 2147483647) & 0xFFFFFFFF
    value = ((value ^ (value >> 13)) * 1274126177) & 0xFFFFFFFF
    return ((value ^ (value >> 16)) & 0xFFFF) / 65535.0


def value_noise(seed, x, y):
    """Smooth value noise in [0, 1] at continuous (x, y)."""
    x0 = math.floor(x)
    y0 = math.floor(y)
    fx = x - x0
    fy = y - y0
    sx = fx * fx * (3.0 - 2.0 * fx)
    sy = fy * fy * (3.0 - 2.0 * fy)
    top = _lattice(seed, x0, y0) * (1.0 - sx) + _lattice(seed, x0 + 1, y0) * sx
    bottom = _lattice(seed, x0, y0 + 1) * (1.0 - sx) + _lattice(seed, x0 + 1, y0 + 1) * sx
    return top * (1.0 - sy) + bottom * sy


def fbm(seed, x, y, octaves=4):
    total = 0.0
    amplitude = 0.5
    frequency = 1.0
    for octave in range(octaves):
        total += amplitude * value_noise(seed + octave * 101, x * frequency, y * frequency)
        amplitude *= 0.5
        frequency *= 2.0
    return total / (1.0 - 0.5**octaves)


def new_image(width, height):
    return bytearray(width * height * 4)


def put(pixels, width, x, y, red, green, blue, alpha):
    index = (y * width + x) * 4
    pixels[index] = to_byte(red)
    pixels[index + 1] = to_byte(green)
    pixels[index + 2] = to_byte(blue)
    pixels[index + 3] = to_byte(alpha)


def smoke_puff_flipbook(cell=128, columns=4, rows=4):
    width = cell * columns
    height = cell * rows
    pixels = new_image(width, height)
    frames = columns * rows
    for frame in range(frames):
        progress = frame / (frames - 1)
        origin_x = (frame % columns) * cell
        origin_y = (frame // columns) * cell
        radius = 0.82 + 0.14 * progress
        thinning = 0.1 + 0.75 * progress
        drift = progress * 1.6
        for y in range(cell):
            v = (y + 0.5) / cell * 2.0 - 1.0
            for x in range(cell):
                u = (x + 0.5) / cell * 2.0 - 1.0
                distance = math.sqrt(u * u + v * v)
                billow = fbm(7, u * 2.6 + 11.3, v * 2.6 - drift + 3.7, octaves=4)
                edge = radius * (0.7 + 0.4 * billow)
                mask = 1.0 - smoothstep(edge * 0.5, edge, distance)
                detail = fbm(19, u * 3.0 + drift, v * 3.0 - drift * 0.5, octaves=3)
                alpha = 0.9 * mask * smoothstep(thinning - 0.35, thinning + 0.45, detail + 0.4 * (1.0 - distance))
                shade = 0.62 + 0.38 * smoothstep(0.8, -0.8, v) * (0.75 + 0.25 * detail)
                put(pixels, width, origin_x + x, origin_y + y, shade, shade, shade, alpha)
    return width, height, pixels


def spark_streak(width=32, height=128):
    pixels = new_image(width, height)
    for y in range(height):
        along = (y + 0.5) / height  # 0 = head (top), 1 = tail
        for x in range(width):
            across = (x + 0.5) / width * 2.0 - 1.0
            core_width = 0.8 * (1.0 - 0.5 * along)
            profile = math.exp(-((across / max(core_width, 1e-3)) ** 2) * 3.0)
            head = smoothstep(0.0, 0.08, along)
            tail = (1.0 - along) ** 1.6
            alpha = profile * head * tail
            hot = math.exp(-((across / 0.18) ** 2)) * (1.0 - along)
            put(pixels, width, x, y, 1.0, 0.85 + 0.15 * hot, 0.65 + 0.35 * hot, alpha)
    return width, height, pixels


def muzzle_flash(size=128, spikes=7, seed=3):
    random_generator = random.Random(seed)
    lengths = [0.65 + 0.35 * random_generator.random() for _ in range(spikes)]
    phase = random_generator.random() * math.tau
    pixels = new_image(size, size)
    for y in range(size):
        v = (y + 0.5) / size * 2.0 - 1.0
        for x in range(size):
            u = (x + 0.5) / size * 2.0 - 1.0
            distance = math.sqrt(u * u + v * v)
            angle = (math.atan2(v, u) + phase) % math.tau
            position = angle / math.tau * spikes
            index = int(position) % spikes
            blend = position - math.floor(position)
            sharp = abs(blend - 0.5) * 2.0  # 0 at the spike's center line
            reach = lengths[index] * (1.0 - sharp) ** 3
            spike = 1.0 - smoothstep(reach * 0.35, reach, distance)
            core = math.exp(-((distance / 0.28) ** 2))
            alpha = min(1.0, spike * 0.8 + core)
            warm = 1.0 - core
            put(pixels, size, x, y, 1.0, 0.92 - 0.12 * warm, 0.8 - 0.3 * warm, alpha)
    return size, size, pixels


def debris_chunk(size=64, corners=7, seed=5):
    random_generator = random.Random(seed)
    angles = [(index + 0.35 * random_generator.random()) / corners * math.tau for index in range(corners)]
    radii = [0.65 + 0.25 * random_generator.random() for _ in range(corners)]
    polygon = [
        (math.cos(angle) * radius, math.sin(angle) * radius) for angle, radius in zip(angles, radii, strict=True)
    ]
    facet_shades = [0.55 + 0.45 * random_generator.random() for _ in range(corners)]
    pixels = new_image(size, size)
    for y in range(size):
        v = (y + 0.5) / size * 2.0 - 1.0
        for x in range(size):
            u = (x + 0.5) / size * 2.0 - 1.0
            inside = -1e9
            facet = 0
            for index in range(corners):
                ax, ay = polygon[index]
                bx, by = polygon[(index + 1) % corners]
                edge_x = bx - ax
                edge_y = by - ay
                length = math.hypot(edge_x, edge_y)
                distance = ((u - ax) * edge_y - (v - ay) * edge_x) / length
                if distance > inside:
                    inside = distance
                    facet = index
            alpha = smoothstep(0.04, -0.02, -inside) if inside < 0.0 else 0.0
            grain = 0.85 + 0.15 * value_noise(23, u * 9.0, v * 9.0)
            shade = (0.7 * facet_shades[facet] + 0.3 * smoothstep(-0.25, 0.0, inside)) * grain
            put(pixels, size, x, y, shade, shade, shade, alpha)
    return size, size, pixels


def sparkle_star(size=64):
    pixels = new_image(size, size)
    for y in range(size):
        v = (y + 0.5) / size * 2.0 - 1.0
        for x in range(size):
            u = (x + 0.5) / size * 2.0 - 1.0
            distance = math.sqrt(u * u + v * v)
            rays = math.exp(-abs(u) * 18.0) + math.exp(-abs(v) * 18.0)
            rays *= 1.0 - smoothstep(0.2, 1.0, distance)
            core = math.exp(-((distance / 0.2) ** 2))
            alpha = min(1.0, rays + core)
            put(pixels, size, x, y, 1.0, 1.0, 1.0, alpha)
    return size, size, pixels


def flame_flipbook(cell=128, columns=4, rows=4):
    width = cell * columns
    height = cell * rows
    pixels = new_image(width, height)
    frames = columns * rows
    for frame in range(frames):
        phase = frame / frames
        origin_x = (frame % columns) * cell
        origin_y = (frame // columns) * cell
        for y in range(cell):
            up = 1.0 - (y + 0.5) / cell  # 0 = bottom, 1 = top
            for x in range(cell):
                across = (x + 0.5) / cell * 2.0 - 1.0
                angle = phase * math.tau
                wobble = (fbm(31, across * 1.5 + math.cos(angle) * 0.6, up * 2.5 - phase * 2.5, octaves=3) - 0.5) * 0.5
                bent = across + wobble * up
                if up < 0.25:
                    half_width = 0.5 * math.sqrt(max(0.0, 1.0 - ((0.25 - up) / 0.25) ** 2))
                else:
                    half_width = 0.5 * ((1.0 - up) / 0.75) ** 0.9
                body = 1.0 - smoothstep(half_width * 0.35, half_width + 0.02, abs(bent))
                tongues = fbm(43, across * 3.0 + math.sin(angle) * 0.8, up * 4.0 - phase * 4.0, octaves=3)
                alpha = body * smoothstep(0.2, 0.6, tongues + 0.7 * (1.0 - up))
                hot = smoothstep(0.85, 0.05, up) * math.exp(-((bent / (0.6 * half_width + 0.05)) ** 2))
                put(pixels, width, origin_x + x, origin_y + y, 1.0, 0.75 + 0.25 * hot, 0.45 + 0.55 * hot, alpha)
    return width, height, pixels


def leaf(size=64):
    pixels = new_image(size, size)
    for y in range(size):
        v = (y + 0.5) / size * 2.0 - 1.0  # -1 = tip (top), 1 = stem (bottom)
        for x in range(size):
            u = (x + 0.5) / size * 2.0 - 1.0
            along = (v + 1.0) * 0.5  # 0 at the tip, 1 at the stem
            half_width = 0.62 * math.sin(math.pi * min(max(along / 0.88, 0.0), 1.0)) ** 0.8
            blade = 1.0 - smoothstep(half_width - 0.06, half_width, abs(u)) if along < 0.88 else 0.0
            stem = (
                (1.0 - smoothstep(0.03, 0.07, abs(u)))
                * smoothstep(0.8, 0.85, along)
                * (1.0 - smoothstep(0.97, 1.0, along))
            )
            alpha = max(blade, stem)
            vein = math.exp(-((u / 0.04) ** 2)) + 0.5 * math.exp(-(((abs(u) - (along - 0.15) * 0.5) / 0.05) ** 2))
            if along < 0.88:
                shade = 0.82 + 0.18 * (1.0 - min(abs(u) / max(half_width, 1e-3), 1.0)) - 0.2 * min(vein, 1.0)
            else:
                shade = 0.7
            put(pixels, size, x, y, shade * 0.9, shade, shade * 0.8, alpha)
    return size, size, pixels


def metal_shard(width=32, height=64, seed=11):
    random_generator = random.Random(seed)
    tip_offset = 0.2 * (random_generator.random() - 0.5)
    pixels = new_image(width, height)
    for y in range(height):
        v = (y + 0.5) / height  # 0 = point (top), 1 = broken base
        for x in range(width):
            u = (x + 0.5) / width * 2.0 - 1.0
            center = tip_offset * (1.0 - v)
            half_width = 0.85 * v
            base = 0.92 - 0.12 * u
            edge_px = 2.0 / width
            alpha = smoothstep(0.0, edge_px, half_width - abs(u - center)) * smoothstep(0.0, 2.0 / height, base - v)
            facet = 0.75 if u < center else 0.45
            glint = math.exp(-(((u - center) / 0.12) ** 2)) * (1.0 - v)
            shade = min(1.0, facet + 0.6 * glint)
            put(pixels, width, x, y, shade, shade, shade * 1.03, alpha)
    return width, height, pixels


def tiled_value_noise(seed, x, y, period):
    """value_noise that repeats every `period` lattice cells in x and y, so a texture made from it tiles."""
    x0 = math.floor(x)
    y0 = math.floor(y)
    fx = x - x0
    fy = y - y0
    sx = fx * fx * (3.0 - 2.0 * fx)
    sy = fy * fy * (3.0 - 2.0 * fy)

    def corner(cx, cy):
        return _lattice(seed, cx % period, cy % period)

    top = corner(x0, y0) * (1.0 - sx) + corner(x0 + 1, y0) * sx
    bottom = corner(x0, y0 + 1) * (1.0 - sx) + corner(x0 + 1, y0 + 1) * sx
    return top * (1.0 - sy) + bottom * sy


def tiled_fbm(seed, x, y, period, octaves=5):
    total = 0.0
    amplitude = 0.5
    frequency = 1
    for octave in range(octaves):
        total += amplitude * tiled_value_noise(seed + octave * 101, x * frequency, y * frequency, period * frequency)
        amplitude *= 0.5
        frequency *= 2
    return total / (1.0 - 0.5**octaves)


def soft_circle(size=64):
    pixels = new_image(size, size)
    for y in range(size):
        v = (y + 0.5) / size * 2.0 - 1.0
        for x in range(size):
            u = (x + 0.5) / size * 2.0 - 1.0
            falloff = max(0.0, 1.0 - math.sqrt(u * u + v * v))
            put(pixels, size, x, y, 1.0, 1.0, 1.0, falloff * falloff)
    return size, size, pixels


def ring(size=128):
    pixels = new_image(size, size)
    for y in range(size):
        v = (y + 0.5) / size * 2.0 - 1.0
        for x in range(size):
            u = (x + 0.5) / size * 2.0 - 1.0
            distance = math.sqrt(u * u + v * v)
            band = math.exp(-(((distance - 0.8) / 0.07) ** 2))
            inner_glow = 0.25 * smoothstep(0.3, 0.8, distance) * (1.0 - smoothstep(0.8, 0.86, distance))
            put(pixels, size, x, y, 1.0, 1.0, 1.0, min(1.0, band + inner_glow))
    return size, size, pixels


def explosion_flipbook(cell=128, columns=4, rows=4):
    """A fireball that swells, then breaks into thinning smoke: white-hot core early, darker billows late
    (the particle color tints it)."""
    width = cell * columns
    height = cell * rows
    pixels = new_image(width, height)
    frames = columns * rows
    for frame in range(frames):
        progress = frame / (frames - 1)
        origin_x = (frame % columns) * cell
        origin_y = (frame // columns) * cell
        radius = 0.6 + 0.35 * math.sqrt(progress)
        for y in range(cell):
            v = (y + 0.5) / cell * 2.0 - 1.0
            for x in range(cell):
                u = (x + 0.5) / cell * 2.0 - 1.0
                distance = math.sqrt(u * u + v * v)
                billow = fbm(53, u * 2.4 + 0.4 * v + 5.1, v * 2.4 - 0.3 * u - progress * 0.8 + 2.3, octaves=4)
                edge = radius * (0.75 + 0.35 * billow)
                mask = 1.0 - smoothstep(edge * 0.7, edge, distance)
                detail = fbm(71, u * 4.3 + 0.5 * v + 1.7, v * 4.3 - 0.6 * u + 3.1, octaves=4)
                inside = 1.0 - min(1.0, distance / max(edge, 1e-3))
                holes = smoothstep(progress * 0.55, progress * 0.55 + 0.35, 0.7 * detail + 0.5 * inside)
                alpha = mask * holes * (1.0 - 0.4 * progress)
                heat = (1.0 - progress) ** 1.5 * smoothstep(0.1, 0.9, inside + 0.3 * detail)
                lit = 0.5 + 0.35 * detail + 0.15 * smoothstep(0.6, -0.6, v + u * 0.3)
                shade = min(1.0, lit * (1.0 - 0.45 * progress) + heat)
                put(
                    pixels,
                    width,
                    origin_x + x,
                    origin_y + y,
                    shade,
                    shade * (0.86 + 0.14 * heat),
                    shade * (0.72 + 0.28 * heat),
                    alpha,
                )
    return width, height, pixels


def lightning_flipbook(cell=128, columns=4, rows=4, seed=17):
    """16 different jagged bolts from top to bottom with a side branch (pick one with random_start_frame and
    frames_per_sec 0, or play them for flicker)."""
    width = cell * columns
    height = cell * rows
    pixels = new_image(width, height)
    random_generator = random.Random(seed)
    for frame in range(columns * rows):
        origin_x = (frame % columns) * cell
        origin_y = (frame // columns) * cell
        segments = 10
        points = [(0.5 * cell, 0.0)]
        for index in range(1, segments + 1):
            points.append((cell * (0.5 + 0.22 * (2.0 * random_generator.random() - 1.0)), cell * index / segments))
        branch_start = random_generator.randint(3, 6)
        direction = random_generator.choice((-1.0, 1.0))
        branch = [points[branch_start]]
        for _ in range(3):
            last_x, last_y = branch[-1]
            branch.append((last_x + direction * cell * (0.07 + 0.05 * random_generator.random()), last_y + cell * 0.08))
        polylines = [(points, 1.0), (branch, 0.6)]
        for y in range(cell):
            for x in range(cell):
                glow = 0.0
                for polyline, strength in polylines:
                    for (ax, ay), (bx, by) in zip(polyline, polyline[1:], strict=False):
                        dx = bx - ax
                        dy = by - ay
                        t = max(0.0, min(1.0, ((x + 0.5 - ax) * dx + (y + 0.5 - ay) * dy) / (dx * dx + dy * dy)))
                        px = ax + t * dx - (x + 0.5)
                        py = ay + t * dy - (y + 0.5)
                        distance = math.sqrt(px * px + py * py)
                        glow = max(
                            glow, strength * (math.exp(-((distance / 1.2) ** 2)) + 0.35 * math.exp(-distance / 5.0))
                        )
                put(pixels, width, origin_x + x, origin_y + y, 1.0, 1.0, 1.0, min(1.0, glow))
    return width, height, pixels


def noise_perlin(size=128, period=8):
    """Tiling cloudy noise, opaque, value in RGB and alpha (for wisps, dissolve and distortion masks)."""
    pixels = new_image(size, size)
    for y in range(size):
        for x in range(size):
            value = tiled_fbm(61, x / size * period, y / size * period, period)
            value = smoothstep(0.15, 0.85, value)
            put(pixels, size, x, y, value, value, value, value)
    return size, size, pixels


def noise_voronoi(size=128, cells=6, seed=23):
    """Tiling cell noise: distance to the nearest feature point, dark at the points and bright at the borders."""
    random_generator = random.Random(seed)
    features = [[(random_generator.random(), random_generator.random()) for _ in range(cells)] for _ in range(cells)]
    pixels = new_image(size, size)
    for y in range(size):
        for x in range(size):
            px = x / size * cells
            py = y / size * cells
            cell_x = math.floor(px)
            cell_y = math.floor(py)
            nearest = 9.0
            for offset_y in (-1, 0, 1):
                for offset_x in (-1, 0, 1):
                    neighbor_x = cell_x + offset_x
                    neighbor_y = cell_y + offset_y
                    fx, fy = features[neighbor_y % cells][neighbor_x % cells]
                    distance = math.hypot(neighbor_x + fx - px, neighbor_y + fy - py)
                    nearest = min(nearest, distance)
            value = min(1.0, nearest / 0.75)
            put(pixels, size, x, y, value, value, value, value)
    return size, size, pixels


TEXTURES = {
    "smoke_puff_4x4.png": smoke_puff_flipbook,
    "spark_streak.png": spark_streak,
    "muzzle_flash.png": muzzle_flash,
    "debris_chunk.png": debris_chunk,
    "sparkle_star.png": sparkle_star,
    "flame_4x4.png": flame_flipbook,
    "leaf.png": leaf,
    "metal_shard.png": metal_shard,
    "soft_circle.png": soft_circle,
    "ring.png": ring,
    "explosion_4x4.png": explosion_flipbook,
    "lightning_4x4.png": lightning_flipbook,
    "noise_perlin.png": noise_perlin,
    "noise_voronoi.png": noise_voronoi,
}


def main():
    os.makedirs(OUTPUT_DIRECTORY, exist_ok=True)
    for name, build in TEXTURES.items():
        width, height, pixels = build()
        path = os.path.join(OUTPUT_DIRECTORY, name)
        write_png(path, width, height, pixels)
        print(f"wrote {os.path.relpath(path, REPO_ROOT)} ({width}x{height})")


if __name__ == "__main__":
    main()

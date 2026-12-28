#!/usr/bin/env python3
"""Turns Unity Labs' CC0 fire and smoke simulations into the campfire effect's sprite sheets.

    python scripts/content/generate_campfire_textures.py  # needs numpy, Pillow and OpenEXR (pip install)

Output in engine/content/particles/textures/ (the engine cooks every PNG there):
  campfire_flame_a_16x8.png, campfire_flame_b_16x8.png  128 frames of a flame that loop without a jump, twice as tall
                                                        as wide, colored from dark red wisps to a yellow core
  campfire_smoke_8x8.png                                64 frames of a wisp that swirls and fades toward its rim

Source: https://unity.com/blog/engine-platform/free-vfx-image-sequences-flipbooks (CC0 1.0). The downloads are kept in
downloads/campfire/ and checked against their sha256.
"""

import fnmatch
import io
import pathlib
import sys
import tempfile
import zipfile
from dataclasses import dataclass

import numpy as np
import OpenEXR
from PIL import Image

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from cc0_assets import ROOT, download_all  # noqa: E402
from downloads_directory import downloads_directory  # noqa: E402
from no_arguments import refuse_arguments  # noqa: E402

DOWNLOADS = downloads_directory() / "campfire"
OUTPUT = ROOT / "engine/content" / "particles" / "textures"

FLAME_COLUMNS, FLAME_ROWS = 16, 8
FLAME_CELL = (128, 256)
FLAME_CROSSFADE_FRAMES = 16
FLAME_CELL_MARGIN = 2
# Linear color over how much light the flame gives off there (0 to 1).
FLAME_COLOR_STOPS = (0.0, 0.06, 0.18, 0.40, 0.70, 1.0)
FLAME_COLORS = (
    (0.55, 0.028, 0.001),
    (0.85, 0.055, 0.002),
    (1.0, 0.115, 0.005),
    (1.0, 0.19, 0.012),
    (1.0, 0.28, 0.026),
    (1.0, 0.37, 0.05),
)

SMOKE_SIDE = 8
SMOKE_CELL = 256


@dataclass(frozen=True)
class UnityLabs:
    """One zip with an image per simulated frame."""

    archive: str
    sha256: str

    def downloads(self):
        folder = self.archive.split("-sequence")[0]
        url = f"https://unity3d.com/files/labs/downloads/vfx/assets01/{folder}/{self.archive}"
        return [(self.archive, url, self.sha256)]


FLAMES = {
    "campfire_flame_a_16x8": UnityLabs(
        "SmallFlame01-temperature-sequence-exr.zip",
        "20f4867c7bf4b5df531809bc37cd3a2ef229faa7aaef8dbef648277405ea93b4",
    ),
    "campfire_flame_b_16x8": UnityLabs(
        "SmallFlame01-smaller-temperature-sequence-exr.zip",
        "b87878301427b4ca8e52396daf330479c710fe401a1f16812531e7f139a45c8d",
    ),
}
SMOKE = UnityLabs("WispySmoke03-sequence-tga.zip", "db4c5b130f39b55e3f32d45060d63915b7f86779dfd66eb28836cbf23edc8040")


def frame_names(archive, pattern):
    names = sorted(name for name in archive.namelist() if fnmatch.fnmatch(name.lower(), pattern))
    return [name for name in names if "__macosx" not in name.lower()]


def load_flame(source):
    """The flame's temperature in every frame: (frame, row, column)."""
    with zipfile.ZipFile(DOWNLOADS / source.archive) as archive, tempfile.TemporaryDirectory() as folder:
        frames = []
        path = pathlib.Path(folder) / "frame.exr"
        for name in frame_names(archive, "*.exr"):
            path.write_bytes(archive.read(name))
            with OpenEXR.File(str(path)) as image:
                pixels = next(iter(image.channels().values())).pixels
            frames.append(pixels[..., 0].astype(np.float32))
    return np.stack(frames)


def cut_loop(frames, count):
    """The `count` frames that end most like they start; the first ones grow out of what follows the last."""
    fade = FLAME_CROSSFADE_FRAMES
    small = frames[:, ::4, ::4]
    starts = range(5, len(frames) - count - fade)
    start = min(starts, key=lambda s: np.abs(small[s : s + fade] - small[s + count : s + count + fade]).mean())
    loop = frames[start : start + count].copy()
    for index in range(fade):
        weight = (index + 1) / (fade + 1)
        loop[index] = frames[start + count + index] * (1.0 - weight) + loop[index] * weight
    return loop


def crop_to_flame(frames, hot):
    """Cuts every frame to what the flame ever reaches, widened to the sheet's cell shape."""
    seen = frames.max(axis=0) > 0.05 * hot
    rows = np.flatnonzero(seen.any(axis=1))
    columns = np.flatnonzero(seen.any(axis=0))
    top, bottom = max(rows[0] - 2, 0), min(rows[-1] + 3, frames.shape[1])
    left, right = max(columns[0] - 2, 0), min(columns[-1] + 3, frames.shape[2])
    width = max(right - left, (bottom - top) * FLAME_CELL[0] / FLAME_CELL[1])
    center = (left + right) / 2.0
    margin = 80
    padded = np.pad(frames, ((0, 0), (0, 0), (margin, margin)))
    return padded[:, top:bottom, int(center - width / 2.0) + margin : int(center + width / 2.0) + margin]


def write_flame_sheet(name, source):
    frames = load_flame(source)
    hot = np.percentile(frames[frames > 0.02], 98)
    loop = crop_to_flame(frames, hot)
    loop = cut_loop(loop, FLAME_COLUMNS * FLAME_ROWS)
    margin = FLAME_CELL_MARGIN
    width, height = FLAME_CELL
    inner = (width - 2 * margin, height - 2 * margin)
    sheet = np.zeros((height * FLAME_ROWS, width * FLAME_COLUMNS, 3), np.float32)
    # The root of the flame thins out, so a sprite does not start with a hard edge on the wood.
    up = np.linspace(1.0, 0.0, inner[1])[:, None]
    root = np.clip((up - 0.03) / 0.20, 0.0, 1.0) ** 1.3
    for index, frame in enumerate(loop):
        heat = np.asarray(Image.fromarray(frame).resize(inner, Image.LANCZOS)).clip(0.0)
        # Compressed so that 8 bits keep both the wisps and the core.
        glow = ((1.0 - np.exp(-1.6 * heat / hot)) / (1.0 - np.exp(-1.6 * 1.6))).clip(0.0, 1.0)
        color = np.stack([np.interp(glow, FLAME_COLOR_STOPS, channel) for channel in np.transpose(FLAME_COLORS)], -1)
        row, column = divmod(index, FLAME_COLUMNS)
        y, x = row * height + margin, column * width + margin
        sheet[y : y + inner[1], x : x + inner[0]] = color * (glow**1.75 * root)[..., None]
    srgb = np.where(sheet <= 0.0031308, sheet * 12.92, 1.055 * np.maximum(sheet, 1e-9) ** (1.0 / 2.4) - 0.055)
    dither = np.random.default_rng(0).random((*sheet.shape[:2], 1)) - 0.5
    pixels = srgb * 255.0 + 0.5 + dither * (srgb > 0.004)
    Image.fromarray(pixels.clip(0, 255).astype(np.uint8)).save(OUTPUT / f"{name}.png")


def write_smoke_sheet():
    with zipfile.ZipFile(DOWNLOADS / SMOKE.archive) as archive:
        names = frame_names(archive, "*.tga")
        count = SMOKE_SIDE * SMOKE_SIDE
        picked = [names[int(20 + index * (len(names) - 22) / (count - 1))] for index in range(count)]
        frames = [
            np.asarray(Image.open(io.BytesIO(archive.read(name))).convert("RGBA"), np.float32) / 255.0
            for name in picked
        ]
    opacity = np.stack([frame[..., 3] for frame in frames])
    densest = opacity.max()
    rows, columns = np.nonzero(opacity.max(axis=0) > 0.03)
    middle = ((rows.min() + rows.max()) // 2, (columns.min() + columns.max()) // 2)
    half = int(min(max(np.ptp(rows), np.ptp(columns)) / 2 + 4, 200))
    y, x = np.mgrid[0:SMOKE_CELL, 0:SMOKE_CELL] / (SMOKE_CELL - 1) * 2.0 - 1.0
    rim = np.clip((1.0 - np.hypot(x, y)) / 0.35, 0.0, 1.0)
    rim = rim * rim * (3.0 - 2.0 * rim)
    sheet = np.zeros((SMOKE_CELL * SMOKE_SIDE, SMOKE_CELL * SMOKE_SIDE, 4), np.float32)
    for index, frame in enumerate(frames):
        padded = np.pad(frame, ((200, 200), (200, 200), (0, 0)))
        top, left = middle[0] + 200 - half, middle[1] + 200 - half
        cut = padded[top : top + 2 * half, left : left + 2 * half]
        gray, alpha = (
            np.asarray(Image.fromarray(cut[..., channel]).resize((SMOKE_CELL, SMOKE_CELL), Image.LANCZOS))
            for channel in (0, 3)
        )
        density = (alpha / densest).clip(0.0, 1.0) ** 1.35 * rim
        shade = (gray / np.maximum(alpha, 0.02)).clip(0.0, 1.0)
        brightest = max(1e-3, np.percentile(shade[density > 0.2], 95)) if (density > 0.2).any() else 1.0
        row, column = divmod(index, SMOKE_SIDE)
        cell = sheet[row * SMOKE_CELL : (row + 1) * SMOKE_CELL, column * SMOKE_CELL : (column + 1) * SMOKE_CELL]
        cell[..., :3] = (0.55 + 0.45 * (shade / brightest).clip(0.0, 1.0))[..., None]
        cell[..., 3] = density
    Image.fromarray((sheet * 255.0 + 0.5).clip(0, 255).astype(np.uint8)).save(OUTPUT / "campfire_smoke_8x8.png")


def main():
    download_all([*FLAMES.values(), SMOKE], DOWNLOADS)
    for name, source in FLAMES.items():
        write_flame_sheet(name, source)
    write_smoke_sheet()


if __name__ == "__main__":
    refuse_arguments(__doc__)
    main()

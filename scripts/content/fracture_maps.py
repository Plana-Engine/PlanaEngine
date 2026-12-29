"""Draws the maps of the faces along which stone and wood break: engine/content/materials/fracture/."""

import sys
from pathlib import Path

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
import numpy as np  # noqa: E402
from material_library import write_maps_glb  # noqa: E402
from no_arguments import refuse_arguments  # noqa: E402
from png_writer import encode_png  # noqa: E402

SIZE = 512
FOLDER = Path(__file__).resolve().parents[2] / "engine/content/materials/fracture"
# The cooker divides the color of the model by it (MAP_MEAN in tools/cooker/src/fracture/mod.rs).
MEAN_LINEAR = 0.6


def noise(random_source, falloff, stretch=(1.0, 1.0), lowest=1.0):
    """Spectral noise that repeats seamlessly, of mean 0 and deviation 1. A stretch of U makes it long in V."""
    along_v = np.fft.fftfreq(SIZE)[:, None] * SIZE * stretch[1]
    along_u = np.fft.rfftfreq(SIZE)[None, :] * SIZE * stretch[0]
    radius = np.hypot(along_u, along_v)
    radius[0, 0] = 1.0
    amplitude = radius**-falloff
    amplitude[radius < lowest] = 0.0
    amplitude[0, 0] = 0.0
    phase = np.exp(2j * np.pi * random_source.random(amplitude.shape))
    field = np.fft.irfft2(amplitude * phase, s=(SIZE, SIZE))
    return field / field.std()


def srgb_bytes(linear):
    linear = np.clip(linear, 0.0, 1.0)
    encoded = np.where(linear <= 0.0031308, linear * 12.92, 1.055 * linear ** (1 / 2.4) - 0.055)
    return (encoded * 255.0 + 0.5).astype(np.uint8)


def write_maps(name, shade, tint, height, slope):
    color = shade[..., None] * tint
    color *= MEAN_LINEAR / np.clip(color, 0.0, 1.0).mean()
    # glTF: green points up, against the rows.
    across = (np.roll(height, -1, 1) - np.roll(height, 1, 1)) * slope
    down = (np.roll(height, -1, 0) - np.roll(height, 1, 0)) * slope
    normal = np.stack([-across, down, np.ones_like(height)], axis=-1)
    normal /= np.linalg.norm(normal, axis=-1, keepdims=True)
    ranks = np.argsort(np.argsort(height, axis=None)).reshape(height.shape) / height.size
    occlusion = np.clip(0.55 + 0.9 * ranks, 0.0, 1.0)
    surface = np.stack([occlusion, np.full_like(height, 0.95), np.zeros_like(height)], axis=-1)
    images = [srgb_bytes(color), (normal * 127.5 + 128.0).astype(np.uint8), (surface * 255.0).astype(np.uint8)]
    images = [("image/png", encode_png(SIZE, SIZE, image.tobytes())) for image in images]
    write_maps_glb(FOLDER / f"{name}.glb", images)


def stone():
    random_source = np.random.default_rng(1)
    broad, grain = noise(random_source, 1.6), noise(random_source, 0.6, lowest=24.0)
    chips = np.abs(noise(random_source, 1.7, lowest=3.0))
    shade = 1.0 + 0.10 * broad + 0.13 * grain - 0.12 * np.exp(-chips * 9.0)
    lean = 0.03 * noise(random_source, 1.8)
    tint = np.stack([1.0 + lean, np.ones_like(lean), 1.0 - lean], axis=-1)
    write_maps("stone", shade, tint, 0.55 * chips + 0.09 * grain + 0.4 * broad, 4.0)


def wood():
    random_source = np.random.default_rng(2)
    # U runs along the grain.
    fibers = noise(random_source, 0.9, stretch=(22.0, 1.0), lowest=6.0)
    broad = noise(random_source, 1.4, stretch=(6.0, 1.0))
    splits = np.exp(-np.abs(noise(random_source, 1.3, stretch=(14.0, 1.0), lowest=3.0)) * 14.0)
    shade = 1.0 + 0.14 * fibers + 0.12 * broad - 0.35 * splits
    lean = 0.04 * broad
    tint = np.stack([1.0 + lean, np.ones_like(lean), 1.0 - 1.5 * lean], axis=-1)
    write_maps("wood", shade, tint, 0.35 * fibers - 1.2 * splits, 1.6)


if __name__ == "__main__":
    refuse_arguments(__doc__)
    FOLDER.mkdir(parents=True, exist_ok=True)
    stone()
    wood()

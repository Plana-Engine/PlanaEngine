# SPDX-License-Identifier: GPL-3.0-or-later
"""The detail texture of a material: what its scan shows below the texels of the bake, as a normal in red and green and
the brightness of the color in blue. The engine repeats it over the model, so a close look stays crisp. It depends on
the scan and its grain alone, so every model of one material has the same file and the engine keeps it once."""

import json

import numpy as np
from PIL import Image
from scipy.ndimage import gaussian_filter

from .bake import JPEG_QUALITY

COARSEST_M = 0.0025  # the bake holds what is larger
TEXTURE_SIZE = 2048
SLOPE = 0.30  # the root mean square, whatever the scan's depth is
STEEPEST = 1.5
UNCHANGED_BRIGHTNESS = 128.0  # as PbrLit.slang reads it


def _blurred(values, texels_down, texels_across):
    return gaussian_filter(values, (texels_down, texels_across), mode="wrap")


def _shrunk(values):
    if len(values) <= TEXTURE_SIZE:
        return values
    return values.reshape(TEXTURE_SIZE, len(values) // TEXTURE_SIZE, TEXTURE_SIZE, -1).mean(axis=(1, 3))


def _normals(heights, texels_per_m, grain_m):
    fine = heights - _blurred(heights, COARSEST_M * texels_per_m, COARSEST_M * texels_per_m)
    fine = _shrunk(_blurred(fine, grain_m / 2.0 * texels_per_m, 0.0))
    right, down = (np.roll(fine, -1, axis) - np.roll(fine, 1, axis) for axis in (1, 0))
    scale = SLOPE / np.sqrt((right**2 + down**2).mean())
    right, down = (np.clip(slope * scale, -STEEPEST, STEEPEST) for slope in (right, down))
    length = np.sqrt(right**2 + down**2 + 1.0)
    return -right / length, down / length


def _brightness(brightness, texels_per_m):
    """Of each texel beside its surroundings, 1 = the same."""
    around = _blurred(brightness, COARSEST_M * texels_per_m, COARSEST_M * texels_per_m)
    return _shrunk(brightness / np.maximum(around, 1e-4))


def _detail_image(scan, grain_m):
    # Blender's images begin at the bottom, files at the top.
    heights = scan.height_map().values.astype(np.float32)[::-1]
    brightness = scan.brightness()[::-1]
    across, up = _normals(heights, len(heights) / scan.size_m, grain_m)
    channels = [
        (across * 0.5 + 0.5) * 255.0,
        (up * 0.5 + 0.5) * 255.0,
        _brightness(brightness, len(brightness) / scan.size_m) * UNCHANGED_BRIGHTNESS,
    ]
    return Image.fromarray(np.clip(np.round(np.stack(channels, axis=-1)), 0, 255).astype(np.uint8))


def save_details(materials, scans, uv_per_m, model_path):
    """Writes the images beside the model and names them in its cook sidecar, whose other entries stay."""
    rules, written = [], set()
    for index, material in enumerate(materials):
        scan = scans[material.scan]
        image = model_path.with_name(f"{scan.name}_detail.jpg")
        if image not in written:
            _detail_image(scan, material.detail_grain_m).save(image, quality=JPEG_QUALITY, subsampling=0)
            written.add(image)
        rules.append(
            {
                "name": material.name,
                "detail": image.name,
                "detail_uv_scale": round(1.0 / (uv_per_m[index] * scan.size_m), 3),
                "detail_strength": material.detail_strength,
            }
        )
    sidecar_path = model_path.with_name(f"{model_path.name}.cook.json")
    sidecar = json.loads(sidecar_path.read_text(encoding="utf-8")) if sidecar_path.is_file() else {}
    sidecar["materials"] = rules
    sidecar_path.write_text(json.dumps(sidecar, indent=2) + "\n", encoding="utf-8", newline="\n")

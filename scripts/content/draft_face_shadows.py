#!/usr/bin/env python3
"""Draft the `face_shadows` images of a toon face from its mesh: what an artist starts from, not what ships.

Writes one image per light angle, white where the face is lit and black in shadow, in the face's texture layout, and
prints the lines for <model>.cook.json. Paint over the images (the triangle of light on the cheek, the shadow of the
nose, the corner of the mouth) and cook the model again. A shadow may only grow from one angle to the next.

Examples:
    python scripts/content/draft_face_shadows.py content/local/models/hero/hero.gltf --material Face
    python scripts/content/draft_face_shadows.py hero.vrm --material Face --angles 40 60 80 100 --size 2048
"""

import argparse
import json
import struct
import sys
from pathlib import Path

import numpy as np
from PIL import Image

DEFAULT_ANGLES = (30.0, 45.0, 60.0, 75.0, 90.0, 110.0, 130.0)
COMPONENT_TYPES = {5120: "i1", 5121: "u1", 5122: "<i2", 5123: "<u2", 5125: "<u4", 5126: "<f4"}
COMPONENT_COUNTS = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4}
GLB_MAGIC = b"glTF"
# A head turns its shadow nearly like a ball; this much of the turn is left once the face is flattened as toons are.
SHADOW_TRAVEL = 0.8
NOSE_REACH_M = 0.035
# Toons draw the nose's shadow shorter than it falls.
NOSE_SHADOW_LENGTH = 0.55


def read_gltf(path: Path) -> tuple[dict, list[bytes]]:
    data = path.read_bytes()
    if data[:4] != GLB_MAGIC:
        gltf = json.loads(data)
        return gltf, [(path.parent / buffer["uri"]).read_bytes() for buffer in gltf["buffers"]]
    json_bytes = struct.unpack_from("<I", data, 12)[0]
    gltf = json.loads(data[20 : 20 + json_bytes])
    return gltf, [data[28 + json_bytes :]]


def read_accessor(gltf: dict, buffers: list[bytes], index: int) -> np.ndarray:
    accessor = gltf["accessors"][index]
    view = gltf["bufferViews"][accessor["bufferView"]]
    count = COMPONENT_COUNTS[accessor["type"]]
    kind = np.dtype(COMPONENT_TYPES[accessor["componentType"]])
    offset = view.get("byteOffset", 0) + accessor.get("byteOffset", 0)
    strides = (view.get("byteStride", kind.itemsize * count), kind.itemsize)
    return np.ndarray((accessor["count"], count), kind, buffers[view["buffer"]], offset, strides).copy()


def read_face(path: Path, material: str) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    """Corners of the face's triangles: positions, normals (x to the character's left, z forward) and texture places."""
    gltf, buffers = read_gltf(path)
    names = [entry.get("name", "") for entry in gltf.get("materials", [])]
    parts = []
    for mesh in gltf["meshes"]:
        for primitive in mesh["primitives"]:
            if "material" in primitive and material.lower() in names[primitive["material"]].lower():
                corners = read_accessor(gltf, buffers, primitive["indices"]).ravel()
                keys = ("POSITION", "NORMAL", "TEXCOORD_0")
                parts.append(
                    [
                        read_accessor(gltf, buffers, primitive["attributes"][key])[corners].astype(np.float64)
                        for key in keys
                    ]
                )
    if not parts:
        raise SystemExit(f"error: no material of {path.name} has '{material}' in its name. It has: {', '.join(names)}")
    positions, normals, places = (np.concatenate(values) for values in zip(*parts, strict=True))
    if normals[:, 2].mean() < 0.0:  # VRM 0.x faces -Z.
        turn = np.array([-1.0, 1.0, -1.0])
        positions, normals = positions * turn, normals * turn
    side = np.abs(positions[:, 0]) > 0.01
    if np.mean((positions[side, 0] > 0.0) == (places[side, 0] > 0.5)) < 0.9:
        raise SystemExit(
            "error: the face must lie mirrored around the middle of its texture, with the character's left on the "
            "right: the shader mirrors the map there when the light changes sides"
        )
    return positions, normals, places


def rasterize(values: np.ndarray, places: np.ndarray, size: int) -> tuple[np.ndarray, np.ndarray]:
    """Values of the triangle corners at every texel they cover, and which texels those are."""
    image = np.zeros((size, size, values.shape[1]))
    covered = np.zeros((size, size), bool)
    for first in range(0, len(places), 3):
        a, b, c = places[first : first + 3] * size - 0.5
        low = np.maximum(np.floor(np.minimum(np.minimum(a, b), c)).astype(int), 0)
        high = np.minimum(np.ceil(np.maximum(np.maximum(a, b), c)).astype(int), size - 1)
        area = (b[0] - a[0]) * (c[1] - a[1]) - (c[0] - a[0]) * (b[1] - a[1])
        if abs(area) < 1e-9 or np.any(high < low):
            continue
        x, y = np.meshgrid(np.arange(low[0], high[0] + 1), np.arange(low[1], high[1] + 1))
        weight_b = ((x - a[0]) * (c[1] - a[1]) - (c[0] - a[0]) * (y - a[1])) / area
        weight_c = ((b[0] - a[0]) * (y - a[1]) - (x - a[0]) * (b[1] - a[1])) / area
        inside = (weight_b >= -0.02) & (weight_c >= -0.02) & (weight_b + weight_c <= 1.02)
        weights = np.stack([1.0 - weight_b - weight_c, weight_b, weight_c], -1)[inside]
        image[y[inside], x[inside]] = weights @ values[first : first + 3]
        covered[y[inside], x[inside]] = True
    return image, covered


def blur(image: np.ndarray, sigma: float) -> np.ndarray:
    """Gaussian blur, by the convolution theorem so that a wide one costs the same."""
    margin = int(3 * sigma) + 1
    padded = np.pad(image, margin, mode="edge")
    rows, columns = padded.shape
    falloff = np.exp(-2.0 * (np.pi * sigma) ** 2 * np.fft.fftfreq(rows)[:, None] ** 2) * np.exp(
        -2.0 * (np.pi * sigma) ** 2 * np.fft.rfftfreq(columns)[None, :] ** 2
    )
    smooth = np.fft.irfft2(np.fft.rfft2(padded) * falloff, padded.shape)
    return smooth[margin:-margin, margin:-margin]


def blur_inside(image: np.ndarray, covered: np.ndarray, sigma: float) -> np.ndarray:
    """Blur that takes nothing from outside the face, and carries its values on past its edge."""
    result = np.zeros_like(image)
    known = np.zeros_like(covered)
    for width in (sigma, sigma * 4.0, image.shape[0] / 4.0):
        weight = blur(covered.astype(float), width)
        fresh = (weight > 1e-3) & ~known
        result[fresh] = (blur(image * covered, width) / np.maximum(weight, 1e-3))[fresh]
        known |= fresh
    return result


def nose_shadow_limit(x: np.ndarray, y: np.ndarray, z: np.ndarray, covered: np.ndarray) -> np.ndarray:
    """The light angle from which something toward the light, in practice the nose, hides each texel from it."""
    cell_m = 0.001
    column = np.round((x - x[covered].min()) / cell_m).astype(int)
    row = np.round((y - y[covered].min()) / cell_m).astype(int)
    relief = np.full((row[covered].max() + 1, column[covered].max() + 1), -np.inf)
    np.maximum.at(relief, (row[covered], column[covered]), z[covered])
    steepest = np.full(x.shape, -10.0)
    for step in range(3, int(NOSE_REACH_M / cell_m)):
        toward = np.minimum(column[covered] + step, relief.shape[1] - 1)
        rise = relief[row[covered], toward] - z[covered]
        steepest[covered] = np.maximum(steepest[covered], rise / (step * cell_m))
    return np.degrees(np.arctan2(1.0, steepest))


def last_lit_angle(path: Path, material: str, size: int) -> tuple[np.ndarray, np.ndarray]:
    """The last light angle, in degrees, at which each texel is lit, and which texels the face covers."""
    positions, normals, places = read_face(path, material)
    texels, covered = rasterize(np.concatenate([positions, normals], 1), places, size)
    x, y, z = (texels[..., axis] for axis in range(3))
    # The turn of the surface, mostly as a ball so that the edge of the shadow is one clean line down the face.
    nose_tip = z[covered].max()
    ball = np.degrees(np.arctan2(x, np.maximum(z - (nose_tip - 0.066), 1e-3)))
    side = blur_inside(texels[..., 3], covered, size * 0.04)
    front = blur_inside(texels[..., 5], covered, size * 0.04)
    relief = np.degrees(np.arctan2(side, np.maximum(front, 0.05)))
    limit = 90.0 + SHADOW_TRAVEL * (0.6 * ball + 0.4 * relief)
    # The nose's own shadow falls on the far side, close to it; elsewhere the relief of the mesh only makes noise.
    nose = 90.0 - NOSE_SHADOW_LENGTH * (90.0 - nose_shadow_limit(x, y, z, covered))
    near_nose = (x < 0.0) & (x > -0.016) & (np.abs(y - y[z == nose_tip].mean()) < 0.014)
    limit = np.where(near_nose, np.minimum(limit, nose), limit)
    return np.clip(blur_inside(limit, covered, size * 0.006), 0.0, 180.0), covered


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("model", type=Path, help=".gltf, .glb or .vrm")
    parser.add_argument("--material", required=True, help="part of the face material's name")
    parser.add_argument("--angles", type=float, nargs="+", default=DEFAULT_ANGLES, help="light angles in degrees")
    parser.add_argument("--size", type=int, default=1024, help="width and height of the images")
    parser.add_argument("--out", type=Path, help="folder for the images (default: face_shadows beside the model)")
    parser.add_argument("--overwrite", action="store_true", help="replace images that are already there")
    options = parser.parse_args()

    out = options.out or options.model.parent / "face_shadows"
    files = {angle: out / f"face_shadow_{angle:03.0f}.png" for angle in sorted(options.angles)}
    painted = [path.name for path in files.values() if path.exists()]
    if painted and not options.overwrite:
        print(f"error: {out} already has {', '.join(painted)}. --overwrite replaces them", file=sys.stderr)
        return 1
    limit, _ = last_lit_angle(options.model, options.material, options.size)
    out.mkdir(parents=True, exist_ok=True)
    for angle, path in files.items():
        Image.fromarray(np.where(limit > angle, 255, 0).astype(np.uint8)).save(path)
    entries = [
        {"image": Path(path).relative_to(options.model.parent, walk_up=True).as_posix(), "light_angle_deg": angle}
        for angle, path in files.items()
    ]
    print(f"Wrote {len(files)} images to {out}. In the face's rule of <model>.cook.json, in place of face_sdf:")
    print('"face_shadows": ' + json.dumps(entries, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())

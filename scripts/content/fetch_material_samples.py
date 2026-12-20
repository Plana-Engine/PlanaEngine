#!/usr/bin/env python3
"""Downloads CC0 scanned PBR materials (2K) and HDR skies (4K) and builds the material sample levels from them
(docs/LOOKDEV.md).

    python scripts/content/fetch_material_samples.py  # needs a built plana_cooker and Pillow (pip install pillow)
    python scripts/capture/lookdev_capture.py --label samples --presets material_samples,material_samples_studio

Output, all of it gitignored (AGENTS.md rule `local-only-content`):
  downloads/material_samples/                  the downloaded files, checked against the sha256 below and reused
  content/local/materials/<name>/              glTF of one sample (a sphere on a rounded cube), its maps, README.md
  content/local/skies/<name>/                  README.md of one sky
  content/cooked/                              keys engine://materials/<name> and engine://skies/<name>
  content/local/scenes/material_samples/<level>.scene.json   one level per entry of LEVELS

Every material comes from Poly Haven or ambientCG; both publish under CC0 1.0. To add one, append it to MATERIALS.
Every sky comes from Poly Haven, also CC0 1.0.
"""

import argparse
import hashlib
import json
import math
import os
import pathlib
import shutil
import struct
import subprocess
import sys
import urllib.request
import zipfile
from dataclasses import dataclass, field

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "check"))
from downloads_directory import downloads_directory  # noqa: E402
from format_json import write_canonical  # noqa: E402

ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
DOWNLOADS = downloads_directory() / "material_samples"
MATERIALS_DIRECTORY = ROOT / "content" / "local" / "materials"
SKIES_DIRECTORY = ROOT / "content" / "local" / "skies"
SCENES_DIRECTORY = ROOT / "content" / "local" / "scenes" / "material_samples"

SPHERE_RADIUS = 0.35
CUBE_SIZE = 0.6
CUBE_ROUNDING = 0.05
COLUMNS = 8
COLUMN_SPACING = 1.0
ROW_SPACING = 1.5
ROW_STEP_HEIGHT = 1.05


@dataclass(frozen=True)
class PolyHaven:
    """Base color, OpenGL normal and "arm" (occlusion, roughness, metallic: glTF's channel order) as JPGs."""

    asset: str
    sha256: tuple[str, str, str]
    base_color_suffix: str = "diff"

    def page(self):
        return f"https://polyhaven.com/a/{self.asset}"

    def downloads(self):
        names = [f"{self.asset}_{suffix}_2k.jpg" for suffix in (self.base_color_suffix, "nor_gl", "arm")]
        base = f"https://dl.polyhaven.org/file/ph-assets/Textures/jpg/2k/{self.asset}"
        return [(name, f"{base}/{name}", sha256) for name, sha256 in zip(names, self.sha256, strict=True)]

    def write_maps(self, directory):
        for (name, _, _), target in zip(self.downloads(), ("base_color.jpg", "normal.jpg", "orm.jpg"), strict=True):
            shutil.copyfile(DOWNLOADS / name, directory / target)
        return "orm.jpg"


@dataclass(frozen=True)
class AmbientCg:
    """One zip with a file per channel; roughness and metalness are packed here into glTF's channel order."""

    asset: str
    sha256: str

    def page(self):
        return f"https://ambientcg.com/a/{self.asset}"

    def downloads(self):
        name = f"{self.asset}_2K-JPG.zip"
        return [(name, f"https://ambientcg.com/get?file={name}", self.sha256)]

    def write_maps(self, directory):
        from PIL import Image  # noqa: PLC0415  (only this step needs Pillow)

        stem = f"{self.asset}_2K-JPG"
        with zipfile.ZipFile(DOWNLOADS / f"{stem}.zip") as archive:
            (directory / "base_color.jpg").write_bytes(archive.read(f"{stem}_Color.jpg"))
            (directory / "normal.jpg").write_bytes(archive.read(f"{stem}_NormalGL.jpg"))
            with archive.open(f"{stem}_Roughness.jpg") as handle:
                roughness = Image.open(handle).convert("L")
            metallic = Image.new("L", roughness.size, 0)
            if f"{stem}_Metalness.jpg" in archive.namelist():
                with archive.open(f"{stem}_Metalness.jpg") as handle:
                    metallic = Image.open(handle).convert("L")
        occlusion = Image.new("L", roughness.size, 255)
        Image.merge("RGB", (occlusion, roughness, metallic)).save(directory / "orm.png")
        return "orm.png"


@dataclass(frozen=True)
class PolyHavenSky:
    """An equirectangular 4K Radiance .hdr."""

    asset: str
    sha256: str

    def page(self):
        return f"https://polyhaven.com/a/{self.asset}"

    def downloads(self):
        name = f"{self.asset}_4k.hdr"
        return [(name, f"https://dl.polyhaven.org/file/ph-assets/HDRIs/hdr/4k/{name}", self.sha256)]


@dataclass(frozen=True)
class Level:
    """The sample level under one sky. The sky's own sun is too small and bright for the ambient light, so a
    DirectionalLight stands where the panorama shows it."""

    sky: PolyHavenSky
    sky_luminance_nits: float  # of a panorama value of 1
    sky_yaw_deg: float
    ev100: float
    sun_rotation: tuple[float, float, float] | None = None
    sun_illuminance_lux: float = 0.0


@dataclass(frozen=True)
class Material:
    name: str
    source: PolyHaven | AmbientCg
    repeats: int  # texture repeats around the sphere; the cube keeps the same size per meter
    base_color_factor: tuple[float, float, float] = (1.0, 1.0, 1.0)
    extensions: dict = field(default_factory=dict)


# fmt: off
MATERIALS = (
    # Front row, left to right.
    Material("polished_steel", AmbientCg(
        "Metal049A", "7c9da1f87d9c22306587e428db740e9db7119817af67d04d3b68cd33776511b2"), 2),
    Material("brushed_steel", AmbientCg(
        "Metal009", "6f79f53d5073e65707c5765316fa9257f4604e1790093be5a51ed8226761a7f0"), 2),
    Material("rusty_metal", PolyHaven("rusty_metal_02", (
        "4c887dd400ed8a5964377c65e20654262307d6888443eae85feb80cc6e72287a",
        "a7aa9c3e4b6859c723c8e9dc5b96d7ed6eed863271358a91641c727555da75ce",
        "500189e41e84d017937608171370b18e862d2c6d808c2b98963b8e23642b1cd4")), 2),
    # Car paint: a red tint on scanned metal under a smooth clear coat.
    Material("car_paint", AmbientCg(
        "Metal032", "4b8884843c490963d5734be036c35639d064e7a817eb61145322f69c6c19895a"), 3,
        base_color_factor=(0.8, 0.03, 0.04),
        extensions={"KHR_materials_clearcoat": {"clearcoatFactor": 1.0, "clearcoatRoughnessFactor": 0.03}}),
    Material("rubber", AmbientCg(
        "Rubber004", "dc1566f645f6ef7853bb3a3e7a15ef450edbb90cbd471c6097d44cd04521bea0"), 3),
    Material("leather", PolyHaven("brown_leather", (
        "b0de2403a31efa31e501b0028c0bd8e504d5bd6318f4a5ce90c550c3067f96d8",
        "3386277290af50b4d464dc9a9f195bbf8dd6f137b9ae0274552397d2f0135c98",
        "3c043ed2e4595e735c1cd013dacbcdfbaf8b2e5975b868d1dc188ecfe463f66d"), "albedo"), 4),
    Material("jacquard_fabric", PolyHaven("quatrefoil_jacquard_fabric", (
        "7ecc9e2c7f0e8640d229fefc7f97f0cb5615a73687c258d42072facc31f743cd",
        "56526e6c911b17e572a41aae99b0b09f8f67ac3be75b693435a529e2c4dddb5a",
        "1ccf792f6da201ed7a024f72f545255647fba0b02d5a552c8a10e1e4bc696580")), 3),
    Material("terracotta_tiles", PolyHaven("terracotta_floor_tiles", (
        "dd1adc1d35618db8fd58f2d22b51242bc570dc83c23518a1100d3570dfe05559",
        "7378375dd7d7ec01a33bce4fc679f8a10fad4085746c7ad698724e8ca1113807",
        "6a44f0a0cec7caab1f7fa0753a958dfd087d8a4dc7003b6fe394aa12b21040eb")), 2),
    # Back row, left to right.
    Material("marble", AmbientCg(
        "Marble012", "585c73d1e2dc8747074ef4fa4027795e3556fbe0fa43362c90c90b633f6956db"), 2),
    Material("rock", PolyHaven("marble_rock_01", (
        "503b267f22292390430a53812bc8cbcb5c85d62bd4e439d2a50bcb7501158649",
        "48a59c843509ec132b1819b65ab43bb2c8692f091add335b46b8dbd02d391d4d",
        "dd9a2e8fc0e8a39d0e926e06af591f1153672425a51bfcf42f164f154139b08f")), 2),
    Material("brick", PolyHaven("mixed_brick_wall", (
        "5c51b99820637dbc89486f7beee1d08aad9b934adf8952c950138224f9cdd2a9",
        "1f035a039ff7c01ffe863f3afa8e3db54ab59de1c69d0fb0232e1f841f294d76",
        "b9f4328a1a09fb369719d08c4dea0fdc5a1fa8ddb1af3d3ef3664103936c99ab")), 2),
    Material("concrete", PolyHaven("concrete_wall_006", (
        "daee26f5b5dae37e3fb2947c64f4045fd4e6d3b89884eb0d878ba6414746e8e8",
        "22bd9c17a6dfe3441f671cba1b40e2329767c79b6472004d1633aeac368d5210",
        "f1a60edecc22e1f6d0937ce4b65203e54a4b5d9abc720e5587d834a474ec6fe8")), 2),
    Material("cracked_plaster", PolyHaven("worn_cracked_plaster", (
        "26b3771611b553d87b8411d5dd20c64aec79e295b87f4f5f1b94dcb04157988a",
        "879136c54b32fa9029a5393d49b848f8a6039501a699c847f754388d69ead70a",
        "a33b2554c1f022e3001b43fb61d07ff079bf999c6433eed1efabd59d2d44eceb")), 2),
    Material("oak", PolyHaven("oak_veneer_01", (
        "0718c2e1a209afe6138ccb41d70e1a18cd825d1e73db33ad7cf80806fa9ce5a4",
        "e74a9d3ddcd86473a21815a28464f4dac4ceb8f86e7f170226dede8ed70d8eb9",
        "c1a3453f517fe566ca01f431c72b0ab29120ffce33922f88f3b1100a720b17ce")), 2),
    Material("painted_wood", PolyHaven("blue_painted_planks", (
        "9119f96962f9ebf7fc0b3b8bbdb95aef8422fcb92434331fb17bb56cf1847785",
        "89d6e8524189e29e9323bb5a8f25a2acf431e809f52e5559bdc4ddf4a88aea73",
        "8b79c62a55944f917af033cce42c223f172e4d19ab3ed6c04745a99acc405b71")), 2),
    Material("mud", PolyHaven("brown_mud_leaves_01", (
        "29c997d77f56e4ea16d3e998a306be0c17fddb28ab4822657c7cd8249040ffda",
        "b6ec386e00d9d2a1c3a1da6a98a67066b0dfaa88ddb779341df29700cf081bdf",
        "a80135a30b7ea0f29f093269acae10f83d327dcc0a20bc10083da59843988c15")), 2),
)
# fmt: on

LEVELS = {
    "material_samples": Level(
        PolyHavenSky("rural_asphalt_road", "325e8626aefa9cfdf66026bdfd669209d44cba1a32536e172db215e0e21a22d7"),
        sky_luminance_nits=15000.0,
        sky_yaw_deg=79.5,
        ev100=14.0,
        sun_rotation=(-45.44, -136.52, 0.0),
        sun_illuminance_lux=94000.0,
    ),
    "material_samples_studio": Level(
        PolyHavenSky("studio_small_09", "71a876b4315e691cc095e7340228dc9bc48417c26a681b4fc30938161fc85e39"),
        sky_luminance_nits=1000.0,
        sky_yaw_deg=0.0,
        ev100=9.5,
    ),
}


def sha256_of(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def download(name, url, sha256):
    path = DOWNLOADS / name
    if path.is_file() and sha256_of(path) == sha256:
        return
    print(f"[fetch_material_samples] downloading {url}")
    request = urllib.request.Request(url, headers={"User-Agent": "asset-fetch/1.0"})
    with urllib.request.urlopen(request, timeout=120) as response:
        path.write_bytes(response.read())
    if sha256_of(path) != sha256:
        path.unlink()
        sys.exit(f"{url} no longer has the pinned sha256: look at the new file, then update this script")


def sample_mesh(repeats):
    """(positions, normals, uvs, indices) of a sphere standing on a rounded cube, feet at y = 0."""
    positions, normals, uvs, indices = [], [], [], []

    def grid(columns, rows, vertex):
        first = len(positions)
        for row in range(rows + 1):
            for column in range(columns + 1):
                position, normal, uv = vertex(column / columns, row / rows)
                positions.append(position)
                normals.append(normal)
                uvs.append(uv)
        for row in range(rows):
            for column in range(columns):
                a = first + row * (columns + 1) + column
                b = a + columns + 1
                indices.extend((a, b, a + 1, a + 1, b, b + 1))

    def sphere(u, v):
        theta, phi = math.pi * v, 2.0 * math.pi * u
        normal = (math.sin(theta) * math.sin(phi), math.cos(theta), math.sin(theta) * math.cos(phi))
        center_y = CUBE_SIZE + SPHERE_RADIUS
        position = tuple(n * SPHERE_RADIUS + c for n, c in zip(normal, (0.0, center_y, 0.0), strict=True))
        return position, normal, (u * repeats, v * repeats * 0.5)

    grid(128, 64, sphere)

    half = CUBE_SIZE * 0.5
    uv_per_m = repeats / (2.0 * math.pi * SPHERE_RADIUS)
    # (right, up, outward) of each face, right x up = outward.
    faces = (
        ((1, 0, 0), (0, 1, 0), (0, 0, 1)),
        ((-1, 0, 0), (0, 1, 0), (0, 0, -1)),
        ((0, 0, -1), (0, 1, 0), (1, 0, 0)),
        ((0, 0, 1), (0, 1, 0), (-1, 0, 0)),
        ((1, 0, 0), (0, 0, -1), (0, 1, 0)),
        ((1, 0, 0), (0, 0, 1), (0, -1, 0)),
    )
    for right, up, outward in faces:

        def face(u, v, right=right, up=up, outward=outward):
            x, y = (u - 0.5) * CUBE_SIZE, (0.5 - v) * CUBE_SIZE
            on_cube = [right[i] * x + up[i] * y + outward[i] * half for i in range(3)]
            inner = [max(-half + CUBE_ROUNDING, min(half - CUBE_ROUNDING, c)) for c in on_cube]
            offset = [c - i for c, i in zip(on_cube, inner, strict=True)]
            length = math.sqrt(sum(c * c for c in offset))
            normal = tuple(c / length for c in offset)
            position = [i + n * CUBE_ROUNDING for i, n in zip(inner, normal, strict=True)]
            position[1] += half
            return tuple(position), normal, (x * uv_per_m, -y * uv_per_m)

        grid(48, 48, face)
    return positions, normals, uvs, indices


def write_gltf(material, directory, orm_file):
    positions, normals, uvs, indices = sample_mesh(material.repeats)
    chunks = [
        b"".join(struct.pack("<3f", *p) for p in positions),
        b"".join(struct.pack("<3f", *n) for n in normals),
        b"".join(struct.pack("<2f", *uv) for uv in uvs),
        struct.pack(f"<{len(indices)}I", *indices),
    ]
    (directory / f"{material.name}.bin").write_bytes(b"".join(chunks))
    views = []
    offset = 0
    for chunk, target in zip(chunks, (34962, 34962, 34962, 34963), strict=True):
        views.append({"buffer": 0, "byteOffset": offset, "byteLength": len(chunk), "target": target})
        offset += len(chunk)
    vertex = {"componentType": 5126, "count": len(positions)}
    bounds = {
        "min": [min(p[i] for p in positions) for i in range(3)],
        "max": [max(p[i] for p in positions) for i in range(3)],
    }
    gltf = {
        "asset": {"version": "2.0", "generator": "PlanaEngine fetch_material_samples.py", "copyright": "CC0-1.0"},
        "extensionsUsed": sorted(material.extensions),
        "scene": 0,
        "scenes": [{"nodes": [0]}],
        "nodes": [{"name": material.name, "mesh": 0}],
        "meshes": [
            {
                "name": material.name,
                "primitives": [
                    {"attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2}, "indices": 3, "material": 0}
                ],
            }
        ],
        "materials": [
            {
                "name": material.name,
                "pbrMetallicRoughness": {
                    "baseColorFactor": [*material.base_color_factor, 1.0],
                    "baseColorTexture": {"index": 0},
                    "metallicRoughnessTexture": {"index": 2},
                },
                "normalTexture": {"index": 1},
                "occlusionTexture": {"index": 2},
                "extensions": material.extensions,
            }
        ],
        "textures": [{"source": index, "sampler": 0} for index in range(3)],
        "samplers": [{"wrapS": 10497, "wrapT": 10497}],
        "images": [{"uri": uri} for uri in ("base_color.jpg", "normal.jpg", orm_file)],
        "buffers": [{"uri": f"{material.name}.bin", "byteLength": offset}],
        "bufferViews": views,
        "accessors": [
            {"bufferView": 0, "type": "VEC3", **vertex, **bounds},
            {"bufferView": 1, "type": "VEC3", **vertex},
            {"bufferView": 2, "type": "VEC2", **vertex},
            {"bufferView": 3, "type": "SCALAR", "componentType": 5125, "count": len(indices)},
        ],
    }
    path = directory / f"{material.name}.gltf"
    path.write_text(json.dumps(gltf, indent=1) + "\n", encoding="utf-8", newline="\n")
    return path


def write_readme(name, source, directory):
    directory.mkdir(parents=True, exist_ok=True)
    files = "\n".join(f"- {url} (sha256 {sha256})" for _, url, sha256 in source.downloads())
    (directory / "README.md").write_text(
        f"# {name}\n\n"
        f"Source: {source.page()}\n\n"
        f"License: CC0 1.0 (https://creativecommons.org/publicdomain/zero/1.0/)\n\n"
        f"Downloaded by fetch_material_samples.py from:\n\n{files}\n",
        encoding="utf-8",
        newline="\n",
    )


def default_cooker():
    name = "plana_cooker.exe" if os.name == "nt" else "plana_cooker"
    for preset in ("windows-release", "windows-debug", "headless-release", "headless-debug"):
        path = ROOT / "build" / preset / "bin" / name
        if path.is_file():
            return path
    sys.exit("plana_cooker not found: build first or pass --cooker")


def cook(cooker, source, logical_key, *options):
    subprocess.run(
        [cooker, "--input", source, "--output", ROOT / "content" / "cooked", "--prefix", logical_key, "--json"]
        + list(options),
        check=True,
        stdout=subprocess.DEVNULL,
    )


def box(name, position, scale, tint):
    return {
        "name": name,
        "components": {
            "MaterialOverride": {"tint_color": [*tint, 1.0]},
            "Mesh": {"mesh_asset_path": "engine://primitives/box"},
            "Transform": {"position": position, "scale": scale},
        },
    }


def shot(name, position, target, fov_y_deg, ev100, is_active=False):
    offset = [t - p for t, p in zip(target, position, strict=True)]
    pitch = math.degrees(math.atan2(offset[1], math.hypot(offset[0], offset[2])))
    yaw = math.degrees(math.atan2(-offset[0], -offset[2]))
    components = {
        "Camera": {} if is_active else {"is_active": False},
        "Exposure": {"ev100": ev100},
        "PostProcess": {"ao_enabled": True, "bloom_enabled": True, "bloom_intensity": 0.05},
        "Projection": {"far_plane_m": 300.0, "fov_y_deg": fov_y_deg, "near_plane_m": 0.05},
        "Transform": {"position": position, "rotation": [round(pitch, 4), round(yaw, 4), 0.0]},
    }
    if is_active:
        components["FreeFlyCamera"] = {}
    return {"name": f"Shot_{name}", "components": components}


def sample_position(index):
    """The level is seen from -Z, where +X is on the left."""
    row, column = divmod(index, COLUMNS)
    return [((COLUMNS - 1) * 0.5 - column) * COLUMN_SPACING, row * ROW_STEP_HEIGHT, row * ROW_SPACING]


def sky_and_sun(level):
    components = {
        "Environment": {
            "sky_luminance_nits": level.sky_luminance_nits,
            "sky_texture_path": f"engine://skies/{level.sky.asset}",
            "sky_yaw_deg": level.sky_yaw_deg,
        },
        "Transform": {},
    }
    if level.sun_rotation is None:
        components["DirectionalLight"] = {"enabled": False}  # A scene without one gets the engine's default sun.
    else:
        components["DirectionalLight"] = {
            "color": [1.0, 0.96, 0.9],
            "contact_shadow_length_m": 0.15,
            "illuminance_lux": level.sun_illuminance_lux,
            "shadow_max_distance_m": 40.0,
            "shadow_normal_bias": 0.012,
        }
        components["Transform"]["rotation"] = list(level.sun_rotation)
    return {"name": "SunAndSky", "components": components}


def build_scene(level_name):
    level = LEVELS[level_name]
    width = COLUMNS * COLUMN_SPACING
    entities = [
        shot("Wide", [0.0, 2.1, -8.0], [0.0, 1.3, 0.6], 33.0, level.ev100, is_active=True),
    ]
    # Four neighboring samples per shot.
    for name, first in (("Metals", 0), ("Soft", 4), ("Stone", 8), ("Wood", 12)):
        left, right = sample_position(first), sample_position(first + 3)
        center = [(left[0] + right[0]) * 0.5, left[1] + 0.68, left[2]]
        entities.append(shot(name, [center[0], center[1] + 0.35, center[2] - 3.4], center, 42.0, level.ev100))
    # One sample filling the frame.
    for name in ("car_paint", "leather", "brick"):
        x, y, z = sample_position([material.name for material in MATERIALS].index(name))
        title = "".join(part.capitalize() for part in name.split("_"))
        entities.append(shot(title, [x - 0.35, y + 1.1, z - 1.35], [x, y + 0.9, z], 35.0, level.ev100))
    entities += [
        sky_and_sun(level),
        {
            "name": "SamplesProbe",
            "components": {
                "ReflectionProbe": {"blend_distance_m": 0.5, "half_extents_m": [width * 0.5 + 1.0, 2.0, 2.5]},
                "Transform": {"position": [0.0, 1.9, 0.0]},
            },
        },
        box("Floor", [0.0, -0.05, 0.0], [60.0, 0.1, 60.0], (0.18, 0.18, 0.18)),
        box(
            "BackRowStep",
            [0.0, ROW_STEP_HEIGHT * 0.5, ROW_SPACING],
            [width, ROW_STEP_HEIGHT, 1.0],
            (0.12, 0.12, 0.12),
        ),
    ]
    for index, material in enumerate(MATERIALS):
        entities.append(
            {
                "name": f"Sample_{material.name}",
                "components": {
                    "Mesh": {"mesh_asset_path": f"engine://materials/{material.name}"},
                    "Transform": {"position": sample_position(index)},
                },
            }
        )
    return {"schema_version": 5, "scene_name": level_name, "entities": entities}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument(
        "--cooker", type=pathlib.Path, help="plana_cooker executable (default: the first one under build/)"
    )
    args = parser.parse_args()
    cooker = args.cooker or default_cooker()

    DOWNLOADS.mkdir(parents=True, exist_ok=True)
    skies = [level.sky for level in LEVELS.values()]
    for source in [material.source for material in MATERIALS] + skies:
        for name, url, sha256 in source.downloads():
            download(name, url, sha256)

    for material in MATERIALS:
        print(f"[fetch_material_samples] building {material.name}")
        directory = MATERIALS_DIRECTORY / material.name
        write_readme(material.name, material.source, directory)
        gltf_path = write_gltf(material, directory, material.source.write_maps(directory))
        cook(cooker, gltf_path, f"engine://materials/{material.name}", "--compress-textures")
    for sky in skies:
        print(f"[fetch_material_samples] cooking {sky.asset}")
        write_readme(sky.asset, sky, SKIES_DIRECTORY / sky.asset)
        cook(cooker, DOWNLOADS / sky.downloads()[0][0], f"engine://skies/{sky.asset}")

    SCENES_DIRECTORY.mkdir(parents=True, exist_ok=True)
    for level_name in LEVELS:
        path = SCENES_DIRECTORY / f"{level_name}.scene.json"
        write_canonical(path, build_scene(level_name))
        print(f"[fetch_material_samples] wrote {path}")


if __name__ == "__main__":
    main()

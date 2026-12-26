#!/usr/bin/env python3
"""Builds the material library: a few CC0 scans, and every variant of them (wet, dirty, worn, painted) from one shader.

    python scripts/content/material_library.py  # needs a built plana_cooker, Pillow and numpy
    python scripts/content/material_library.py --only brick,metal --no-compress  # while tuning a material
    python scripts/capture/lookdev_capture.py --label library --presets day,night,indoor \\
        --scene-dir engine://local/scenes/material_library

    python scripts/content/material_library.py --game games/<name> --pick brick/wet,metal/rusted

The last one puts only the picked materials into a game's content/materials/library/, to be committed with the game; its
build cooks them. The rest writes a showroom, all of it gitignored (AGENTS.md rule `local-only-content`):
  downloads/material_library/                    the downloaded files, checked against the sha256 below and reused
  content/local/material_library/<scan>/         README.md, maps.glb and one .material.json per variant
  content/cooked/                                keys engine://material_library/<scan>/<variant>
  content/local/scenes/material_library/         the showroom under three lights, one Shot_<scan> camera per scan

content/shaders/LayeredSurface.slang makes the variants; content/shaders/CeramicTile.slang needs no scan at all.
The scans come from Poly Haven, which publishes under CC0 1.0. `tile_m` is the size of one repeat in meters: a surface W
meters wide takes a MaterialOverride uv_scale of W / tile_m.
"""

import argparse
import itertools
import json
import math
import os
import pathlib
import struct
import sys
from dataclasses import dataclass

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "check"))
from cc0_assets import (  # noqa: E402
    LOCAL_CONTENT,
    POLY_HAVEN_FILES,
    cook,
    default_cooker,
    download_all,
    look_rotation,
    write_readme,
)
from downloads_directory import downloads_directory  # noqa: E402
from format_json import write_canonical  # noqa: E402

DOWNLOADS = downloads_directory() / "material_library"
LIBRARY = LOCAL_CONTENT / "material_library"
LIBRARY_KEY = "engine://material_library"
GAME_LIBRARY = "materials/library"
SCENES = LOCAL_CONTENT / "scenes" / "material_library"
PINS = json.loads(pathlib.Path(__file__).with_name("material_library_pins.json").read_text(encoding="utf-8"))

MINERAL, PAINTED, WOOD, CLOTH, STEEL, PLASTER = range(6)  # the Kind* values of LayeredSurface.slang
SCAN_MAPS = ("color", "normal", "arm", "height")


@dataclass(frozen=True)
class Scan:
    """Color, OpenGL normal, "arm" (occlusion, roughness, metallic) and height of one Poly Haven texture."""

    asset: str

    def page(self):
        return f"https://polyhaven.com/a/{self.asset}"

    def downloads(self):
        files = PINS[self.asset]
        resolution = files["color"][0].rsplit("_", 1)[1].split(".")[0]
        base = f"{POLY_HAVEN_FILES}/Textures/jpg/{resolution}/{self.asset}"
        return [(name, f"{base}/{name}", sha256) for name, sha256 in (files[role] for role in SCAN_MAPS)]


@dataclass(frozen=True)
class Variant:
    name: str
    wet: float = 0.0
    dirt: float = 0.0
    wear: float = 0.0
    kind: int | None = None  # default: the kind of its Base
    color: tuple[float, float, float] = (1.0, 1.0, 1.0)  # linear: paint under PAINTED, else multiplies the scan


@dataclass(frozen=True)
class Base:
    name: str
    scan: str | None  # None: computed by CeramicTile.slang
    tile_m: float
    kind: int
    variants: tuple[Variant, ...]
    gain: tuple[float, float, float] = (1.0, 1.0, 1.0)  # linear, for a scan darker or more colorful than its material
    is_dyed: bool = False  # the scan's own color is taken out, so `color` is the color of the cloth
    paint_over_yellow: tuple[float, float, float] | None = None  # linear: the scan's yellow paint gets this color
    piece_spread: float = 0.0  # how much further apart in color and shine the bricks are set than in the scan


LIBRARY_BASES = (
    Base("concrete_wall", "concrete_wall_008", 2.71, MINERAL, (
        Variant("clean"), Variant("wet", wet=0.7), Variant("dirty", dirt=0.45), Variant("worn", wear=0.5, dirt=0.2),
        Variant("painted_green", kind=PAINTED, wear=0.2, dirt=0.25, color=(0.12, 0.2, 0.15))), gain=(0.95, 1.0, 1.3)),
    Base("concrete_floor", "concrete_floor_worn_001", 3.0, MINERAL, (
        Variant("clean"), Variant("puddles", wet=0.95), Variant("dirty", dirt=0.45),
        Variant("worn", wear=0.5, dirt=0.2),
        Variant("painted_red", kind=PAINTED, wear=0.3, dirt=0.3, color=(0.22, 0.05, 0.035))), gain=(2.6, 2.6, 2.6)),
    Base("concrete_paving", "granular_concrete", 2.4, MINERAL, (
        Variant("clean"), Variant("wet", wet=0.8), Variant("dirty", dirt=0.45), Variant("worn", wear=0.5, dirt=0.2),
        Variant("painted_red", kind=PAINTED, wear=0.3, dirt=0.2, color=(0.24, 0.055, 0.04))), gain=(1.95, 2.15, 2.6)),
    Base("concrete_slab", "damaged_concrete_floor_02", 2.0, MINERAL, (
        Variant("clean"), Variant("wet", wet=0.8), Variant("dirty", dirt=0.45), Variant("worn", wear=0.5, dirt=0.2)),
        gain=(2.39, 3.02, 3.68)),
    Base("painted_floor", "painted_concrete_02", 2.0, MINERAL, (
        Variant("clean"), Variant("wet", wet=0.8), Variant("dirty", dirt=0.45)), gain=(1.32, 1.48, 1.76)),
    Base("plaster", "painted_plaster_wall", 2.0, MINERAL, (
        Variant("clean"), Variant("damp", wet=0.45, dirt=0.25), Variant("dirty", dirt=0.45),
        Variant("worn", wear=0.45, dirt=0.25),
        Variant("painted_mint", kind=PAINTED, wear=0.25, dirt=0.35, color=(0.27, 0.4, 0.34)))),
    Base("old_plaster", "grey_plaster_02", 1.0, MINERAL, (
        Variant("clean"), Variant("wet", wet=0.75), Variant("dirty", dirt=0.45), Variant("worn", wear=0.5))),
    Base("damaged_plaster", "damaged_plaster", 1.85, MINERAL, (
        Variant("clean"), Variant("wet", wet=0.75), Variant("dirty", dirt=0.45)), gain=(1.4, 1.3, 1.09)),
    Base("brick", "brick_wall_006", 3.0, MINERAL, (
        Variant("clean"), Variant("wet", wet=0.75), Variant("sooty", dirt=0.65), Variant("worn", wear=0.5),
        Variant("painted_white", kind=PAINTED, wear=0.3, dirt=0.35, color=(0.6, 0.58, 0.53))),
        gain=(0.86, 1.06, 1.4), piece_spread=0.8),
    Base("granite", "granite_tile_03", 1.8, MINERAL, (
        Variant("clean"), Variant("wet", wet=0.85), Variant("dirty", dirt=0.45), Variant("worn", wear=0.35))),
    Base("floor_tile", "interior_tiles", 1.9, MINERAL, (
        Variant("clean"), Variant("wet", wet=0.85), Variant("dirty", dirt=0.45), Variant("worn", wear=0.25, dirt=0.4))),
    Base("wood_floor", "wood_floor_worn", 2.0, WOOD, (
        Variant("clean"), Variant("wet", wet=0.8), Variant("dirty", dirt=0.45), Variant("worn", wear=0.7, dirt=0.15),
        Variant("dark", color=(0.36, 0.26, 0.2))), gain=(0.85, 1.1, 1.9)),
    Base("old_planks", "dark_wooden_planks", 2.0, WOOD, (
        Variant("clean"), Variant("wet", wet=0.8), Variant("dirty", dirt=0.45), Variant("worn", wear=0.8),
        Variant("painted_white", kind=PAINTED, wear=0.25, dirt=0.35, color=(0.58, 0.55, 0.49)))),
    Base("metal", "rust_coarse_01", 1.0, PAINTED, (
        Variant("painted_new", color=(0.42, 0.035, 0.025)),
        Variant("painted_chipped", wear=0.18, dirt=0.15, color=(0.05, 0.13, 0.1)),
        Variant("steel", kind=STEEL, color=(0.53, 0.51, 0.49)),
        Variant("steel_rusty", kind=STEEL, wear=0.45, dirt=0.1, color=(0.5, 0.48, 0.46)),
        Variant("rusted", wear=1.0))),
    Base("rusted_paint", "rusty_metal_03", 1.35, MINERAL, (
        Variant("clean"), Variant("wet", wet=0.8), Variant("dirty", dirt=0.45)),
        gain=(1.2, 1.25, 2.2), paint_over_yellow=(0.062, 0.165, 0.125)),
    Base("corrugated_iron", "corrugated_iron_02", 2.7, MINERAL, (
        Variant("clean"), Variant("wet", wet=0.75), Variant("dirty", dirt=0.45),
        Variant("painted_blue", kind=PAINTED, wear=0.2, dirt=0.3, color=(0.04, 0.1, 0.18)))),
    Base("asphalt", "asphalt_02", 3.0, MINERAL, (
        Variant("clean"), Variant("damp", wet=0.45), Variant("puddles", wet=0.85), Variant("dirty", dirt=0.45))),
    Base("linen", "rough_linen", 0.27, CLOTH, (
        Variant("white", color=(0.78, 0.76, 0.71)), Variant("navy", color=(0.035, 0.055, 0.12)),
        Variant("worn", wear=0.6, color=(0.09, 0.16, 0.11)), Variant("stained", dirt=0.55, color=(0.7, 0.66, 0.57)),
        Variant("wet", wet=0.7, color=(0.35, 0.05, 0.04))), is_dyed=True),
    Base("leather", "brown_leather", 0.4, CLOTH, (
        Variant("brown", color=(0.12, 0.052, 0.024)), Variant("black", color=(0.022, 0.021, 0.02)),
        Variant("worn", wear=0.45, color=(0.15, 0.065, 0.03)),
        Variant("dirty", dirt=0.5, color=(0.2, 0.1, 0.045))), is_dyed=True),
    Base("mud", "brown_mud_02", 1.3, MINERAL, (
        Variant("clean"), Variant("damp", wet=0.5), Variant("puddles", wet=0.95))),
    Base("ceramic_tile", None, 1.0, MINERAL, (
        Variant("white", color=(0.78, 0.78, 0.75)), Variant("white_dirty", dirt=0.6, color=(0.78, 0.78, 0.75)),
        Variant("white_broken", wear=0.7, dirt=0.4, color=(0.74, 0.74, 0.7)),
        Variant("green_wet", wet=0.7, color=(0.1, 0.27, 0.19)))),
)  # fmt: skip


def write_maps_glb(path, images):
    """A 1 m square with the maps on it: only a glTF tells the cooker which image is a normal map, and one file with the
    images inside keeps a game's build from cooking each image once more on its own."""
    blobs = [
        struct.pack("<12f", -0.5, 0, 0, 0.5, 0, 0, 0.5, 1, 0, -0.5, 1, 0),
        struct.pack("<12f", *(0, 0, 1) * 4),
        struct.pack("<8f", 0, 1, 1, 1, 1, 0, 0, 0),
        struct.pack("<6H", 0, 1, 2, 0, 2, 3),
        *(data for _, data in images),
    ]
    blobs = [blob + bytes(-len(blob) % 4) for blob in blobs]
    offsets = [0, *itertools.accumulate(len(blob) for blob in blobs)]
    first_image = len(blobs) - len(images)
    gltf = {
        "asset": {"version": "2.0"},
        "scene": 0,
        "scenes": [{"nodes": [0]}],
        "nodes": [{"mesh": 0}],
        "meshes": [{"primitives": [{
            "attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2}, "indices": 3, "material": 0}]}],
        "materials": [{
            "pbrMetallicRoughness": {
                "metallicFactor": 1.0, "roughnessFactor": 1.0,
                "baseColorTexture": {"index": 0}, "metallicRoughnessTexture": {"index": 2}},
            "normalTexture": {"index": 1},
            "occlusionTexture": {"index": 2}}],
        "textures": [{"source": index, "sampler": 0} for index in range(3)],
        "samplers": [{"wrapS": 10497, "wrapT": 10497}],
        "images": [
            {"bufferView": first_image + index, "mimeType": media} for index, (media, _) in enumerate(images)],
        "buffers": [{"byteLength": offsets[-1]}],
        "bufferViews": [
            {"buffer": 0, "byteOffset": offsets[index], "byteLength": len(blob)} for index, blob in enumerate(blobs)],
        "accessors": [
            {"bufferView": 0, "componentType": 5126, "count": 4, "type": "VEC3",
             "min": [-0.5, 0, 0], "max": [0.5, 1, 0]},
            {"bufferView": 1, "componentType": 5126, "count": 4, "type": "VEC3"},
            {"bufferView": 2, "componentType": 5126, "count": 4, "type": "VEC2"},
            {"bufferView": 3, "componentType": 5123, "count": 6, "type": "SCALAR"}],
    }  # fmt: skip
    header = json.dumps(gltf, separators=(",", ":")).encode()
    header += b" " * (-len(header) % 4)
    binary = b"".join(blobs)
    path.write_bytes(
        struct.pack("<4sII", b"glTF", 2, 12 + 8 + len(header) + 8 + len(binary))
        + struct.pack("<I4s", len(header), b"JSON")
        + header
        + struct.pack("<I4s", len(binary), b"BIN\0")
        + binary
    )


def material_of(base, variant, library_key):
    kind = base.kind if variant.kind is None else variant.kind
    material = {
        "schema_version": 1,
        "base_color": [*variant.color, 1.0],
        "roughness": 0.42 if kind == PAINTED else 1.0,
        "custom_params": [variant.wet, variant.dirt, variant.wear, float(kind)],
    }
    if base.scan is None:
        return material | {
            "custom_shader": "engine://shaders/CeramicTile.slang",
            "custom_params": [variant.wet, variant.dirt, variant.wear, 0.0],
        }
    maps = f"{library_key}/{base.name}/maps.glb"
    return material | {
        "custom_shader": "engine://shaders/LayeredSurface.slang",
        "metallic": 1.0,
        "albedo_texture": f"{maps}/tex_0_albedo",
        "normal_texture": f"{maps}/tex_1_normal",
        "orm_texture": f"{maps}/orm_mat_0",
        "custom_texture": f"{library_key}/layer_noise.png",
    }


def write_library(chosen, directory, library_key, texture_size):
    """The source files of `chosen` (base and variants), named in the .material.json files by keys under library_key."""
    import material_library_maps  # noqa: PLC0415  (only building needs Pillow and numpy)

    scans = [Scan(base.scan) for base, _ in chosen if base.scan is not None]
    download_all(scans, DOWNLOADS)
    if scans:
        material_library_maps.write_layer_noise(directory / "layer_noise.png")
    for base, variants in chosen:
        folder = directory / base.name
        folder.mkdir(parents=True, exist_ok=True)
        if base.scan is not None:
            write_readme(base.name, Scan(base.scan), folder)
            sources = [DOWNLOADS / name for name, _, _ in Scan(base.scan).downloads()]
            write_maps_glb(
                folder / "maps.glb",
                material_library_maps.pack_maps(
                    sources, base.gain, base.is_dyed, texture_size, base.piece_spread, base.paint_over_yellow
                ),
            )
        for variant in variants:
            write_canonical(folder / f"{variant.name}.material.json", material_of(base, variant, library_key))


def cook_library(bases, cooker, compression):
    noise = LIBRARY / "layer_noise.png"
    if noise.is_file():
        cook(cooker, noise, f"{LIBRARY_KEY}/layer_noise.png", *compression)
    cook(cooker, pathlib.Path(__file__).with_name("shader_ball") / "shader_ball.gltf", BALL_KEY)
    for base in bases:
        print(f"[material_library] cooking {base.name}")
        if base.scan is not None:
            cook(cooker, LIBRARY / base.name / "maps.glb", f"{LIBRARY_KEY}/{base.name}/maps.glb", *compression)
        for variant in base.variants:
            source = LIBRARY / base.name / f"{variant.name}.material.json"
            cook(cooker, source, f"{LIBRARY_KEY}/{base.name}/{variant.name}.material.json")


def pick_variants(text):
    """[(base, variants)] of a comma list of <base>/<variant>, or <base> for all its variants."""
    bases = {base.name: base for base in LIBRARY_BASES}
    picked = {}
    for item in filter(None, (part.strip() for part in text.split(","))):
        base_name, _, variant_name = item.partition("/")
        if base_name not in bases:
            sys.exit(f"unknown material {base_name} (choose from {', '.join(bases)})")
        variants = {variant.name: variant for variant in bases[base_name].variants}
        if variant_name and variant_name not in variants:
            sys.exit(f"unknown variant {item} (choose from {', '.join(variants)})")
        names = [variant_name] if variant_name else list(variants)
        picked.setdefault(base_name, {}).update((name, variants[name]) for name in names)
    return [(bases[name], tuple(variants.values())) for name, variants in picked.items()]


STATION_SPACING_M = 14.0
SAMPLE_SPACING_M = 1.5
PANEL_M = (1.4, 1.7)
SLAB_DEPTH_M = 1.3
BALL_KEY = f"{LIBRARY_KEY}/shader_ball"
BALL_SCALE = 0.62
BALL_UV_M = 1.9  # meters of surface under one UV unit of the shader ball at scale 1


def entity(name, **components):
    return {"name": name, "components": components}


def sample(base, variant, x):
    """A wall panel, a floor slab and a shader ball, all at the scan's real size. Seen from -Z."""
    key = f"{LIBRARY_KEY}/{base.name}/{variant.name}.material.json"
    width, height = PANEL_M

    def material(u_m, v_m):
        return {"material_asset_path": key, "uv_scale": [round(u_m / base.tile_m, 4), round(v_m / base.tile_m, 4)]}

    label = f"{base.name}_{variant.name}"
    box = {"mesh_asset_path": "engine://primitives/box"}
    ball_m = BALL_UV_M * BALL_SCALE
    return [
        entity(f"Wall_{label}", Mesh=box, MaterialOverride=material(width, height),
               Transform={"position": [x, height * 0.5, 0.05], "scale": [width, height, 0.1]}),
        entity(f"Floor_{label}", Mesh=box, MaterialOverride=material(width, SLAB_DEPTH_M),
               Transform={"position": [x, 0.0, -0.5 * SLAB_DEPTH_M], "scale": [width, 0.06, SLAB_DEPTH_M]}),
        entity(f"Ball_{label}", Mesh={"mesh_asset_path": BALL_KEY}, MaterialOverride=material(ball_m, ball_m),
               Transform={"position": [x, 0.03, -0.62], "scale": [BALL_SCALE] * 3}),
    ]  # fmt: skip


def station_x(index):
    return index * STATION_SPACING_M


def shot(name, position, target, ev100, is_active, fov_y_deg):
    offset = [t - p for t, p in zip(target, position, strict=True)]
    camera = entity(
        f"Shot_{name}",
        Camera={} if is_active else {"is_active": False},
        DepthOfField={"aperture_f_stop": 64.0, "focus_distance_m": round(math.hypot(*offset), 4)},
        Exposure={"ev100": ev100},
        PostProcess={"ao_enabled": True, "bloom_enabled": True, "bloom_intensity_scale": 0.03},
        Projection={"far_plane_m": 300.0, "fov_y_deg": fov_y_deg, "near_plane_m": 0.05},
        Transform={"position": position, "rotation": look_rotation(position, target)},
    )
    if is_active:
        camera["components"]["FreeFlyCamera"] = {}
    return camera


def day_lights():
    # The sun stands where the panorama shows it, as in fetch_material_samples.py.
    return [entity(
        "SunAndSky",
        DirectionalLight={"color": [1.0, 0.96, 0.9], "contact_shadow_length_m": 0.15, "illuminance_lux": 94000.0,
                          "shadow_max_distance_m": 30.0, "shadow_normal_bias_m": 0.012},
        Environment={"sky_luminance_nits": 15000.0,
                     "sky_texture_path": "engine://skies/rural_asphalt_road_1k/rural_asphalt_road_1k.hdr",
                     "sky_yaw_deg": 79.5},
        Transform={"rotation": [-45.44, -136.52, 0.0]},
    )]  # fmt: skip


def night_lights():
    lights = [entity(
        "MoonAndSky",
        DirectionalLight={"color": [0.62, 0.72, 1.0], "illuminance_lux": 6.0, "shadow_max_distance_m": 30.0},
        Environment={"ground_color": [0.05, 0.05, 0.06], "sky_horizon_color": [0.08, 0.1, 0.2],
                     "sky_luminance_nits": 0.6, "sky_zenith_color": [0.02, 0.04, 0.12]},
        Transform={"rotation": [-37.0, -150.0, 0.0]},
    )]  # fmt: skip
    for index, base in enumerate(LIBRARY_BASES):
        position = [station_x(index) + 2.6, 2.7, -2.4]
        lights.append(entity(
            f"StreetLamp_{base.name}",
            SpotLight={"cast_shadows": True, "color": [1.0, 0.78, 0.52], "inner_cone_deg": 40.0,
                       "intensity_lm": 9000.0, "outer_cone_deg": 65.0, "volumetric_scale": 0.0},
            Transform={"position": position,
                       "rotation": look_rotation(position, [station_x(index) - 0.6, 0.5, -0.2])},
        ))  # fmt: skip
    return lights


def indoor_lights():
    lights = [entity(
        "Room",
        Environment={"ground_color": [0.25, 0.22, 0.19], "sky_horizon_color": [0.62, 0.6, 0.56],
                     "sky_luminance_nits": 25.0, "sky_zenith_color": [0.5, 0.5, 0.5]},
        Transform={},
    )]  # fmt: skip
    for index, base in enumerate(LIBRARY_BASES):
        # A ceiling lamp close to the wall: its grazing light shows every bump.
        position = [station_x(index), 2.9, -0.75]
        lights.append(entity(
            f"CeilingLamp_{base.name}",
            SpotLight={"cast_shadows": True, "color": [1.0, 0.95, 0.88], "inner_cone_deg": 55.0,
                       "intensity_lm": 9000.0, "outer_cone_deg": 78.0, "volumetric_scale": 0.0},
            Transform={"position": position, "rotation": [-90.0, 0.0, 0.0]},
        ))  # fmt: skip
    return lights


def write_scene(name, ev100, lights):
    entities = []
    for index, base in enumerate(LIBRARY_BASES):
        center = station_x(index)
        entities.append(shot(base.name, [center, 1.55, -8.2], [center, 0.8, -0.3], ev100, index == 0, 20.0))
        near = [round(center + SAMPLE_SPACING_M * 0.5, 4), 0.95, -3.0]
        entities.append(shot(f"{base.name}_near", near, [near[0], 0.55, -0.1], ev100, False, 30.0))
    entities += lights
    entities.append(entity(
        "Ground", Mesh={"mesh_asset_path": "engine://primitives/box"},
        MaterialOverride={"tint_color": [0.16, 0.16, 0.16, 1.0]},
        Transform={"position": [station_x(len(LIBRARY_BASES) // 2), -0.06, 0.0], "scale": [300.0, 0.1, 60.0]},
    ))  # fmt: skip
    for index, base in enumerate(LIBRARY_BASES):
        for column, variant in enumerate(base.variants):
            # +X is on the left of a viewer at -Z.
            x = station_x(index) + ((len(base.variants) - 1) * 0.5 - column) * SAMPLE_SPACING_M
            entities += sample(base, variant, round(x, 4))
    SCENES.mkdir(parents=True, exist_ok=True)
    write_canonical(SCENES / f"lookdev_{name}.scene.json", {
        "schema_version": 5, "scene_name": f"material_library_{name}", "entities": entities})  # fmt: skip


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument(
        "--cooker", type=pathlib.Path, help="plana_cooker executable (default: the first one under build/)"
    )
    parser.add_argument("--only", default="", help="comma list of materials to build (default: all)")
    parser.add_argument("--no-compress", action="store_true", help="skip the slow BC7/BC5 encoding")
    parser.add_argument("--game", type=pathlib.Path, help="game folder that gets the materials of --pick")
    parser.add_argument("--pick", default="", help="with --game: comma list of <material>/<variant>, or <material>")
    parser.add_argument("--texture-size", type=int, default=2048, help="largest width of a map, in pixels")
    args = parser.parse_args()
    if bool(args.game) != bool(args.pick):
        parser.error("--game and --pick go together")
    if args.game:
        if not (args.game / "plana_project.json").is_file():
            sys.exit(f"{args.game} is not a game folder: it has no plana_project.json")
        chosen = pick_variants(args.pick)
        write_library(chosen, args.game / "content" / GAME_LIBRARY, f"game://{GAME_LIBRARY}", args.texture_size)
        for base, variants in chosen:
            for variant in variants:
                key = f"game://{GAME_LIBRARY}/{base.name}/{variant.name}.material.json"
                print(f"{key}  (uv_scale = meters / {base.tile_m})")
        return

    cooker = args.cooker or default_cooker()
    bases = [base for base, _ in pick_variants(args.only)] or LIBRARY_BASES
    write_library([(base, base.variants) for base in bases], LIBRARY, LIBRARY_KEY, args.texture_size)
    cook_library(bases, cooker, [] if args.no_compress else ["--compress-textures"])
    write_scene("day", 14.3, day_lights())
    write_scene("night", 5.0, night_lights())
    write_scene("indoor", 7.0, indoor_lights())


if __name__ == "__main__":
    main()

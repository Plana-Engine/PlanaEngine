#!/usr/bin/env python3
"""Generates the particle showcase scene and its glass pane prop (CC0, fully procedural, standard library only).

Output (deterministic, re-runnable):
  content/models/particle_showcase_glass/particle_showcase_glass.gltf + .bin
  content/scenes/particle_showcase.scene.json

The scene shows the sample effects in content/particles/showcase/ at dusk in light haze (fog profile light_haze),
in three rows.
Front row, the elements (left to right):
  - water_fountain.particle.json  a stretched water jet and drops falling under gravity, with lit mist
  - fire_pillar.particle.json     a tall flipbook flame column over a bright core, with rising sparks
  - metal_shards.particle.json    spinning lit metal shards with glints and a flash, bursting again every 1.8 s
  - falling_leaves.particle.json  lit leaves drifting down from a tree, turning as they fall
  - earth_rubble.particle.json    rock chunks thrown up with a cloud of brown dust, every 2.2 s
Middle row:
  - campfire.particle.json        flipbook flames (additive), stretched embers, lit smoke; a warm point light
  - welding_sparks.particle.json  stretched sparks falling under gravity, with a flash
  - magic_aura.particle.json      spinning stars over soft glow dots (sort_priority 1); a green point light
  - steam_vent.particle.json      lit steam behind a glass pane (transparent surface and particles sorted together)
  - dust_motes.particle.json      lit motes drifting over the whole set, caught by the lights and the haze
  - mesh_debris.particle.json     a crate burst into spinning wooden splinters and stones (mesh particles that cast
                                  shadows) in a puff of dust, every 2.5 s
Back row:
  - smoke_plume.particle.json     a dark lit smoke column that thins and lightens as it rises
  - explosion.particle.json       flash, flipbook fireball, sparks, debris and smoke, every 3 s
  - blood_splatter.particle.json  stretched droplets, chunks and mist from a target dummy, every 1.6 s
  - light_ribbons.particle.json   four glowing ribbons arcing out of a pedestal in four directions
In the sky, fireworks.particle.json: red, gold and blue shells of stretched sparks and glitter, each on its own
burst interval.
Falling sparks, shards, rocks, droplets and debris bounce off the ground and props (DepthCollision).
The effects are hand-written files; this script only places them. The glass pane is one double-sided quad with an
alpha-blended material (cooked key engine://models/particle_showcase_glass/mesh_0, material mat_0).

Usage: python scripts/generate_particle_showcase.py
"""

import json
import os
import struct
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from generate_character_closeup_scene import look_at_quat, primitive, transform  # noqa: E402
from sample_scene_parts import write_scene  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GLASS_DIRECTORY = os.path.join(ROOT, "content", "models", "particle_showcase_glass")
SCENE_PATH = os.path.join(ROOT, "content", "scenes", "particle_showcase.scene.json")

GLASS_HALF_WIDTH = 1.2
GLASS_HEIGHT = 2.4
UP = [0.7071068, -0.7071068, 0.0, 0.0]  # entity +Z (emission axis) turned to world +Y


def uuid(index):
    return f"00000000-0000-4000-8000-{0xC00 + index:012x}"


def write_glass():
    positions = [
        (-GLASS_HALF_WIDTH, 0.0, 0.0),
        (GLASS_HALF_WIDTH, 0.0, 0.0),
        (GLASS_HALF_WIDTH, GLASS_HEIGHT, 0.0),
        (-GLASS_HALF_WIDTH, GLASS_HEIGHT, 0.0),
    ]
    normals = [(0.0, 0.0, 1.0)] * 4
    uvs = [(0.0, 1.0), (1.0, 1.0), (1.0, 0.0), (0.0, 0.0)]
    indices = [0, 1, 2, 0, 2, 3]
    chunks = [
        b"".join(struct.pack("<3f", *p) for p in positions),
        b"".join(struct.pack("<3f", *n) for n in normals),
        b"".join(struct.pack("<2f", *uv) for uv in uvs),
        b"".join(struct.pack("<I", i) for i in indices),
    ]
    binary = bytearray()
    views = []
    for chunk, target in zip(chunks, (34962, 34962, 34962, 34963), strict=True):
        views.append({"buffer": 0, "byteOffset": len(binary), "byteLength": len(chunk), "target": target})
        binary.extend(chunk)
    gltf = {
        "asset": {
            "version": "2.0",
            "generator": "PlanaEngine scripts/generate_particle_showcase.py",
            "copyright": "CC0-1.0",
        },
        "scene": 0,
        "scenes": [{"name": "ParticleShowcaseGlass", "nodes": [0]}],
        "nodes": [{"name": "GlassPane", "mesh": 0}],
        "meshes": [
            {
                "name": "GlassPane",
                "primitives": [
                    {"attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2}, "indices": 3, "material": 0}
                ],
            }
        ],
        "materials": [
            {
                "name": "Glass",
                "pbrMetallicRoughness": {
                    "baseColorFactor": [0.55, 0.72, 0.8, 0.22],
                    "metallicFactor": 0.0,
                    "roughnessFactor": 0.05,
                },
                "alphaMode": "BLEND",
                "doubleSided": True,
            }
        ],
        "buffers": [{"uri": "particle_showcase_glass.bin", "byteLength": len(binary)}],
        "bufferViews": views,
        "accessors": [
            {
                "bufferView": 0,
                "componentType": 5126,
                "count": 4,
                "type": "VEC3",
                "min": [-GLASS_HALF_WIDTH, 0.0, 0.0],
                "max": [GLASS_HALF_WIDTH, GLASS_HEIGHT, 0.0],
            },
            {"bufferView": 1, "componentType": 5126, "count": 4, "type": "VEC3"},
            {"bufferView": 2, "componentType": 5126, "count": 4, "type": "VEC2"},
            {"bufferView": 3, "componentType": 5125, "count": 6, "type": "SCALAR"},
        ],
    }
    os.makedirs(GLASS_DIRECTORY, exist_ok=True)
    with open(os.path.join(GLASS_DIRECTORY, "particle_showcase_glass.bin"), "wb") as handle:
        handle.write(bytes(binary))
    with open(
        os.path.join(GLASS_DIRECTORY, "particle_showcase_glass.gltf"), "w", encoding="utf-8", newline="\n"
    ) as handle:
        json.dump(gltf, handle, indent=1)
        handle.write("\n")


def effect(index, name, position, rotation=UP):
    return {
        "uuid": uuid(index),
        "name": name,
        "tag": "Effect",
        "components": {
            "ParticleEffect": {"effect_path": f"engine://particles/showcase/{name}.particle.json", "enabled": True},
            "Transform": transform(position, rotation),
        },
    }


def point_light(index, name, position, color, lumens, range_m):
    return {
        "uuid": uuid(index),
        "name": name,
        "tag": "Lighting",
        "components": {
            "PointLight": {
                "cast_shadows": True,
                "color": list(color),
                "enabled": True,
                "intensity_lm": lumens,
                "range_m": range_m,
                "volumetric_scale": 1.0,
            },
            "Transform": transform(position),
        },
    }


def prop(index, name, shape, position, scale, tint):
    return {
        "uuid": uuid(index),
        "name": name,
        "tag": "Environment",
        "components": {
            "StaticMesh": primitive(shape, tint),
            "Transform": transform(position, scale=scale),
        },
    }


def build_scene():
    eye = (0.0, 6.0, 16.5)
    target = (0.0, 1.8, -1.0)
    glass = {
        "uuid": uuid(20),
        "name": "GlassPane",
        "tag": "Environment",
        "components": {
            "StaticMesh": {
                "cast_shadows": False,
                "material_override_path": "engine://models/particle_showcase_glass/mat_0",
                "mesh_asset_path": "engine://models/particle_showcase_glass/mesh_0",
                "shading_override": "FromMaterial",
                "tint_color": [1.0, 1.0, 1.0, 1.0],
                "uv_scale": [1.0, 1.0],
                "visible": True,
                "wireframe_debug": False,
            },
            "Transform": transform((5.0, 0.0, 1.6)),
        },
    }
    entities = [
        {
            "uuid": uuid(1),
            "name": "MainCamera",
            "tag": "",
            "components": {
                "Camera": {
                    "exposure_ev100": 5.5,
                    "far_plane": 300.0,
                    "fov_y_degrees": 55.0,
                    "free_fly": True,
                    "near_plane": 0.1,
                    "primary": True,
                },
                "Transform": transform(eye, look_at_quat(eye, target)),
            },
        },
        {
            "uuid": uuid(2),
            "name": "DuskSky",
            "tag": "Lighting",
            "components": {
                "DirectionalLight": {
                    "color": [0.62, 0.7, 1.0],
                    "illuminance_lux": 40.0,
                    "shadow_cascade_count": 4,
                    "shadow_map_resolution": 2048,
                    "shadow_max_distance": 40.0,
                    "shadow_normal_bias": 0.02,
                    "sun_direction": [-0.35, 0.5, -0.8],
                },
                "Environment": {
                    "fog_profile": "light_haze",
                    "ground_color": [0.03, 0.03, 0.035],
                    "sky_horizon_color": [0.2, 0.16, 0.22],
                    "sky_luminance_nits": 6.0,
                    "sky_zenith_color": [0.03, 0.05, 0.12],
                },
            },
        },
        prop(3, "Ground", "plane", (0.0, 0.0, 0.0), (60.0, 1.0, 60.0), (0.32, 0.3, 0.28, 1.0)),
        prop(4, "FirePit", "cylinder", (-5.0, 0.05, 0.0), (1.0, 0.1, 1.0), (0.12, 0.1, 0.09, 1.0)),
        prop(5, "Anvil", "box", (-1.7, 0.45, 0.0), (0.6, 0.9, 0.4), (0.18, 0.18, 0.2, 1.0)),
        prop(6, "AuraPlinth", "cylinder", (1.7, 0.1, 0.0), (1.4, 0.2, 1.4), (0.35, 0.38, 0.42, 1.0)),
        prop(7, "SteamVent", "box", (5.0, 0.1, 0.0), (0.5, 0.2, 0.5), (0.2, 0.2, 0.22, 1.0)),
        effect(10, "campfire", (-5.0, 0.12, 0.0)),
        effect(11, "welding_sparks", (-1.7, 0.95, 0.0)),
        effect(12, "magic_aura", (1.7, 0.25, 0.0)),
        effect(13, "steam_vent", (5.0, 0.22, 0.0)),
        effect(14, "dust_motes", (0.0, 2.0, 0.0)),
        point_light(15, "FireLight", (-5.0, 0.7, 0.0), (1.0, 0.55, 0.25), 3000.0, 8.0),
        point_light(16, "AuraLight", (1.7, 0.9, 0.0), (0.4, 1.0, 0.6), 600.0, 4.0),
        glass,
        prop(21, "FountainBasin", "cylinder", (-7.0, 0.15, 4.0), (1.4, 0.3, 1.4), (0.4, 0.42, 0.45, 1.0)),
        prop(22, "Brazier", "cylinder", (-3.5, 0.1, 4.0), (0.9, 0.2, 0.9), (0.15, 0.12, 0.1, 1.0)),
        prop(23, "Grinder", "box", (0.0, 0.4, 4.0), (0.5, 0.8, 0.5), (0.25, 0.26, 0.3, 1.0)),
        prop(24, "TreeTrunk", "cylinder", (3.5, 1.4, 3.5), (0.3, 2.8, 0.3), (0.3, 0.2, 0.12, 1.0)),
        prop(25, "TreeCrown", "sphere", (3.5, 3.4, 3.5), (2.2, 1.6, 2.2), (0.2, 0.35, 0.12, 1.0)),
        prop(26, "Crater", "cylinder", (7.0, 0.02, 4.0), (1.6, 0.04, 1.6), (0.22, 0.16, 0.11, 1.0)),
        prop(27, "BurntCrate", "box", (-6.5, 0.2, -4.5), (0.8, 0.4, 0.8), (0.08, 0.07, 0.07, 1.0)),
        prop(28, "TargetDummy", "capsule", (9.0, 0.9, -4.0), (0.5, 1.8, 0.5), (0.55, 0.45, 0.32, 1.0)),
        prop(29, "RibbonPedestal", "cylinder", (4.5, 0.15, -4.5), (0.6, 0.3, 0.6), (0.3, 0.3, 0.34, 1.0)),
        effect(30, "water_fountain", (-7.0, 0.35, 4.0)),
        effect(31, "fire_pillar", (-3.5, 0.2, 4.0)),
        effect(32, "metal_shards", (0.0, 0.85, 4.0)),
        effect(33, "falling_leaves", (3.5, 3.0, 4.0)),
        effect(34, "earth_rubble", (7.0, 0.05, 4.0)),
        effect(35, "smoke_plume", (-6.5, 0.4, -4.5)),
        effect(36, "explosion", (0.0, 1.0, -4.5)),
        effect(37, "blood_splatter", (9.0, 1.3, -3.7), look_at_quat((0.0, 0.0, 0.0), (0.0, 0.6, 1.0))),
        effect(38, "fireworks", (0.0, 10.0, -12.0)),
        effect(44, "light_ribbons", (4.5, 0.3, -4.5)),
        prop(45, "DebrisCrate", "box", (8.5, 0.15, 0.0), (0.7, 0.3, 0.7), (0.3, 0.2, 0.12, 1.0)),
        effect(46, "mesh_debris", (8.5, 0.35, 0.0)),
        point_light(39, "PillarLight", (-3.5, 1.2, 4.0), (1.0, 0.55, 0.25), 2500.0, 7.0),
        point_light(40, "FountainLight", (-6.0, 2.0, 5.0), (0.6, 0.8, 1.0), 1500.0, 6.0),
        point_light(41, "WorkLight", (1.5, 2.2, 5.0), (1.0, 0.92, 0.8), 1500.0, 7.0),
        point_light(42, "DummyLight", (8.0, 2.2, -2.3), (1.0, 0.9, 0.8), 1500.0, 6.0),
        point_light(43, "CraterLight", (6.0, 2.0, 5.5), (1.0, 0.9, 0.75), 1200.0, 6.0),
    ]
    scene = {"scene_name": "particle_showcase", "schema_version": 4, "entities": entities}
    write_scene(SCENE_PATH, scene)


def main():
    write_glass()
    build_scene()
    glass = os.path.relpath(GLASS_DIRECTORY, ROOT)
    print(f"[generate_particle_showcase] wrote {glass} and {os.path.relpath(SCENE_PATH, ROOT)}")


if __name__ == "__main__":
    main()

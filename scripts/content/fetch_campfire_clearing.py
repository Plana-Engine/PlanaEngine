#!/usr/bin/env python3
"""Downloads CC0 scans and builds a forest clearing at night around the campfire prefab: the scene for judging fire,
smoke and the light they give.

    python scripts/content/fetch_campfire_clearing.py  # needs a built plana_cooker, numpy, scipy and Pillow
    python scripts/content/fetch_campfire_clearing.py --scene-only  # after an edit of the scene: writes only the scene
    .\\build\\windows-release\\bin\\plana.exe --editor --maximized \\
        --scene engine://local/scenes/campfire_clearing.scene.json

Output, all of it gitignored (AGENTS.md rule `local-only-content`):
  downloads/campfire/                        the downloaded files, checked against their sha256 and reused
  content/local/models/campfire_clearing/    README.md and one glTF with everything around the fire
  content/cooked/                            keys engine://models/campfire_clearing
  content/local/scenes/campfire_clearing.scene.json

Every asset comes from Poly Haven, which publishes under CC0 1.0. campfire_clearing_models.json pins the models' files.
"""

import argparse
import json
import math
import pathlib
import sys
from dataclasses import dataclass

import numpy as np
from PIL import Image
from scipy.sparse import coo_matrix
from scipy.sparse.csgraph import connected_components

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent.parent / "check"))
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from cc0_assets import LOCAL_CONTENT, PolyHaven, PolyHavenModel, cook, default_cooker, download_all  # noqa: E402
from downloads_directory import downloads_directory  # noqa: E402
from format_json import write_canonical  # noqa: E402
from generate_campfire_model import BARK, around, fractal_noise, smoothstep  # noqa: E402
from gltf_mesh import GltfWriter, Part, grid_triangles, join, read_parts, smooth_normals  # noqa: E402

DOWNLOADS = downloads_directory() / "campfire"
MODEL_DIRECTORY = LOCAL_CONTENT / "models" / "campfire_clearing"
MODEL_KEY = "engine://models/campfire_clearing"
SCENE = LOCAL_CONTENT / "scenes" / "campfire_clearing.scene.json"

SOIL = PolyHaven(
    "forest_ground_04",
    (
        "24b8aaf4c8547305d80b0e029ec365219ab1b90748d4ca5651bdc9e75bfde5e6",
        "b37ac799ed410976541e0011c246fca254e74eaa3f096ae7a7d74178db5a6d9b",
        "a6086cb5611fabcc3dd4c9ac74bcf6cf8ed5d07e136ebe51255a5a3bea9e42c6",
    ),
)
LEAVES = PolyHaven(
    "forest_leaves_03",
    (
        "638aa3006c508566fae0b78bb0f87ab8a3e7c89dd37d7a25966a4b8dd288c651",
        "d2d3194cacf1b7cc424304626bbf7d05d556633dae92cfeadd73c1f6b8c3d73f",
        "0a9141b7cad8a46ad7f56dcdfd351e06ab2f475af44abdd1311c913cff0bc2c3",
    ),
)
MODELS = {
    asset: PolyHavenModel(asset, files)
    for asset, files in json.loads(
        pathlib.Path(__file__).with_name("campfire_clearing_models.json").read_text(encoding="utf-8")
    ).items()
}
SOURCES = [SOIL, LEAVES, BARK, *MODELS.values()]

# The clearing has its own texture, the forest around it repeats the leaves.
HALF_CLEARING_M = 2.4
CLEARING_CELLS = 192
CLEARING_PIXELS = 4096
FOREST_M = 22.0
LEAVES_TILE_M = 1.2
BARK_TILE_M = 1.6

# Directions are in degrees around the fire. The camera looks at it from this side, so nothing tall grows there.
CAMERA_SIDE_DEG = 270

# In the order of the glTF file, which is the order of the mesh keys in the scene.
MESH_NAMES = (
    "Clearing", "ForestFloor", "Trees", "Log", "Stump", "Rock", "Fern", "Nettle", "Branch", "FirBranches", "FirTwigs",
)  # fmt: skip


class Ground:
    def __init__(self, random):
        self.waves = []
        for _ in range(26):
            frequency = random.uniform(0.25, 3.5)
            direction = random.uniform(0, 6.28)
            self.waves.append((frequency, math.cos(direction), math.sin(direction), random.uniform(0, 6.28)))

    def height(self, x, z):
        """Flat and pressed in where the fire is, wavy around it and rising toward the edge of the forest."""
        distance = np.hypot(x, z)
        waves = sum(0.045 / f**1.1 * np.sin(f * (x * cx + z * cz) + phase) for f, cx, cz, phase in self.waves)
        pit = 0.068 * smoothstep(1.9, 0.80, distance) - 0.20 * np.clip((0.55 - distance) / 0.12, 0, 1)
        rise = np.clip(distance - 9, 0, 99) ** 1.4 * 0.05
        return waves * np.clip((distance - 0.5) / 1.5, 0, 1) - 0.075 + pit + rise


@dataclass(frozen=True)
class Placement:
    x: float
    z: float
    scale: float
    yaw_rad: float
    variant: int = 0
    tilt_rad: float = 0.0
    lift_m: float = 0.0


def keep_used(part):
    """Drops the vertices that no triangle uses."""
    used, triangles = np.unique(part.triangles.ravel(), return_inverse=True)
    return Part(part.positions[used], part.normals[used], part.uvs[used], triangles.reshape(-1, 3), part.material)


def build_ground(ground):
    """The clearing and the forest floor."""
    outer = HALF_CLEARING_M + np.linspace(0, 1, 61)[1:] ** 1.7 * FOREST_M
    line = np.concatenate([-outer[::-1], np.linspace(-HALF_CLEARING_M, HALF_CLEARING_M, CLEARING_CELLS + 1), outer])
    x, z = np.meshgrid(line, line)
    y = ground.height(x, z)
    down, across = np.gradient(y, line, line)
    normals = np.stack([-across, np.ones_like(y), -down], -1).reshape(-1, 3)
    normals = normals / np.linalg.norm(normals, axis=1, keepdims=True)
    positions = np.stack([x, y, z], -1).reshape(-1, 3)
    cells = len(line) - 1
    triangles = grid_triangles(cells, cells)[:, ::-1]
    center = positions[triangles].mean(1)
    inside = np.maximum(np.abs(center[:, 0]), np.abs(center[:, 2])) < HALF_CLEARING_M
    from_corner = positions[:, [0, 2]] + HALF_CLEARING_M
    clearing = Part(positions, normals, from_corner / (2 * HALF_CLEARING_M), triangles[inside])
    forest = Part(positions, normals, from_corner / LEAVES_TILE_M, triangles[~inside])
    return keep_used(clearing), keep_used(forest)


def read_maps(source):
    return [np.asarray(Image.open(DOWNLOADS / name).convert("RGB")) for name, _, _ in source.downloads()]


def tile(image, repeats):
    side = CLEARING_PIXELS // repeats
    small = np.asarray(Image.fromarray(image).resize((side, side), Image.LANCZOS), np.float32) / 255
    return np.tile(small, (repeats, repeats, 1))


def write_image(path, values, quality):
    Image.fromarray((values.clip(0, 1) * 255 + 0.5).astype(np.uint8)).save(path, quality=quality)


def write_clearing_maps(textures):
    """Trodden soil, burnt next to the fire, that runs out into fallen leaves."""
    soil_maps = [tile(image, 2) for image in read_maps(SOIL)]
    leaf_maps = [tile(image, 4) for image in read_maps(LEAVES)]
    side = CLEARING_PIXELS
    line = ((np.arange(side) + 0.5) / side * 2 - 1) * HALF_CLEARING_M
    x, z = np.meshgrid(line, line)
    distance = np.hypot(x, z)
    noise = fractal_noise(side, side, (9, 9), 6, 700)
    leaf_occlusion = leaf_maps[2][..., 0]
    leaves = smoothstep(-0.10, 0.10, (distance - 1.55) + (noise - 0.5) * 2.6 + (leaf_occlusion - 0.75) * 0.7)
    border = smoothstep(1.95, 2.25, np.maximum(np.abs(x), np.abs(z)))
    leaves = np.maximum(leaves, border)[..., None]
    burnt = (smoothstep(1.05, 0.55, distance + (noise - 0.5) * 0.7) * 0.85)[..., None]

    soil_color = soil_maps[0] ** 2.2 * np.array([0.80, 0.72, 0.62]) * (1 - burnt * 0.85)
    color = (soil_color * (1 - leaves) + leaf_maps[0] ** 2.2 * leaves) ** (1 / 2.2)
    write_image(textures / "clearing_base.jpg", color, 90)
    for name, soil, leaf in (("normal", soil_maps[1], leaf_maps[1]), ("orm", soil_maps[2], leaf_maps[2])):
        write_image(textures / f"clearing_{name}.jpg", soil * (1 - leaves) + leaf * leaves, 90)


def build_trunk(random, foot, top, radius):
    """A trunk that thins to half its radius and spreads into roots."""
    rings, sides = 60, 36
    axis = top - foot
    length = np.linalg.norm(axis)
    axis = axis / length
    side = np.cross([1, 0, 0], axis)
    side /= np.linalg.norm(side)
    forward = np.cross(axis, side)
    along = np.linspace(0, 1, rings + 1)[:, None]
    angle = np.linspace(0, 2 * np.pi, sides + 1)[None, :]
    phase = random.random(8) * 6.28
    lumps = 1 + 0.06 * np.cos(2 * angle + phase[0] + along) + 0.05 * np.cos(3 * angle + phase[1])
    lumps = lumps + 0.03 * np.cos(7 * angle + phase[2] + along * 3)
    roots = radius * 0.6 * np.exp(-along * length / 0.35) * (0.6 + 0.6 * np.cos(5 * angle + phase[3]) ** 2)
    distance = radius * (1 - along * 0.5) * lumps + roots
    sway = 0.012 * length
    center = foot + axis * length * along + side * sway * np.sin(along * 4 + phase[4])
    center = center + forward * sway * np.sin(along * 3 + phase[5])
    around_axis = np.cos(angle)[..., None] * side + np.sin(angle)[..., None] * forward
    positions = (center[:, None, :] + around_axis * distance[..., None]).reshape(-1, 3)
    repeats = max(1, round(2 * math.pi * radius / BARK_TILE_M * 2) / 2)
    u = np.broadcast_to(angle / (2 * np.pi) * repeats, distance.shape)
    v = np.broadcast_to(-along * length / BARK_TILE_M, distance.shape)
    triangles = grid_triangles(rings, sides)
    normals = smooth_normals(positions, triangles, decimals=4)
    return Part(positions, normals, np.stack([u, v], -1).reshape(-1, 2), triangles)


def off_camera_side(degrees):
    """How far a direction is from the camera's side, in degrees."""
    return abs((degrees - CAMERA_SIDE_DEG + 180) % 360 - 180)


def build_trees(random, ground):
    """A ring of trunks all around, denser and deeper behind the fire. Their crowns are above every picture."""
    trunks = []
    for index in range(86):
        behind = index >= 40
        degrees = random.uniform(15, 165) if behind else random.uniform(0, 360)
        distance = random.uniform(6.5, 20) if behind else random.uniform(4.0, 15)
        if off_camera_side(degrees) < 24:
            continue
        radius = random.uniform(0.11, 0.27)
        foot = around(distance, degrees, 0.0)
        foot[1] = ground.height(foot[0], foot[2]) - 0.3
        top = np.array([foot[0] + random.uniform(-0.5, 0.5), 11.0, foot[2] + random.uniform(-0.5, 0.5)])
        trunks.append(build_trunk(np.random.default_rng(50 + index), foot, top, radius))
    return join(trunks)


def scattered(random, count, nearest, farthest, camera_gap_deg=26):
    """Places around the fire that leave the camera's side free."""
    while count > 0:
        degrees = random.uniform(0, 360)
        distance = math.sqrt(random.uniform(nearest**2, farthest**2))
        if off_camera_side(degrees) >= camera_gap_deg:
            count -= 1
            x, _, z = around(distance, degrees, 0.0)
            yield x, z


def cluster(random, count, x, z, spread):
    return [(x + random.normal(0, spread), z + random.normal(0, spread)) for _ in range(count)]


def turn_matrix(yaw, tilt):
    c, s = math.cos(yaw), math.sin(yaw)
    turn = np.array([[c, 0, s], [0, 1, 0], [-s, 0, c]])
    c, s = math.cos(tilt), math.sin(tilt)
    return turn @ np.array([[1, 0, 0], [0, c, -s], [0, s, c]])


def thin_twigs(part, keep, grow):
    """Keeps a random share of a fir's twigs and enlarges them: the scan has millions of triangles of needles, too many
    for a whole forest of it."""
    count = len(part.positions)
    edges = np.concatenate([part.triangles[:, [0, 1]], part.triangles[:, [1, 2]]])
    graph = coo_matrix((np.ones(len(edges)), (edges[:, 0], edges[:, 1])), (count, count))
    _, twig = connected_components(graph, directed=False)
    size = np.bincount(twig)
    kept = np.random.default_rng(5).random(len(size)) < keep
    center = np.stack([np.bincount(twig, part.positions[:, axis]) / size for axis in range(3)], 1)[twig]
    positions = center + (part.positions - center) * grow
    return Part(positions, part.normals, part.uvs, part.triangles[kept[twig[part.triangles[:, 0]]]], part.material)


def load_model(asset):
    """{mesh name: its parts} of a download, thinned where the scan is too heavy to repeat."""
    variants = {}
    for name, part in read_parts(DOWNLOADS / asset / f"{asset}_1k.gltf"):
        if asset == "fir_sapling" and part.material == 1:
            part = thin_twigs(part, keep=0.13, grow=2.4)
        variants.setdefault(name, []).append(keep_used(part))
    return variants


def scatter(asset, ground, placements, variants=None):
    """One joined mesh per material of the scan; `variants` picks and orders the scan's meshes for Placement.variant."""
    model = load_model(asset)
    names = variants or sorted(model)
    by_material = {}
    for place in placements:
        turn = turn_matrix(place.yaw_rad, place.tilt_rad)
        offset = [place.x, ground.height(place.x, place.z) + place.lift_m, place.z]
        for part in model[names[place.variant]]:
            positions = part.positions * place.scale @ turn.T + offset
            placed = Part(positions, part.normals @ turn.T, part.uvs, part.triangles, part.material)
            by_material.setdefault(part.material, []).append(placed)
    return [join(parts) for _, parts in sorted(by_material.items())]


def yaw(random):
    return random.uniform(0, 6.3)


def build_seats(ground):
    logs = [Placement(x, z, 1.15, math.radians(degrees), lift_m=0.09)
            for x, z, degrees in ((-1.55, 1.35, -42), (1.75, 1.30, 48))]  # fmt: skip
    stumps = [Placement(2.5, -0.35, 0.62, 0.6), Placement(-3.6, 3.4, 0.9, 2.2)]
    return scatter("dead_tree_trunk", ground, logs) + scatter("tree_stump_01", ground, stumps)


def build_rocks(random, ground):
    places = [((-2.7, 0.1), 0.24), ((-2.35, -0.45), 0.13), ((3.0, 2.2), 0.42), ((-3.9, 1.8), 0.5),
              ((0.4, 3.6), 0.30), ((-0.5, 3.9), 0.2)]  # fmt: skip
    places += [(place, random.uniform(0.10, 0.5)) for place in scattered(random, 16, 3.2, 9)]
    variants = ["modelShape.005", "modelShape.002", "modelShape", "medium.001", "modelShape.003",
                "mesh1-geometry.003"]  # fmt: skip
    rocks = [Placement(x, z, scale, yaw(random), int(random.integers(len(variants))), lift_m=0.02)
             for (x, z), scale in places]  # fmt: skip
    return scatter("rock_moss_set_01", ground, rocks, variants)


def build_ferns(random, ground):
    places = list(scattered(random, 44, 2.7, 8))
    for count, x, z, spread in ((4, -2.9, 0.5, 0.3), (4, 3.1, 1.7, 0.3), (4, 0.1, 3.4, 0.5), (3, 2.9, -0.3, 0.25)):
        places += cluster(random, count, x, z, spread)
    variants = ["Plane.024", "Plane.044", "Plane.006", "Plane.059"]
    ferns = []
    for x, z in places:
        scale, turn, tilt = random.uniform(0.7, 1.35), yaw(random), random.uniform(-0.1, 0.1)
        ferns.append(Placement(x, z, scale, turn, int(random.integers(len(variants))), tilt))
    return scatter("fern_02", ground, ferns, variants)


def build_nettles(random, ground):
    places = cluster(random, 10, -2.6, 0.7, 0.45) + cluster(random, 9, 2.7, 0.9, 0.4)
    places += cluster(random, 8, 0.6, 3.0, 0.5) + list(scattered(random, 26, 2.3, 5))
    variants = ["Plane.096", "Plane.021", "Plane.123", "Plane.129", "Plane", "Plane.044"]
    nettles = [Placement(x, z, random.uniform(1.6, 2.9), yaw(random), int(random.integers(len(variants))))
               for x, z in places]  # fmt: skip
    return scatter("nettle_plant", ground, nettles, variants)


def build_branches(random, ground):
    places = [(-1.25, 0.15), (1.35, 0.25), (0.95, -0.85), (-1.05, -1.0), *scattered(random, 22, 1.7, 6)]
    variants = ["branches_b_dynamesh.001", "branches_b_dynamesh.002", "branches_b_dynamesh.003"]
    branches = [Placement(x, z, random.uniform(0.6, 1.1), yaw(random), int(random.integers(3)), lift_m=0.02)
                for x, z in places]  # fmt: skip
    return scatter("dry_branches_medium_01", ground, branches, variants)


def build_firs(random, ground):
    """Tall ones that close the view behind the fire, some all around and young ones at the edge of the clearing."""
    behind = zip(random.uniform(15, 165, 22), random.uniform(7, 17, 22), strict=True)
    behind = [tuple(around(distance, degrees, 0.0)[[0, 2]]) for degrees, distance in behind]
    firs = []
    for places, smallest, largest in (
        (behind, 4, 8),
        (scattered(random, 16, 6.5, 16, camera_gap_deg=20), 4.5, 8.5),
        (scattered(random, 9, 4.2, 8, camera_gap_deg=30), 1.2, 2.6),
    ):
        for x, z in places:
            firs.append(Placement(x, z, random.uniform(smallest, largest), yaw(random), int(random.integers(3))))
    return scatter("fir_sapling", ground, firs)


def write_scan_maps(textures, name, maps):
    for suffix, image in zip(("base", "normal", "orm"), maps, strict=True):
        image.convert("RGB").save(textures / f"{name}_{suffix}.jpg", quality=92)


def add_scan_material(writer, textures, name, asset, prefix=None):
    """Poly Haven keeps the cut-out of leaves in a file of its own and some roughness without occlusion."""
    source = DOWNLOADS / asset / "textures"
    prefix = prefix or asset

    def read(suffix):
        return Image.open(source / f"{prefix}_{suffix}_1k.jpg")

    if (source / f"{prefix}_arm_1k.jpg").is_file():
        orm = read("arm")
    else:
        rough = read("rough").convert("L")
        orm = Image.merge("RGB", (Image.new("L", rough.size, 255), rough, Image.new("L", rough.size, 0)))
    write_scan_maps(textures, name, (read("diff"), read("nor_gl"), orm))
    base = f"textures/{name}_base.jpg"
    cutoff = None
    if (source / f"{prefix}_alpha_1k.jpg").is_file():
        image = read("diff").convert("RGB")
        image.putalpha(read("alpha").convert("L"))
        base = f"textures/{name}_cutout.png"
        image.save(textures / f"{name}_cutout.png")
        cutoff = 0.5
    return writer.add_material(
        name, base, f"textures/{name}_normal.jpg", f"textures/{name}_orm.jpg", alpha_cutoff=cutoff
    )


def write_model():
    textures = MODEL_DIRECTORY / "textures"
    textures.mkdir(parents=True, exist_ok=True)
    write_clearing_maps(textures)
    for name, source in (("floor", LEAVES), ("bark", BARK)):
        write_scan_maps(textures, name, [Image.fromarray(image) for image in read_maps(source)])
    random = np.random.default_rng(3)
    ground = Ground(random)
    meshes = [
        *build_ground(ground),
        build_trees(random, ground),
        *build_seats(ground),
        *build_rocks(random, ground),
        *build_ferns(random, ground),
        *build_nettles(random, ground),
        *build_branches(random, ground),
        *build_firs(random, ground),
    ]
    writer = GltfWriter(pathlib.Path(__file__).name)
    materials = [
        writer.add_material(name, *(f"textures/{name}_{suffix}.jpg" for suffix in ("base", "normal", "orm")))
        for name in ("clearing", "floor", "bark")
    ]
    for name, asset, prefix in (
        ("log", "dead_tree_trunk", None),
        ("stump", "tree_stump_01", None),
        ("rock", "rock_moss_set_01", None),
        ("fern", "fern_02", None),
        ("nettle", "nettle_plant", None),
        ("branch", "dry_branches_medium_01", None),
        ("fir_branches", "fir_sapling", "fir_sapling_branches"),
        ("fir_twigs", "fir_sapling", "fir_sapling_twigs"),
    ):
        materials.append(add_scan_material(writer, textures, name, asset, prefix))
    for name, part, material in zip(MESH_NAMES, meshes, materials, strict=True):
        part.material = material
        writer.add_mesh(name, part)
    path = MODEL_DIRECTORY / "campfire_clearing.gltf"
    writer.write(path)
    pages = "\n".join(f"- {source.page()}" for source in SOURCES)
    (MODEL_DIRECTORY / "README.md").write_text(
        f"# campfire_clearing\n\nBuilt by {pathlib.Path(__file__).name} from these assets, all CC0 1.0 "
        f"(https://creativecommons.org/publicdomain/zero/1.0/):\n\n{pages}\n",
        encoding="utf-8",
        newline="\n",
    )
    return path


def write_scene():
    camera = {
        "Camera": {},
        "FreeFlyCamera": {},
        "Transform": {"position": [0.0, 1.15, -2.9], "rotation": [-13.0, 180.0, 0.0]},
        "Projection": {"fov_y_deg": 38.0, "far_plane_m": 200.0, "near_plane_m": 0.05},
        "Exposure": {"ev100": 5.6},
        "PostProcess": {"ao_enabled": True, "bloom_enabled": True, "bloom_intensity_scale": 0.09},
    }
    moon = {
        "Transform": {"rotation": [-42.0, 215.0, 0.0]},
        "DirectionalLight": {"color": [0.55, 0.68, 1.0], "illuminance_lux": 11.0, "shadow_max_distance_m": 30.0},
        "Environment": {
            "ground_color": [0.03, 0.03, 0.035],
            "sky_horizon_color": [0.10, 0.14, 0.24],
            "sky_zenith_color": [0.03, 0.05, 0.12],
            "sky_luminance_nits": 0.55,
        },
    }
    bounce = {
        "Transform": {"position": [0.0, 1.2, 0.0]},
        "GiVolume": {"half_extents_m": [5.0, 1.6, 5.0], "probe_spacing_m": 0.8},
    }
    campfire = {
        "Prefab": {"path": "engine://prefabs/campfire/campfire.prefab.json"},
        "Transform": {"position": [0.0, 0.02, 0.0]},
    }
    entities = [
        {"name": "MainCamera", "components": camera},
        {"name": "MoonAndSky", "components": moon},
        {"name": "FireBounce", "components": bounce},
        {"name": "Campfire", "components": campfire},
        # The cooker turns glTF models by 180 degrees about +Y; this turns the clearing back.
        {"name": "Forest", "components": {"Transform": {"rotation": [0.0, 180.0, 0.0]}}},
    ]
    for index, name in enumerate(MESH_NAMES):
        components = {
            "ChildOf": {"parent": "Forest"},
            "Transform": {},
            "Mesh": {"mesh_asset_path": f"{MODEL_KEY}/mesh_{index}"},
            "MaterialOverride": {"material_asset_path": f"{MODEL_KEY}/mat_{index}"},
        }
        entities.append({"name": name, "components": components})
    SCENE.parent.mkdir(parents=True, exist_ok=True)
    write_canonical(SCENE, {"schema_version": 5, "scene_name": "campfire_clearing", "entities": entities})


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cooker", type=pathlib.Path, help="plana_cooker to use (default: the newest preset's build)")
    parser.add_argument("--scene-only", action="store_true", help="write only the scene")
    arguments = parser.parse_args()
    if not arguments.scene_only:
        cooker = arguments.cooker or default_cooker()
        download_all(SOURCES, DOWNLOADS)
        cook(cooker, write_model(), MODEL_KEY)
    write_scene()


if __name__ == "__main__":
    main()

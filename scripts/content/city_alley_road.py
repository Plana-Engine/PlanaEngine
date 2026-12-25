"""What lies on the road of the city alley, as images seen from above for decals that cover it (fetch_city_alley.py):
water, sand and silt where the kerbs and the water leave them, and dark marks of repairs and dripped oil."""

import math

import city_alley_kit as kit
import numpy as np
from PIL import Image, ImageFilter

WIDTH, LENGTH = 1024, 6144  # Pixels across and along the road, about 4 mm each.
SAND = (150, 136, 114)
TAR = (34, 32, 31)
# (center x, center z, half width, half length, degrees), in meters: around the manhole, and a trench to a house.
REPAIRS = ((kit.MANHOLE[0], kit.MANHOLE[1] - 0.05, 0.72, 0.62, 2.0), (0.35, -5.3, 1.75, 0.27, -4.0))
MANHOLE_RADIUS_M = 0.35
STONE_HEIGHT_M = 0.002
OIL_DRIPS = ((-0.62, 6.1, 0.17), (0.75, -1.9, 0.12), (-0.8, -8.2, 0.2))  # Center x, center z and radius in meters.


def smoothstep(start, end, value):
    t = np.clip((value - start) / (end - start), 0, 1)
    return t * t * (3 - 2 * t)


def noise(x, z):
    """kit.noise at every crossing of a row of x and a column of z."""
    x0, z0 = np.floor(x).astype(int), np.floor(z).astype(int)
    columns = range(x0.min(), x0.max() + 2)
    lattice = np.array([[kit.lattice_value(i, j) for i in columns] for j in range(z0.min(), z0.max() + 2)])
    fx, fz = x - x0, z - z0
    fx, fz = fx * fx * (3 - 2 * fx), fz * fz * (3 - 2 * fz)
    x0, z0 = (x0 - x0.min()).ravel(), (z0 - z0.min()).ravel()
    along_x = lattice[:, x0] * (1 - fx) + lattice[:, x0 + 1] * fx
    return along_x[z0] * (1 - fz) + along_x[z0 + 1] * fz


def stones(asphalt_height, x, z):
    """How far the stones of the asphalt's scan stand above their surroundings, in meters, at every crossing of a row of
    x and a column of z. The scan's broad hills are left out: the road has its own."""
    scan = Image.open(asphalt_height).convert("L")
    around = scan.convert("RGB").filter(ImageFilter.GaussianBlur(0.04 / kit.ASPHALT_TILE_M * scan.width)).convert("F")
    relief = Image.fromarray(np.asarray(scan, np.float32) - np.asarray(around))
    size = round(kit.ASPHALT_TILE_M / 0.004)
    relief = np.asarray(relief.resize((size, size), Image.Resampling.BOX))
    relief = STONE_HEIGHT_M * np.clip((relief - relief.mean()) / relief.std() / 2, -2, 1)
    # As the road's mesh lays the texture.
    column, row = (np.floor(at / kit.ASPHALT_TILE_M * size).astype(int).ravel() % size for at in (x, z))
    return relief[row][:, column]


def road_grid(asphalt_height):
    """A row of x, a column of z, far end first, and how high the road is there above the water of the puddles."""
    x = ((np.arange(WIDTH)[None, :] + 0.5) / WIDTH * 2 - 1) * kit.HALF_ROAD_M
    z = kit.ALLEY_FAR_Z + (np.arange(LENGTH)[:, None] + 0.5) / LENGTH * (kit.ALLEY_NEAR_Z - kit.ALLEY_FAR_Z)
    fade = np.clip(np.minimum((kit.ALLEY_NEAR_Z - z) / 2, (z - kit.ALLEY_FAR_Z) / 2), 0, 1)
    height = fade * kit.worn_height(x, z, noise) - kit.WATER_Y
    # What the mesh is too coarse for makes the shore ragged.
    height += 0.0012 * noise(x * 4, z * 4) + 0.0008 * noise(x * 14, z * 14)
    height += stones(asphalt_height, x, z)
    return x, z, height


def wetness(grid, after_rain):
    """0.95 is the edge of standing water (Decals.slang), less is a film. After rain the whole road is wet. By day only
    the shores are damp: soaked at the water, where the pores draw it up, and dried unevenly further out."""
    x, z, height = grid
    if after_rain:
        height = height - 0.006
        height = height + 0.0025 * noise(x * 7, z * 7) * np.clip(height / 0.004, 0, 1)
        patches = 0.1 * noise(x * 1.6 + 5, z * 1.6) + 0.05 * noise(x * 5, z * 5 + 3)
        film = np.clip(0.94 - 0.32 * np.clip((height - 0.004) / 0.02, 0, 1) + patches, 0.45, 0.94)
    else:
        drying = height / 0.012 + (0.3 * noise(x * 2.2, z * 2.2) + 0.15 * noise(x * 9, z * 9)) * np.clip(
            height / 0.002, 0, 1
        )
        film = 0.7 * (1 - smoothstep(0.15, 1.0, drying))
    # No jump at the edge: between two pixels the shader then finds it where the water ends, not at a pixel's side.
    film += (0.95 - film) * (1 - np.clip(height / 0.00015, 0, 1))
    return np.where(height <= 0, 0.95 + 0.05 * np.clip(-height / 0.00015, 0, 1), film)


def sand(grid, random_source):
    """Grains that wind and rain leave along the kerbs, and silt where puddles have dried."""
    x, z, height = grid
    uneven = 0.5 + 0.5 * noise(x * 1.3 + 9, z * 0.9)
    along_kerbs = 1.1 * np.exp(-(kit.HALF_ROAD_M - np.abs(x)) / 0.14) * uneven
    dried = 0.24 * np.exp(-(((height - 0.008) / 0.004) ** 2)) * (0.5 + 0.5 * noise(x * 2 + 4, z * 2))
    density = (0.015 + along_kerbs + dried) * (height > 0)
    grains = random_source.random(height.shape)
    return smoothstep(1 - density - 0.05, 1 - density + 0.05, grains) * 0.7


def dark_marks(grid, random_source):
    """Repairs of darker asphalt with a seam of tar, and oil."""
    x, z, height = grid
    grain = random_source.random(height.shape)
    ragged = 0.012 * noise(x * 3, z * 3) + 0.004 * noise(x * 22, z * 22)
    marks = np.zeros(height.shape)
    for center_x, center_z, half_width, half_length, degrees in REPAIRS:
        turn = math.radians(degrees)
        across = (x - center_x) * math.cos(turn) + (z - center_z) * math.sin(turn)
        along = (z - center_z) * math.cos(turn) - (x - center_x) * math.sin(turn)
        inside = np.minimum(half_width - np.abs(across), half_length - np.abs(along)) + ragged
        body = smoothstep(0, 0.008, inside) * (0.42 + 0.08 * grain)
        worn = smoothstep(-0.5, 0.3, noise(x * 1.7 + 2, z * 1.7))
        seam = (1 - smoothstep(0.008, 0.02, np.abs(inside))) * 0.7 * worn
        marks = np.maximum(marks, np.maximum(body, seam))
    marks *= np.hypot(x - kit.MANHOLE[0], z - kit.MANHOLE[1]) > MANHOLE_RADIUS_M
    for center_x, center_z, radius in OIL_DRIPS:
        distance = np.hypot(x - center_x, z - center_z) / radius
        spread = distance + 0.35 * noise(x * 6, z * 6) + 0.15 * noise(x * 23, z * 23)
        marks = np.maximum(marks, 0.75 * (1 - smoothstep(0.35, 1.15, spread)))
        for _ in range(7):
            angle, reach = random_source.uniform(0, math.tau), random_source.uniform(0.9, 2.4) * radius
            drop_x, drop_z = center_x + reach * math.cos(angle), center_z + reach * math.sin(angle)
            drop = np.hypot(x - drop_x, z - drop_z) / random_source.uniform(0.012, 0.03)
            marks = np.maximum(marks, 0.5 * (1 - smoothstep(0.5, 1.2, drop + 0.3 * noise(x * 23, z * 23))))
    return marks


def write_images(directory, asphalt_height):
    """`asphalt_height` is the height map of the road's asphalt. Returns {name: path}."""
    grid = road_grid(asphalt_height)
    random_source = np.random.default_rng(11)
    directory.mkdir(parents=True, exist_ok=True)
    paths = {}
    for name, color, coverage in (
        ("road_puddles", (255, 255, 255), wetness(grid, after_rain=False)),
        ("road_after_rain", (255, 255, 255), wetness(grid, after_rain=True)),
        ("road_sand", SAND, sand(grid, random_source)),
        ("road_marks", TAR, dark_marks(grid, random_source)),
    ):
        pixels = np.empty((LENGTH, WIDTH, 4), np.uint8)
        pixels[..., :3] = color
        pixels[..., 3] = np.round(np.clip(coverage, 0, 1) * 255)
        paths[name] = directory / f"{name}.png"
        Image.fromarray(pixels, "RGBA").save(paths[name])
    return paths

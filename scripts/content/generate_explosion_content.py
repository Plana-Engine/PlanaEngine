#!/usr/bin/env python3
"""Builds what engine://particles/explosion.particle.json draws, into engine/content/:
- particles/textures/fireball_*.png and smoke_folds_8x8.png, from Unity Labs' simulated explosions (CC0 1.0)
- particles/textures/dirt_eruption_*.png and smoke_streamers_*.png, made by this script
- decals/scorch_mark.png and models/explosion_debris/, made by this script

    pip install numpy pillow scipy OpenEXR
    python scripts/content/generate_explosion_content.py

Each simulation is 100 rendered HDR frames. One source becomes two 8 x 8 sheets on the same frames (smoke_folds is the
late smoke of a cloud without fire, so it has no glow):
- <name>_8x8.png: the smoke, as brightness (RGB) and coverage (alpha), for a sprite's "texture".
- <name>_glow_8x8.png: the light of the fire inside it, for "EmissionTexture". White is GLOW_WHITE in the source,
  or more in the hot first frames.

The cloud grows to about three times its first size, so every frame is cropped to what it shows and the crop's size is
printed as the "SizeOverLife" keys that undo it: the first frames get as many pixels as the last. The cloud's rise is
left to the particle.

Source and license: https://unity.com/blog/engine-platform/free-vfx-image-sequences-flipbooks
"""

import io
import json
import pathlib
import sys
import tempfile
import zipfile
from dataclasses import dataclass

import numpy as np
import OpenEXR
from PIL import Image
from scipy.interpolate import PchipInterpolator
from scipy.ndimage import gaussian_filter, grey_closing, map_coordinates, shift
from scipy.spatial import ConvexHull, cKDTree

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
from cc0_assets import ROOT, download  # noqa: E402
from downloads_directory import downloads_directory  # noqa: E402
from no_arguments import refuse_arguments  # noqa: E402

DOWNLOADS = downloads_directory() / "unity_labs_vfx"
TEXTURES = ROOT / "engine/content" / "particles" / "textures"
SITE = "https://unity3d.com/files/labs/downloads/vfx/assets01"
GRID = 8
CURVE_KEYS = 8  # CURVE_MAX_KEYS in engine/particles/src/values.rs
GLOW_WHITE = 12.0
GLOW_CONTRAST = 1.7  # Hot cores blind by day while the folds between them stay visible at night.
HEAT_LEFT = 0.8  # How bright the fire still is once its first flash of heat is over.
FIRE_OUT = (0.5, 0.8)  # The share of the life over which the last fire dies; a trace left in thin smoke tints it pink.
HEAT_LIFE = 0.16  # The share of the life in which most of that heat goes.
GLOW_WHITE_OF_HOT = 0.2  # The first frames are ten times hotter; one white for all of them would show a flat disc.
SMOKE_UNDER_FIRE = 0.24
RELIEF_LUMPS = ((0.002, 0.7), (0.008, 1.0), (0.04, 2.4))  # (size in widths of the frame, how steep they are lit).
RELIEF_CRACKS = (0.015, 0.7)  # (width in widths of the frame, how dark).
RELIEF_RANGE = (0.12, 1.9)
SMOKE_MIDDLE = 0.3  # Burnt pieces get the contrast of the smoke_folds they lie in front of, around this gray.
SMOKE_CONTRAST = 1.45
EMBER_BLUR = 0.007  # In widths of a cell.
EMBER_POCKET = 0.03  # In widths of a cell.
EMBER_GAP = 0.05  # In widths of a cell: embers this close to each other are one patch of fire.
EMBER_GREEN = 0.17  # Of the red: a redder ember turns pink where a dark scene's exposure clips it.
EMBER_FAINTEST = 0.008  # Below this, errors of the texture compression outshine the ember and turn it violet at night.
OUTLINE_WIDTH = 0.012  # In widths of the frame.
SMOKE_DARKEST = 0.045  # Light scatters into the deepest folds too; without it they are black holes in the cloud.
SHADE_WHITE = 0.12  # The thinner smoke's brightness that fills a shaded side the most.
SHADE_BLACK = 0.0008  # Light falls off exponentially into smoke, so its logarithm keeps the deepest folds.
SHADE_FILL = 0.085  # How bright that is: below the lit folds, or the cloud loses its light and dark side.
SHADE_BELOW = 0.3
GLOW_FLOOR = 0.003  # A cold cloud keeps a trace of red in the source, which would glow at thousands of nits.
# (fire light, linear color): each simulation has its own fire colors, so all of them get these.
FIRE_LEVELS = (0.0, 0.25, 0.6, 1.0)
FIRE_COLORS = ((1.0, 0.13, 0.008), (1.0, 0.2, 0.018), (1.0, 0.33, 0.045), (1.0, 0.52, 0.12))
RIM_HEAT = 0.35  # The outside of the cloud cools first: one hot body, not equal patches of fire all over it.
RIM_WIDTH = 0.16  # How far the cool outside reaches in, in widths of the cloud.
VISIBLE_ALPHA = 0.02
BORDER = 0.96  # Leaves an empty rim in each cell, so that neighbors do not bleed into the lower mips.


@dataclass(frozen=True)
class Source:
    asset: str
    sha256: str
    name: str
    cell: int
    smoke_white: float  # The source's smoke brightness that becomes white.
    first_frame: int  # Before it the cloud is a smooth ball or box.
    last_frame: int = 99
    pace: float = 1.7  # Above 1, more of the played frames come from the fast start.
    # The share of the life after which the smoke tears into wisps; fading alone looks like dark glass.
    holes_from: float = 0.55
    burns: bool = True
    # (share of the life, source frame) keys instead of pace, for smoke that lives on after its fast start.
    timeline: tuple[tuple[float, float], ...] = ()
    fire_out: tuple[float, float] = FIRE_OUT
    heat_life: float = HEAT_LIFE
    # The same simulation in thinner smoke, whose shaded sides still show their folds: (asset, sha256).
    shade_asset: tuple[str, str] | None = None


SOURCES = (
    Source(
        "Explosion02HD",
        "d277f3d192c4d13f89b8d1a25dd323a51c2de67ce6a5b6281b13976f9d36f451",
        "fireball_round",
        384,
        0.036,
        13,
    ),
    Source(
        "Explosion00",
        "538d9e9f5585c5bb46d43b0eb63fc1c4011ae115a39cd0b7da5ffc84794e2d4e",
        "fireball_burst",
        256,
        0.042,
        13,
        # The fire cools into the cloud it came from: past its last frame that cloud falls apart.
        timeline=((0, 13), (0.126, 15.2), (0.273, 21), (0.421, 30), (0.547, 38), (0.715, 44), (1, 49)),
        holes_from=0.55,
        fire_out=(0.54, 0.9),
        heat_life=0.174,
    ),
    Source(
        "Explosion01",
        "39720455ffe264efe33f54fd313443108b3ef2be3e83fcd278ceb4c29ae9e817",
        "fireball_smoky",
        256,
        0.15,
        15,
        timeline=((0, 15), (0.126, 17.2), (0.273, 23), (0.421, 31.5), (0.547, 39.5), (0.715, 46), (1, 52)),
        holes_from=0.55,
        fire_out=(0.54, 0.9),
        heat_life=0.174,
        shade_asset=(
            "Explosion01-light-nofire",
            "b2ad19028cf4b88a8bdf1439554f72435dbd20708ca8493ef5cecf9a381039b2",
        ),
    ),
    Source(
        "Explosion01-nofire",
        "5d12c5a3feb83ff31148a8f066b3493a790c2d223b9872685a2d1e473be8432d",
        "smoke_folds",
        256,
        0.1,
        24,
        last_frame=74,  # After it the smoke is one smooth haze.
        pace=1.0,
        holes_from=0.36,
        burns=False,
        shade_asset=(
            "Explosion01-light-nofire",
            "b2ad19028cf4b88a8bdf1439554f72435dbd20708ca8493ef5cecf9a381039b2",
        ),
    ),
)


def source_frames(source, asset, sha256):
    """The played frames of an asset as float RGBA."""
    file_name = f"{asset}-sequence-exr.zip"
    download(DOWNLOADS, file_name, f"{SITE}/{asset}/{file_name}", sha256)
    life = np.linspace(0.0, 1.0, GRID * GRID)
    if source.timeline:
        numbers = PchipInterpolator(*np.transpose(source.timeline))(life)
    else:
        numbers = source.first_frame + (source.last_frame - source.first_frame) * life**source.pace
    numbers = np.round(numbers).astype(int)
    with zipfile.ZipFile(DOWNLOADS / file_name) as archive, tempfile.TemporaryDirectory() as folder:
        members = sorted(name for name in archive.namelist() if name.endswith(".exr"))
        path = pathlib.Path(folder) / "frame.exr"
        frames = []
        for number in numbers:
            path.write_bytes(archive.read(members[number]))
            frames.append(OpenEXR.File(str(path)).channels()["RGBA"].pixels.astype(np.float32))
    return frames


def heat_by_depth(coverage):
    """RIM_HEAT at the outline of the cloud, rising to 1 inside it."""
    size = coverage.shape[1], coverage.shape[0]
    small = np.asarray(Image.fromarray(coverage).resize((size[0] // 4, size[1] // 4), Image.Resampling.BOX))
    depth = gaussian_filter(small, RIM_WIDTH * np.sqrt(max(float(small.sum()), 1.0)))
    depth = np.asarray(Image.fromarray(depth).resize(size, Image.Resampling.BICUBIC))
    inside = np.clip((depth - 0.35) / 0.5, 0.0, 1.0)
    return RIM_HEAT + (1.0 - RIM_HEAT) * inside * inside * (3.0 - 2.0 * inside)


def shade_as_relief(height):
    """Light from the top left, as in the simulations, on lumps as high as `height`; 1 where they are flat."""
    width, darkness = RELIEF_CRACKS
    light = darkness * np.minimum(height - gaussian_filter(height, width * height.shape[0]), 0.3)
    for width, weight in RELIEF_LUMPS:
        width *= height.shape[0]
        down, right = np.gradient(gaussian_filter(height, width))
        light += weight * width * (down + right)
    return np.clip(np.exp(light), *RELIEF_RANGE)


def split_fire(source, frame):
    """(smoke brightness 0..1, fire light as a color 0..1) of a frame. Fire is what is redder and brighter
    than any smoke; the smoke it hides is a guess: the fire's own lumps, lit, SMOKE_UNDER_FIRE bright."""
    color = np.minimum.accumulate(frame[..., :3], axis=2)  # Fire is never bluer than white.
    smoke = np.minimum(color.min(axis=2), source.smoke_white)
    fire = np.maximum(color - smoke[..., None], 0.0)
    brightest = fire.max(axis=2, keepdims=True)
    hidden = (brightest / (brightest + source.smoke_white))[..., 0]
    under = SMOKE_UNDER_FIRE * shade_as_relief(np.log(brightest[..., 0] + 0.1 * source.smoke_white))
    smoke = smoke / source.smoke_white * (1.0 - hidden) + under * hidden
    smoke = SMOKE_DARKEST + (1.0 - SMOKE_DARKEST) * smoke
    hot = np.percentile(brightest[frame[..., 3] > 0.5], 75) if (frame[..., 3] > 0.5).any() else 0.0
    white = max(GLOW_WHITE, GLOW_WHITE_OF_HOT * float(hot))
    light = np.maximum(brightest / (white + brightest) - GLOW_FLOOR, 0.0) / (1.0 - GLOW_FLOOR)
    light = light * heat_by_depth(np.clip(frame[..., 3], 0.0, 1.0))[..., None]
    hue = [np.interp(light[..., 0], FIRE_LEVELS, channel) for channel in np.transpose(FIRE_COLORS)]
    return smoke, light**GLOW_CONTRAST * np.stack(hue, axis=2).astype(np.float32)


def fade_outline(smoke, coverage):
    """Thin smoke at the outline is lit from behind; on a cloud of many pieces that draws a bright line around each."""
    width = OUTLINE_WIDTH * smoke.shape[0]
    solid = np.clip(coverage, 0.0, 1.0) ** 4
    inside = gaussian_filter(smoke * solid, width) / np.maximum(gaussian_filter(solid, width), 1e-4)
    depth = np.clip(gaussian_filter(solid, width) * 2.0 - 1.0, 0.0, 1.0)  # 0 at the outline.
    return np.minimum(smoke, inside * 0.9) * (1.0 - depth) + smoke * depth


def fill_shade(smoke, shade_frame):
    """Adds the folds that thinner smoke shows where thick smoke is one flat black."""
    thin = np.log1p(np.maximum(shade_frame[..., 0], 0.0) / SHADE_BLACK) / np.log1p(SHADE_WHITE / SHADE_BLACK)
    thin = np.minimum(thin, 1.0) ** 1.5
    return smoke + SHADE_FILL * thin * np.clip(1.0 - smoke / SHADE_BELOW, 0.0, 1.0)


def crop_curves(frames):
    """Center and half size of each frame's crop, in widths of the source, as straight lines between CURVE_KEYS keys."""
    boxes = []
    for frame in frames:
        rows, columns = np.nonzero(frame[..., 3] > VISIBLE_ALPHA)
        size = frame.shape[0]
        boxes.append((columns.min() / size, (columns.max() + 1) / size, rows.min() / size, (rows.max() + 1) / size))
    boxes = np.array(boxes)
    centers = np.stack([boxes[:, :2].mean(axis=1), boxes[:, 2:].mean(axis=1)], axis=1)
    at = np.arange(len(frames))
    keys = np.round(np.linspace(0, len(frames) - 1, CURVE_KEYS)).astype(int)
    lines = np.stack([np.interp(at, keys, centers[keys, axis]) for axis in range(2)], axis=1)
    reach = np.abs(boxes - np.repeat(lines, 2, axis=1)).max(axis=1) / BORDER
    half = reach[keys].copy()
    for _ in range(100):  # Raise the keys around every frame that would be cut.
        short = reach - np.interp(at, keys, half)
        worst = int(short.argmax())
        if short[worst] <= 0.0:
            break
        for key in {int(np.searchsorted(keys, worst)), int(np.searchsorted(keys, worst, side="right")) - 1}:
            half[key] += short[worst]
    return lines, np.interp(at, keys, half), keys, half


def crop(image, center, half, cell):
    """The square around center resampled to cell x cell; outside the source is empty."""
    size = image.shape[0]
    box = [size * value for value in (center[0] - half, center[1] - half, center[0] + half, center[1] + half)]
    pad = size // 2
    channels = []
    for index in range(image.shape[2]):
        padded = Image.fromarray(np.pad(image[..., index], pad))
        channels.append(
            np.asarray(padded.resize((cell, cell), Image.Resampling.BICUBIC, box=[value + pad for value in box]))
        )
    return np.stack(channels, axis=2)


def to_srgb8(linear):
    linear = np.clip(linear, 0.0, 1.0)
    encoded = np.where(linear <= 0.0031308, linear * 12.92, 1.055 * np.power(linear, 1.0 / 2.4) - 0.055)
    return np.round(encoded * 255.0).astype(np.uint8)


def clean_embers(glow, dying):
    """The dying fire (0..1) stays orange down to the edge of each ember."""
    glow[..., 1] = np.maximum(glow[..., 1], EMBER_GREEN * glow[..., 0])
    kept = np.clip(glow.max(axis=2, keepdims=True) / EMBER_FAINTEST, 0.0, 1.0)
    return glow * (1.0 - dying + dying * kept * kept * (3.0 - 2.0 * kept))


def fuse_embers(glow, smoke, dying):
    """Joins the many small embers of the dying fire (0..1) into a few patches, in which the folds of the smoke show."""
    red = glow[..., 0]
    if dying == 0.0 or red.max() < 1e-4:
        return glow
    size = len(red)
    across = np.linspace(-1.0, 1.0, int(EMBER_GAP * size) | 1)
    disk = np.add.outer(across**2, across**2) <= 1.0
    patches = gaussian_filter(grey_closing(gaussian_filter(red, 0.004 * size), footprint=disk), 0.006 * size)
    folds = np.clip(smoke / (gaussian_filter(smoke, 0.03 * size) + 0.01), 0.35, 1.5)
    patches = np.maximum(red, 0.8 * patches * folds)
    crowd = gaussian_filter(np.sqrt(patches), 0.03 * size)
    kept = np.clip((crowd / crowd.max() - 0.2) / 0.3, 0.0, 1.0)  # A lone ember far from the others goes out.
    patches *= 1.1 * kept * kept * (3.0 - 2.0 * kept)
    hue = np.where(red[..., None] > 1e-3, glow / np.maximum(red[..., None], 1e-3), (1.0, EMBER_GREEN, 0.004))
    return (1.0 - dying) * glow + dying * patches[..., None] * hue


def build(source):
    frames = source_frames(source, source.asset, source.sha256)
    shades = source_frames(source, *source.shade_asset) if source.shade_asset else None
    centers, halves, keys, key_halves = crop_curves(frames)
    side = GRID * source.cell
    smoke_sheet = np.zeros((side, side, 4), dtype=np.uint8)
    glow_sheet = np.zeros((side, side, 3), dtype=np.uint8)
    at = np.stack(np.mgrid[0 : source.cell, 0 : source.cell]) / source.cell
    generator = np.random.default_rng(11)
    thickness = sum(
        weight * smooth_noise(generator, at * cells, (cells, cells))
        for cells, weight in ((4, 0.5), (9, 0.3), (21, 0.2))
    )
    for index, frame in enumerate(frames):
        smoke, fire = split_fire(source, frame)
        if shades:
            smoke = fill_shade(smoke, shades[index])
        if source.burns:
            smoke = SMOKE_MIDDLE * (fade_outline(smoke, frame[..., 3]) / SMOKE_MIDDLE) ** SMOKE_CONTRAST
        life = index / (len(frames) - 1)
        fire *= HEAT_LEFT + (1.0 - HEAT_LEFT) * np.exp(-life / source.heat_life)
        fire *= np.interp(life, source.fire_out, (1.0, 0.0))
        alpha = np.clip(frame[..., 3:], 0.0, 1.0)
        layers = np.concatenate([smoke[..., None] * alpha, fire * alpha, alpha], axis=2)
        cell = crop(layers, centers[index], halves[index], source.cell)
        coverage = np.maximum(cell[..., 4:], 1e-4)
        torn = max(life - source.holes_from, 0.0) / (1.0 - source.holes_from)
        holds = thickness
        if source.burns:  # Cold smoke tears first; the pockets around the last embers hold.
            glow = gaussian_filter(cell[..., 1:4].max(axis=2), EMBER_POCKET * source.cell)
            warm = np.sqrt(np.clip(glow / max(glow.max(), 1e-4), 0.0, 1.0))
            holds = thickness * (0.55 + 0.75 * warm)
        left = np.clip((holds - 0.6 * torn) / 0.25 + 1.0 - torn, 0.0, 1.0)
        row, column = (index // GRID) * source.cell, (index % GRID) * source.cell
        target = np.s_[row : row + source.cell, column : column + source.cell]
        smoke_sheet[target][..., :3] = to_srgb8(cell[..., :1] / coverage)
        smoke_sheet[target][..., 3] = np.round(np.clip(cell[..., 4] * left, 0.0, 1.0) * 255.0)
        soft = EMBER_BLUR * source.cell * np.clip((life - 0.4) / 0.3, 0.0, 1.0)  # The last heat glows through smoke.
        glow = np.clip(gaussian_filter(cell[..., 1:4], (soft, soft, 0)) / coverage, 0.0, 1.0)
        folds = cell[..., 0] / coverage[..., 0]
        glow = fuse_embers(glow, folds, np.clip((life - 0.3) / 0.15, 0.0, 1.0))
        glow_sheet[target] = to_srgb8(clean_embers(glow, np.clip((life - 0.3) / 0.2, 0.0, 1.0)))
    for suffix, sheet in (("", smoke_sheet), ("_glow", glow_sheet)) if source.burns else (("", smoke_sheet),):
        path = TEXTURES / f"{source.name}{suffix}_{GRID}x{GRID}.png"
        packed = io.BytesIO()
        Image.fromarray(sheet).save(packed, format="PNG", compress_level=9)
        path.write_bytes(packed.getvalue())
        print(f"{path.relative_to(ROOT)}: {len(packed.getvalue()) / 1e6:.1f} MB")
    curve = [
        [round(float(key) / (len(frames) - 1), 3), round(float(half / key_halves.max()), 3)]
        for key, half in zip(keys, key_halves, strict=True)
    ]
    print(f"{source.name} SizeOverLife: {json.dumps(curve)}")


def smooth_noise(generator, points, cells):
    """Noise in 0..1 at points given in cells of a wrapping lattice."""
    lattice = generator.random(cells)
    return map_coordinates(lattice, points, order=3, mode="grid-wrap")


def build_scorch_mark(size=1024):
    """Soot around the origin, thrown outward in streaks, with ash in the middle."""
    generator = np.random.default_rng(7)
    y, x = np.mgrid[0:size, 0:size] / (size - 1) * 2.0 - 1.0
    radius = np.hypot(x, y)
    angle = (np.arctan2(y, x) / (2.0 * np.pi)) % 1.0
    streaks = sum(
        weight * smooth_noise(generator, [angle * count, radius * rings], (count, 16))
        for count, rings, weight in ((24, 1.2, 0.45), (70, 2.0, 0.35), (190, 4.0, 0.2))
    )
    blotches = sum(
        weight * smooth_noise(generator, [(y + 1.0) * cells, (x + 1.0) * cells], (cells * 2, cells * 2))
        for cells, weight in ((4, 0.4), (12, 0.3), (40, 0.2), (110, 0.1))
    )
    fine = smooth_noise(generator, [(y + 1.0) * 170, (x + 1.0) * 170], (340, 340))
    core = np.clip(1.9 - radius / (0.14 + 0.3 * blotches + 0.2 * streaks), 0.0, 1.0) ** 0.8
    reach = np.clip((streaks - 0.34) * 3.2, 0.0, 1.0)
    # Soot thins outward along each streak. The grain of the ground shows through only where it is thin.
    thinning = np.clip(1.0 - radius / (0.42 + 0.56 * reach), 0.0, 1.0) ** 1.1
    rays = thinning * np.clip(0.55 + 0.5 * reach + (fine - 0.5) * 0.7, 0.0, 1.0)
    flecks = np.clip((fine - 0.95 + 0.25 * reach - 0.12 * radius) * 9.0, 0.0, 1.0) * 0.8
    alpha = np.maximum(np.maximum(core, rays), flecks) * np.clip((1.0 - radius) / 0.1, 0.0, 1.0) * 0.97
    # A thin, broken film of ash in the middle, darker than any ground: a pale middle looks like bare asphalt.
    ash = np.clip(1.0 - radius / (0.08 + 0.3 * blotches), 0.0, 1.0) * np.clip(fine + 1.5 * blotches - 0.9, 0.0, 1.0)
    brightness = 0.006 + 0.05 * ash
    color = to_srgb8(np.stack([brightness, brightness * 0.95, brightness * 0.9], axis=2))
    path = ROOT / "engine/content" / "decals" / "scorch_mark.png"
    Image.fromarray(np.dstack([color, np.round(alpha * 255.0).astype(np.uint8)])).save(path, compress_level=9)
    print(path.relative_to(ROOT))


def cloud_light(density, meters_per_pixel, extinction):
    """How much light from the upper left reaches each point of a cloud seen from the side, 0..1."""
    reaching = np.zeros_like(density)
    step = 0.12 / meters_per_pixel
    for number in range(1, 9):
        offset = step * number
        reaching += shift(gaussian_filter(density, offset * 0.35), (offset * 0.8, offset * 0.6), order=1)
    return np.exp(-extinction * reaching * 0.12)


def splat(rows, columns, weights, size, blur):
    """Points added up on a size x size image. blur is in pixels."""
    inside = (rows >= 0) & (rows < size - 1) & (columns >= 0) & (columns < size - 1)
    rows, columns, weights = rows[inside], columns[inside], weights[inside]
    top, left = rows.astype(int), columns.astype(int)
    down, right = rows - top, columns - left
    image = np.zeros(size * size)
    for r, c, share in (
        (top, left, (1 - down) * (1 - right)),
        (top, left + 1, (1 - down) * right),
        (top + 1, left, down * (1 - right)),
        (top + 1, left + 1, down * right),
    ):
        image += np.bincount(r * size + c, weights=weights * share, minlength=size * size)
    return gaussian_filter(image.reshape(size, size), blur)


def ballistic(velocity, drag, sec):
    """Where something thrown from the origin is after sec, with air drag. sec may hold one time per throw."""
    sec = np.maximum(sec, 0.0)
    slowed = (1.0 - np.exp(-drag * sec)) / drag
    place = velocity * slowed[..., None]
    place[..., 1] -= 9.81 / drag * (sec - slowed)
    return place


def thrown_directions(generator, count, steepest_deg, flattest_deg):
    """Directions around straight up, evenly spread by angle, y up."""
    tilt = np.radians(generator.uniform(steepest_deg, flattest_deg, count))
    turn = generator.uniform(0.0, 2.0 * np.pi, count)
    return np.stack([np.sin(tilt) * np.cos(turn), np.cos(tilt), np.sin(tilt) * np.sin(turn)], axis=-1)


def save_sheet(name, sheet):
    packed = io.BytesIO()
    Image.fromarray(sheet).save(packed, format="PNG", compress_level=9)
    (TEXTURES / f"{name}.png").write_bytes(packed.getvalue())
    print(f"{name}.png: {len(packed.getvalue()) / 1e6:.1f} MB")


def side_view(place, size, meters):
    """Rows and columns of places above the middle of the image's bottom edge."""
    return size - 1 - place[:, 1] / meters * size, (place[:, 0] / meters + 0.5) * size


def build_dirt_eruption(cell=256, meters=9.0, duration_sec=1.7):
    """Earth thrown up in jets: grains fall back, the fine dust between them stays in the air."""
    generator = np.random.default_rng(71)
    size = cell * 2
    jets = 46
    heading = thrown_directions(generator, jets, 2.0, 66.0)
    strength = generator.uniform(7.0, 23.0, jets) * (1.15 - 0.45 * np.arccos(heading[:, 1]) / np.radians(66.0))
    grains = 150_000
    jet = generator.choice(jets, grains, p=(share := generator.uniform(0.3, 1.0, jets)) / share.sum())
    speed = strength[jet] * generator.beta(2.2, 1.6, grains)
    velocity = (heading[jet] + generator.normal(0.0, 0.045, (grains, 3))) * speed[:, None]
    fine = generator.random(grains)
    drag = 0.7 + 3.4 * fine**2
    clump = 0.25 + generator.pareto(2.6, grains)
    clump = np.minimum(clump, 9.0)
    sheet = np.zeros((cell * GRID, cell * GRID, 4), dtype=np.uint8)
    pixel = meters / size
    ragged = np.clip(smooth_noise(generator, np.mgrid[0:size, 0:size] / size * 22.0, (32, 32)), 0.0, 1.0)
    for index in range(GRID * GRID):
        sec = 0.012 + duration_sec * (index / (GRID * GRID - 1)) ** 1.35
        place = ballistic(velocity, drag, np.full(grains, sec))
        place += np.sin(place[:, [1, 2, 0]] * 2.3 + jet[:, None]) * 0.10 * sec
        rows, columns = side_view(place, size, meters)
        coarse = splat(rows, columns, clump * (fine < 0.45), size, 1.1)
        dust = splat(rows, columns, fine, size, 1.5 + 9.0 * sec)
        haze = splat(rows, columns, fine, size, 4.0 + 26.0 * sec)
        settled = (0.35 + sec / duration_sec) ** 1.6 * 2.6  # The cloud thins as it spreads; keep it visible.
        density = settled * (0.4 * np.exp(-1.6 * sec) * coarse + (1.0 * dust + 0.9 * haze) * (0.2 + 1.9 * ragged**1.5))
        light = cloud_light(np.minimum(density, 4.0), pixel, 0.9)
        fade = np.clip((1.0 - index / (GRID * GRID - 1)) * 2.2, 0.0, 1.0)
        alpha = np.maximum(1.0 - np.exp(-density * 1.15) - 0.02, 0.0) * fade  # No faint veil over the whole cell.
        earth = 0.45 * coarse / (0.45 * coarse + dust + 1e-3)
        brightness = (0.16 + 0.84 * light) * (1.0 - 0.45 * earth)
        layers = np.stack([brightness * alpha, alpha], axis=2)
        small = layers.reshape(cell, 2, cell, 2, 2).mean(axis=(1, 3))
        top, left = (index // GRID) * cell, (index % GRID) * cell
        target = np.s_[top : top + cell, left : left + cell]
        sheet[target][..., :3] = to_srgb8(small[..., :1] / np.maximum(small[..., 1:], 1e-4))
        sheet[target][..., 3] = np.round(small[..., 1] * edge_mask(cell) * 255.0)
    save_sheet("dirt_eruption_8x8", sheet)


def edge_mask(cell):
    """1 inside, falling to 0 at the sides and the top of a cell. The ground is at the bottom, so only the last rows are
    0 there: enough to keep them out of the next cell's top."""
    column = np.clip(np.minimum(np.arange(cell), np.arange(cell)[::-1]) / (0.22 * cell), 0.0, 1.0)
    row = np.clip(np.arange(cell) / (0.22 * cell), 0.0, 1.0)
    row[-4:] = (1.0, 0.6, 0.0, 0.0)
    smooth_row, smooth_column = (edge * edge * (3.0 - 2.0 * edge) for edge in (row, column))
    return smooth_row[:, None] * smooth_column[None, :]


def build_smoke_streamers(cell=256, meters=11.0, duration_sec=2.6):
    """Burning pieces flying in arcs, each drawing a line of smoke that swells and drifts apart."""
    generator = np.random.default_rng(47)  # A seed whose trails spread apart on screen.
    size = cell * 2
    pieces, puffs = 13, 320
    heading = thrown_directions(generator, pieces, 14.0, 74.0)
    velocity = heading * generator.uniform(9.5, 19.0, pieces)[:, None]
    drag = generator.uniform(0.3, 0.7, pieces)
    life = generator.uniform(0.8, 1.7, pieces)
    thickness = 0.09 + 0.38 * generator.random(pieces) ** 2.0  # Few heavy pieces, many small ones.
    dots = 60
    scatter = generator.normal(0.0, 1.0, (pieces, puffs, dots, 3))
    scatter /= np.maximum(np.linalg.norm(scatter, axis=-1, keepdims=True), 1.0)
    lumps = gaussian_filter(generator.gamma(0.3, 1.0, (pieces, puffs)), (0.0, 11.0))
    lumps = 0.45 + 0.55 * lumps / lumps.mean()  # Uneven, but without gaps: a trail of beads looks drawn.
    # Neighbors drift together, so the line bends and tears instead of swelling into a finger.
    wander = gaussian_filter(generator.normal(0.0, 1.0, (pieces, puffs, 3)), (0.0, 15.0, 0.0))
    drift = 0.24 * wander / wander.std() + generator.normal(0.0, 0.2, (pieces, puffs, 3)) + np.array([0.3, 0.3, 0.0])
    drift = drift[:, :, None]
    smoke_sheet = np.zeros((cell * GRID, cell * GRID, 4), dtype=np.uint8)
    glow_sheet = np.zeros((cell * GRID, cell * GRID, 3), dtype=np.uint8)
    pixel = meters / size
    for index in range(GRID * GRID):
        sec = 0.02 + duration_sec * (index / (GRID * GRID - 1)) ** 1.35
        density, fire = np.zeros((size, size)), np.zeros((size, size))
        for piece in range(pieces):
            born = np.linspace(0.02, life[piece], puffs)
            alive = sec > born
            if not alive.any():
                continue
            age = np.maximum(sec - born, 0.0)
            path = ballistic(np.repeat(velocity[piece][None], puffs, 0), np.full(puffs, drag[piece]), born)
            step = np.linalg.norm(np.gradient(path, axis=0), axis=1)
            spacing = (
                np.minimum(step / step.max(), 1.0) ** 0.8
            )  # A slow piece would pile its smoke up at the top of its arc.
            radius = thickness[piece] * (0.02 + 0.3 * (1.0 - np.exp(-1.1 * age)))
            dying = np.clip((life[piece] - born) / (0.45 * life[piece]), 0.0, 1.0)
            weight = (
                spacing
                * dying
                * lumps[piece]
                * thickness[piece]
                * np.exp(-0.8 * age)
                * (1.0 + 2.0 * np.exp(-age / 0.15))
            )
            place = (
                path[:, None]
                + scatter[piece] * (radius * (0.6 + 0.4 * lumps[piece]))[:, None, None]
                + drift[piece] * age[:, None, None]
            )
            rows, columns = side_view(place[alive].reshape(-1, 3), size, meters)
            density += splat(rows, columns, np.repeat(weight[alive], dots), size, 1.5 + 1.7 * min(sec, 1.5))
            hot = alive & (age < 0.16)
            heat = 1.8 * np.exp(-age[hot] / 0.03 - sec / 0.6) * dying[hot]
            rows, columns = side_view(place[hot][:, :14].reshape(-1, 3), size, meters)
            fire += splat(rows, columns, np.repeat(heat, 14), size, 0.8)
        light = cloud_light(np.minimum(density * 1.4, 4.0), pixel, 0.9)
        fade = np.clip((1.0 - index / (GRID * GRID - 1)) * 2.5, 0.0, 1.0)
        alpha = np.maximum(1.0 - np.exp(-density * 1.5) - 0.02, 0.0) * fade
        glow = np.clip(fire * 0.35, 0.0, 1.0)
        hue = [np.interp(glow, FIRE_LEVELS, channel) for channel in np.transpose(FIRE_COLORS)]
        layers = np.dstack([(0.14 + 0.86 * light) * alpha, alpha, *(glow * channel for channel in hue)])
        small = layers.reshape(cell, 2, cell, 2, 5).mean(axis=(1, 3))
        top, left = (index // GRID) * cell, (index % GRID) * cell
        target = np.s_[top : top + cell, left : left + cell]
        smoke_sheet[target][..., :3] = to_srgb8(small[..., :1] / np.maximum(small[..., 1:2], 1e-4))
        smoke_sheet[target][..., 3] = np.round(np.maximum(small[..., 1], small[..., 2]) * edge_mask(cell) * 255.0)
        glow_sheet[target] = to_srgb8(small[..., 2:] / np.maximum(small[..., 1:2], 0.25))
    save_sheet("smoke_streamers_8x8", smoke_sheet)
    save_sheet("smoke_streamers_glow_8x8", glow_sheet)


def split_triangles(triangles):
    a, b, c = triangles[:, 0], triangles[:, 1], triangles[:, 2]
    ab, bc, ca = (a + b) / 2, (b + c) / 2, (c + a) / 2
    return np.concatenate([np.stack(part, axis=1) for part in ((a, ab, ca), (b, bc, ab), (c, ca, bc), (ab, bc, ca))])


def chunk_triangles(generator, stretch):
    """A broken piece about 1 m long as flat triangles: sharp edges between a few breaks, each break a little rough."""
    corners = generator.uniform(-1.0, 1.0, size=(18, 3)) * stretch
    corners -= (corners.max(axis=0) + corners.min(axis=0)) / 2.0
    hull = ConvexHull(corners)
    triangles = corners[hull.simplices]
    normals = np.cross(triangles[:, 1] - triangles[:, 0], triangles[:, 2] - triangles[:, 0])
    inward = np.einsum("ij,ij->i", normals, hull.equations[:, :3]) < 0.0
    triangles[inward] = triangles[inward][:, ::-1]
    for _ in range(2):
        triangles = split_triangles(triangles)
    places = np.moveaxis(triangles, 2, 0)
    rough = np.stack([smooth_noise(generator, (places + 2.0) * 5.0, (24, 24, 24)) for _ in range(3)], axis=-1)
    triangles = triangles + (rough - 0.5) * 0.11
    triangles *= 0.5 / np.abs(triangles).max()
    normals = np.cross(triangles[:, 1] - triangles[:, 0], triangles[:, 2] - triangles[:, 0])
    normals /= np.maximum(np.linalg.norm(normals, axis=1, keepdims=True), 1e-9)
    return triangles, normals


def flat_coordinates(triangles, normals):
    """Texture coordinates of each triangle seen along the axis it faces."""
    facing = np.abs(normals).argmax(axis=1)
    sides = np.array([[1, 2], [0, 2], [0, 1]])[facing]
    return np.take_along_axis(triangles, sides[:, None, :], axis=2) * 1.5


def build_asphalt_break(directory):
    """The broken side of asphalt: pale stones in dark tar. Repeats."""
    generator = np.random.default_rng(8)
    size, stones = 256, 1500
    centers = generator.random((stones, 2)) * size
    shades = np.where(generator.random(stones) < 0.45, generator.uniform(0.55, 1.0, stones), 0.3)
    pixels = np.moveaxis(np.mgrid[0:size, 0:size], 0, 2) + 0.5
    away, nearest = cKDTree(centers, boxsize=size).query(pixels, k=2)
    tar = np.clip((away[..., 1] - away[..., 0]) / 1.5, 0.0, 1.0)
    image = 0.3 + (shades[nearest[..., 0]] - 0.3) * tar
    image *= generator.uniform(0.86, 1.0, image.shape)
    Image.fromarray(to_srgb8(np.repeat(image[..., None], 3, axis=2))).save(directory / "asphalt_break.png")


def build_debris():
    """Three chunks, engine://models/explosion_debris/explosion_debris.gltf/mesh_lump, mesh_slab and mesh_shard."""
    generator = np.random.default_rng(3)
    directory = ROOT / "engine/content" / "models" / "explosion_debris"
    directory.mkdir(parents=True, exist_ok=True)
    build_asphalt_break(directory)
    binary = b""
    views, accessors, meshes = [], [], []
    chunks = {"lump": (1.0, 0.75, 0.9), "slab": (1.0, 0.3, 0.8), "shard": (1.0, 0.35, 0.5)}
    for name, stretch in chunks.items():
        triangles, normals = chunk_triangles(generator, np.array(stretch))
        positions = triangles.reshape(-1, 3)
        first = len(accessors)
        for kind, values in (
            ("VEC3", positions),
            ("VEC3", np.repeat(normals, 3, axis=0)),
            ("VEC2", flat_coordinates(triangles, normals).reshape(-1, 2)),
        ):
            data = values.astype("<f4").tobytes()
            views.append({"buffer": 0, "byteOffset": len(binary), "byteLength": len(data)})
            accessors.append({"bufferView": len(views) - 1, "componentType": 5126, "count": len(values), "type": kind})
            binary += data
        accessors[first] |= {"min": positions.min(axis=0).tolist(), "max": positions.max(axis=0).tolist()}
        attributes = {"POSITION": first, "NORMAL": first + 1, "TEXCOORD_0": first + 2}
        meshes.append({"name": name, "primitives": [{"attributes": attributes, "material": 0}]})
    model = {
        "asset": {"version": "2.0"},
        "scene": 0,
        "scenes": [{"nodes": [0, 1, 2]}],
        "nodes": [{"name": name, "mesh": index} for index, name in enumerate(chunks)],
        "meshes": meshes,
        "materials": [
            {
                "name": "chunk",
                "pbrMetallicRoughness": {
                    "baseColorTexture": {"index": 0},
                    "metallicFactor": 0.0,
                    "roughnessFactor": 1.0,
                },
            },
        ],
        "textures": [{"source": 0}],
        "images": [{"uri": "asphalt_break.png"}],
        "buffers": [{"uri": "explosion_debris.bin", "byteLength": len(binary)}],
        "bufferViews": views,
        "accessors": accessors,
    }
    (directory / "explosion_debris.bin").write_bytes(binary)
    (directory / "explosion_debris.gltf").write_text(json.dumps(model, indent=2) + "\n", encoding="utf-8", newline="\n")
    print(directory.relative_to(ROOT))


def main():
    for source in SOURCES:
        build(source)
    build_dirt_eruption()
    build_smoke_streamers()
    build_scorch_mark()
    build_debris()


if __name__ == "__main__":
    refuse_arguments(__doc__)
    main()

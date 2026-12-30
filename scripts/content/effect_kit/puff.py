"""A puff of smoke, or the fireball of an explosion, that swells and rises while the view follows it."""

import math
from dataclasses import dataclass

import numpy as np
from scipy.ndimage import gaussian_filter, map_coordinates, shift, zoom

from effect_kit.fluid import VELOCITY_LOSS_PER_SEC, Box, advect, boost_vorticity, lose, trace_paths
from effect_kit.sheet import save_sheet, to_srgb

GRID_SIDE = 8
FRAMES = GRID_SIDE * GRID_SIDE
FRAME_PIXELS = 256
STEPS_PER_FRAME = 4


@dataclass(frozen=True)
class Fire:
    """Burning gas inside the puff. It cools from the outside in, and what has cooled is puff."""

    burning_sec: float  # Until the hottest gas is out.
    lift: float  # Pull upwards on the hottest gas, added to the buoyancy of the puff.
    swelling_per_sec: float  # How fast the gas expands at the start, and how soon that ends.
    swelling_sec: float
    patchiness: float  # 0 burns out evenly; more leaves bright pockets between parts that are smoke early.
    # Linear color where the gas is about to go out, and at its hottest.
    dull_color: tuple[float, float, float] = (1.0, 0.13, 0.008)
    hot_color: tuple[float, float, float] = (1.0, 0.52, 0.12)
    contrast: float = 2.2  # Higher keeps the light to the hottest gas, with dark folds between.


@dataclass(frozen=True)
class Puff:
    """Lengths are in widths of the simulated box, which is one frame of the flipbook."""

    seed: int  # Another one is another puff.
    cells: int  # Along each side of the simulated box.
    length_sec: float
    start_radius: float
    lumpiness: float
    buoyancy: float
    cooling_per_sec: float
    stir_speed: float
    stir_force: float
    # How many swells fit across the box, fewest and most: of the first motion, and of the stirring after it.
    start_swells: tuple[float, float]
    start_falloff: float  # Closer to 0 gives the small swells more of the first motion.
    stir_swells: tuple[float, float]
    vorticity_boost: float
    density_loss_per_sec: float
    thin_smoke_loss_per_sec: float
    extinction: float
    # Opacity is stored for thinner smoke than the light sees, or most of a puff would be fully opaque and look flat.
    opacity_extinction_share: float
    scatter_forward: float
    # Light that has scattered many times reaches deeper: (share, extinction left, spread in 1/128 of the box).
    many_times_scattered: tuple[tuple[float, float, float], ...]
    # Light from the viewer's side can come from a cone this wide. Baked as one straight ray it lights every fold alike.
    viewer_light_tilt_deg: float
    # Thins the rim and draws the folds stronger, for smoke of many puffs over each other, which average them away.
    made_for_overlap: bool
    # Enlarges every frame until the puff fills it, so that a young, small puff is as sharp as an old one. The growth is
    # then missing in the sheet: the effect's SizeOverLife has to do it.
    fills_frame: bool = False
    fire: Fire | None = None

    def bake(self, name, folder, is_draft):
        """Writes the sheets, 64 frames in an 8 x 8 grid each, and returns the frames for the preview."""
        frames = np.stack(list(bake_frames(self, DRAFT_CELLS if is_draft else self.cells)))
        if self.fills_frame:
            frames = fill_frames(frames)
        positive = np.concatenate([to_srgb(frames[..., :3]), frames[..., OPACITY]], -1)
        save_sheet(positive, GRID_SIDE, folder / f"{name}_positive.png")
        save_sheet(to_srgb(frames[..., 3:6]), GRID_SIDE, folder / f"{name}_negative.png")
        motion = 0.5 + frames[:, ::2, ::2, MOTION] / (2 * MOTION_RANGE)
        motion = np.concatenate([motion, np.zeros_like(motion[..., :1])], -1)
        save_sheet(to_srgb(motion), GRID_SIDE, folder / f"{name}_motion.png")
        lit = (0.5 * frames[..., :1] + 0.9 * frames[..., 1:2] + 0.4 * frames[..., 2:3]).repeat(3, -1)
        if self.fire:
            glow = color_fire(self.fire, frames[..., FIRE])
            save_sheet(to_srgb(glow), GRID_SIDE, folder / f"{name}_glow.png")
            lit = PREVIEW_SOOT * lit + 4.0 * glow
        opacity = frames[..., OPACITY]
        return lit * opacity + PREVIEW_BACKGROUND * (1.0 - opacity)


DRAFT_CELLS = 80
PREVIEW_BACKGROUND = 0.05
PREVIEW_SOOT = 0.2  # The smoke of a fire is dark; in the effect, its Color module says how dark.
# Channels of a baked frame. LIGHT comes from the right, above, the viewer, the left, below and behind.
LIGHT, OPACITY, MOTION, FIRE = slice(0, 6), slice(6, 7), slice(7, 9), slice(9, None)
# Without this blur the fine curls of many puffs add up to grain, and old smoke, which has mixed with air, to wool.
FRESH_SMOKE_BLUR_PIXELS = 0.5
OLD_SMOKE_BLUR_PIXELS = 0.8
STRAY_SMOKE_FADE = (2.1, 2.9)
# Depth stands out more in curls below CURL_PIXELS, light in whole billows. 0 strength leaves them as simulated.
CURL_PIXELS = 6.0
CURL_STRENGTH = 0.55
BILLOW_PIXELS = 22.0
BILLOW_STRENGTH = 0.75
# Smoke below about this optical depth is thinned, or the rim of a puff shows as a film with a sharp outline.
THIN_SMOKE_DEPTH = 0.75
# Contrast and gain of the light from every side but behind, and how much of the light from behind is kept.
SHADING_CONTRAST = 1.5
SHADING_GAIN = 2.25
BEHIND_LIGHT_SHARE = 0.6
# How deep the cooler outside of a fireball reaches in at the start.
FIRE_RIM = 0.08
SMOKE_KEPT_IN_SWELLING = 0.6
# A filled frame reaches this much farther than the last texel that is at least this opaque.
FRAME_MARGIN = 1.06
FILLED_OPACITY = 0.03
# FlipbookMotionRange in engine/render/shaders/Particles.slang.
MOTION_RANGE = 0.1


def simulate(puff, cells):
    """Yields (density, sideways velocity, upward velocity, fire or None) for every frame."""
    box = Box(cells, puff.seed)
    right, up, depth = box.place
    radius = np.sqrt(right**2 + up**2 + depth**2)
    surface = puff.start_radius * (1.0 + puff.lumpiness * box.noise(2, 5, -1.0) + 0.12 * box.noise(5, 16, -1.3))
    density = np.clip((surface - radius) / 0.03, 0.0, 1.0).astype(np.float32)
    density *= np.clip(0.85 + 0.35 * box.noise(6, 40, -1.2), 0.2, 1.6)
    heat = density.copy()
    burning = np.clip((surface - radius) / FIRE_RIM + 0.6, 0.0, 1.0).astype(np.float32) if puff.fire else None
    if puff.fire:
        burning = np.clip(burning * (0.8 + puff.fire.patchiness * box.noise(2, 6, -1.0)), 0.0, 1.0)
    calm_outside = np.exp(-((radius / 0.24) ** 4))
    velocity = [puff.stir_speed * box.noise(*puff.start_swells, puff.start_falloff) * calm_outside for _ in range(3)]
    velocity, curl = box.make_incompressible(velocity)
    stir, _ = box.make_incompressible([box.noise(*puff.stir_swells, -1.0) for _ in range(3)])
    farthest = np.maximum(np.maximum(np.abs(right), np.abs(up)), np.abs(depth))
    inside = np.clip((0.485 - farthest) / 0.05, 0.0, 1.0).astype(np.float32)

    step = puff.length_sec / (FRAMES * STEPS_PER_FRAME)
    for frame in range(FRAMES):
        yield density, velocity[0], velocity[1], burning
        for substep in range(STEPS_PER_FRAME):
            # The view follows the puff, so it stays in the middle of its frame.
            mass = float(density.sum()) + 1e-6
            for part, place in zip(velocity, box.place, strict=True):
                part -= float((density * part).sum() / mass) + 0.8 * float((density * place).sum() / mass)
            path = trace_paths(*velocity, np.float32(step * cells))
            density, heat = advect(density, path), advect(heat, path)
            velocity = [advect(part, path) for part in velocity]
            velocity[1] += np.float32(step * puff.buoyancy) * heat
            heat *= inside * lose(puff.cooling_per_sec, step)
            density *= inside * lose(puff.density_loss_per_sec, step)
            density = np.maximum(
                density - np.float32(puff.thin_smoke_loss_per_sec * step) * np.exp(-6.0 * density), 0.0
            )
            game_time = (frame + substep / STEPS_PER_FRAME) * puff.length_sec / FRAMES
            force = np.float32(puff.stir_force * step * math.exp(-0.5 * game_time)) * np.minimum(density * 3.0, 1.0)
            for part, push in zip(velocity, stir, strict=True):
                part += force * push
                part *= lose(VELOCITY_LOSS_PER_SEC, step)
            expansion = None
            if puff.fire:
                burning = advect(burning, path)
                velocity[1] += np.float32(step * puff.fire.lift) * burning
                burning = inside * np.maximum(burning - np.float32(step / puff.fire.burning_sec), 0.0)
                expansion = (
                    np.float32(puff.fire.swelling_per_sec * math.exp(-game_time / puff.fire.swelling_sec)) * burning
                )
                # Gas that swells makes its smoke no thinner here, or the fireball would turn into glass.
                density = np.minimum(density * (1.0 + SMOKE_KEPT_IN_SWELLING * step * expansion), 1.6)
            boost_vorticity(*velocity, curl, density, np.float32(puff.vorticity_boost * step))
            velocity, curl = box.make_incompressible(velocity, expansion)


def forward_phase(cosine, forward):
    """Henyey-Greenstein, 1 where light scatters evenly."""
    return (1 - forward**2) / (1 + forward**2 - 2 * forward * cosine) ** 1.5


def bake_frame(puff, density, velocity_right, velocity_up, burning):
    """[row, column, channel]: light from right, up, viewer, left, down, behind; opacity; motion right and down;
    how hot the fire is, for a puff with one."""
    cells = density.shape[0]
    extinction = np.maximum(density - 0.004, 0.0) * (puff.extinction / cells)

    def depth_from(axis, high_side):
        along = np.flip(extinction, axis) if high_side else extinction
        depth = np.cumsum(along, axis) - 0.5 * along
        return np.flip(depth, axis) if high_side else depth

    def depth_from_tilted_viewer(up, right):
        depth = np.empty_like(extinction)
        passed = np.zeros_like(extinction[0])
        tilt = math.tan(math.radians(puff.viewer_light_tilt_deg))
        way = (up * tilt, right * tilt)
        longer = math.hypot(1.0, tilt)
        for layer in range(cells - 1, -1, -1):
            depth[layer] = passed + 0.5 * longer * extinction[layer]
            passed = shift(passed + longer * extinction[layer], way, order=1)
        return depth

    seen = extinction * np.exp(-depth_from(0, True))
    seen_total = seen.sum(0) + 1e-6
    thick = 1.0 - np.exp(-gaussian_filter(extinction, 3.0 * cells / 128) * cells * 0.12)
    channels = []
    # (axis, light on its high side, cosine between the light's way and the way to the viewer)
    for axis, high_side, cosine in (
        (2, True, 0),
        (1, True, 0),
        (0, True, -1),
        (2, False, 0),
        (1, False, 0),
        (0, False, 1),
    ):
        if (axis, high_side) == (0, True) and puff.viewer_light_tilt_deg > 0.0:
            depths = [depth_from_tilted_viewer(*way) for way in ((1, 0), (-1, 0), (0, 1), (0, -1))]
        else:
            depths = [depth_from(axis, high_side)]
        light = 0.0
        for depth in depths:
            light += 0.25 * forward_phase(cosine, puff.scatter_forward) * np.exp(-depth)
            for share, left, spread in puff.many_times_scattered:
                light += share * thick * gaussian_filter(np.exp(-left * depth), spread * cells / 128)
        light /= len(depths)
        channels.append((seen * light).sum(0) / seen_total)
    channels.append(1.0 - np.exp(-puff.opacity_extinction_share * extinction.sum(0)))
    frame_sec = puff.length_sec / FRAMES
    channels.append((seen * velocity_right).sum(0) / seen_total * frame_sec)
    channels.append(-(seen * velocity_up).sum(0) / seen_total * frame_sec)
    if burning is not None:
        channels.append((seen * burning).sum(0) / seen_total)
    image = np.stack(channels, -1)[::-1]
    image = zoom(image, (FRAME_PIXELS / cells, FRAME_PIXELS / cells, 1), order=1)
    return spread_past_edges(image)


def spread_past_edges(image):
    """Fills texels without smoke from their neighbours, so filtering at an edge does not mix in black."""
    opacity = image[..., 6:7]
    colors = np.concatenate([image[..., LIGHT], image[..., FIRE]], -1)
    light, weight = colors * (opacity + 1e-5), opacity + 1e-5
    for reach in (2, 6, 16):
        light = light + 0.02 * gaussian_filter(colors * opacity, (reach, reach, 0))
        weight = weight + 0.02 * gaussian_filter(opacity, (reach, reach, 0))
    motion = gaussian_filter(image[..., MOTION] * opacity, (3, 3, 0)) / (gaussian_filter(opacity, (3, 3, 0)) + 1e-4)
    colors = light / weight
    return np.concatenate([colors[..., LIGHT], opacity, motion, colors[..., 6:]], -1)


def fade_stray_smoke(image):
    """Fades arms that reach far out of the puff; distance counts in the puff's own spread along x and y."""
    opacity = image[..., 6]
    y, x = np.mgrid[0 : opacity.shape[0], 0 : opacity.shape[1]].astype(np.float32)

    def distance_along(axis):
        middle = np.average(axis, weights=opacity)
        return (axis - middle) / np.sqrt(np.average((axis - middle) ** 2, weights=opacity))

    start, end = STRAY_SMOKE_FADE
    kept = np.clip((end - np.hypot(distance_along(x), distance_along(y))) / (end - start), 0.0, 1.0)
    faded = image.copy()
    faded[..., 6] = opacity * kept * kept * (3 - 2 * kept)
    return faded


def soften_with_age(image, age):
    """Blurs light and opacity, age 0 to 1."""
    opacity = image[..., 6:7] + 1e-4
    reach = FRESH_SMOKE_BLUR_PIXELS + (OLD_SMOKE_BLUR_PIXELS - FRESH_SMOKE_BLUR_PIXELS) * age**0.6

    def blur(field):
        return gaussian_filter(field, (reach, reach, 0), mode="nearest")

    return np.concatenate([blur(image[..., :6] * opacity) / blur(opacity), blur(opacity) - 1e-4, image[..., 7:]], -1)


def bring_out_curls(image):
    """Raises depth and light against their local mean, because overlapping puffs average the shapes away."""

    def blur(field, pixels):
        return gaussian_filter(field, (pixels, pixels, 0))

    depth = -np.log(1 - np.clip(image[..., 6:7], 0.0, 0.996))
    curls = np.clip((depth + 0.02) / (blur(depth, CURL_PIXELS) + 0.02), 0.25, 4.0) ** CURL_STRENGTH
    opacity = 1 - np.exp(-depth * curls)
    weight = opacity + 1e-3
    mean_light = blur(image[..., :6] * weight, BILLOW_PIXELS) / blur(weight, BILLOW_PIXELS)
    billows = np.clip((image[..., :6] + 0.01) / (mean_light + 0.01), 0.4, 2.5) ** BILLOW_STRENGTH
    return np.concatenate([image[..., :6] * billows, opacity, image[..., 7:]], -1)


def thin_the_rim(image):
    depth = -np.log(1 - np.clip(image[..., 6], 0.0, 0.996))
    thinned = image.copy()
    thinned[..., 6] = 1 - np.exp(-depth * depth / (depth + THIN_SMOKE_DEPTH))
    return thinned


def deepen_shading(image):
    """Darkens the folds, because overlapping puffs average their shading away. Light from behind has no folds."""
    shaded = image.copy()
    shaded[..., :5] = SHADING_GAIN * np.maximum(image[..., :5], 0.0) ** SHADING_CONTRAST
    shaded[..., 5] *= BEHIND_LIGHT_SHARE
    return shaded


def color_fire(fire, heat):
    """The light of the fire from how hot it is, 0 to 1."""
    dull, hot = np.array(fire.dull_color), np.array(fire.hot_color)
    return heat**fire.contrast * (dull + (hot - dull) * heat)


def fill_frames(frames):
    """Enlarges each frame around its middle; the part that is shown never shrinks, so the puff does not pulse."""
    side = np.abs(np.linspace(-1.0, 1.0, FRAME_PIXELS, dtype=np.float32))
    from_middle = np.maximum(side[None, :], side[:, None])
    reach = [float(from_middle[frame[..., 6] > FILLED_OPACITY].max(initial=0.0)) for frame in frames]
    shown = np.minimum(gaussian_filter(np.maximum.accumulate(reach), 3.0, mode="nearest") * FRAME_MARGIN, 1.0)
    growth = np.gradient(np.log(shown))
    line = np.linspace(-0.5, 0.5, FRAME_PIXELS, dtype=np.float32)
    filled = np.empty_like(frames)
    for index, frame in enumerate(frames):
        at = (np.linspace(-1.0, 1.0, FRAME_PIXELS) * shown[index] + 1.0) * 0.5 * (FRAME_PIXELS - 1)
        rows, columns = np.meshgrid(at, at, indexing="ij")
        for channel in range(frame.shape[-1]):
            filled[index, ..., channel] = map_coordinates(frame[..., channel], (rows, columns), order=1)
        # Seen from a window that widens, everything also moves towards the middle.
        filled[index, ..., 7] = filled[index, ..., 7] / shown[index] - growth[index] * line[None, :]
        filled[index, ..., 8] = filled[index, ..., 8] / shown[index] - growth[index] * line[:, None]
    return filled


def bake_frames(puff, cells):
    for index, state in enumerate(simulate(puff, cells)):
        frame = bake_frame(puff, *state)
        if puff.made_for_overlap:
            frame = bring_out_curls(soften_with_age(fade_stray_smoke(frame), index / (FRAMES - 1)))
            frame = deepen_shading(thin_the_rim(frame))
        yield frame
        print(f"[make_effect_texture] frame {index + 1} of {FRAMES}", flush=True)

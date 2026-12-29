"""Flames that stand on one spot and loop, such as those of a campfire or a torch."""

from dataclasses import dataclass

import numpy as np
from PIL import Image

from effect_kit.fluid import VELOCITY_LOSS_PER_SEC, Box, advect, boost_vorticity, lose, trace_paths
from effect_kit.sheet import save_sheet, to_srgb

COLUMNS, ROWS = 16, 8
FRAMES = COLUMNS * ROWS
FRAME_WIDTH, FRAME_HEIGHT = 128, 256
FRAMES_PER_SEC = 30
STEPS_PER_FRAME = 3
WARM_UP_FRAMES = 30
CROSSFADE_FRAMES = 16
LOOP_SEARCH_FRAMES = 24  # The start of the loop is picked among this many frames.
DRAFT_CELLS = 48


@dataclass(frozen=True)
class Flame:
    """Lengths are in widths of the simulated box, which is one frame of the flipbook; a frame is 2 high."""

    seed: int  # Another one is another flame.
    cells: int  # Along the width of the simulated box.
    source_radius: float  # Of the burning spot at the bottom.
    source_patchiness: float  # 0 burns evenly; 1 leaves gaps that wander, so the flame splits into tongues.
    flicker_per_sec: float  # How fast those gaps wander.
    gas_speed: float  # How fast the gas leaves the source.
    burning_sec: float  # Until the gas is out: with the lift this makes the height.
    thin_gas_burns_faster: (
        float  # Gas that has mixed with air goes out this many times sooner: more gives sharp tongues.
    )
    lift: float  # Pull upwards on the hottest gas.
    swelling_per_sec: float
    stir_force: float
    stir_swells: tuple[float, float]  # How many swells of the stirring fit across the box, fewest and most.
    vorticity_boost: float
    thickness: float  # How much light a widths-deep flame gives: more is a fuller, less see-through body.
    threads: float  # 0 glows all through; 1 glows only in the thin skin where gas meets air, which folds into threads.
    # Linear colors from the faintest wisp to the core.
    colors: tuple[tuple[float, float, float], ...] = (
        (0.55, 0.028, 0.001),
        (0.85, 0.055, 0.002),
        (1.0, 0.115, 0.005),
        (1.0, 0.19, 0.012),
        (1.0, 0.28, 0.026),
        (1.0, 0.37, 0.05),
    )

    def bake(self, name, folder, is_draft):
        """Writes the sheet, 128 frames of 1 x 2 in a 16 x 8 grid that loop at 30 frames per second, and returns the
        frames for the preview."""
        glow = cut_loop(np.stack(list(bake_frames(self, DRAFT_CELLS if is_draft else self.cells))))
        stops = np.linspace(0.0, 1.0, len(self.colors)) ** COLOR_STOP_POWER
        color = np.stack([np.interp(glow, stops, channel) for channel in np.transpose(self.colors)], -1)
        frames = color * (glow**GLOW_CONTRAST * edge_mask())[..., None]
        save_sheet(to_srgb(frames), COLUMNS, folder / f"{name}.png")
        return frames


COLOR_STOP_POWER = 1.6
GLOW_CONTRAST = 1.75
# The skin is gas this much burnt, 0 to 1; its gain keeps the flame about as bright as one that glows all through.
SKIN_BURNING = 0.3
SKIN_WIDTH = 0.17
SKIN_GAIN = 1.5


def smooth_step(value, start, end):
    along = np.clip((value - start) / (end - start), 0.0, 1.0)
    return (along * along * (3.0 - 2.0 * along)).astype(np.float32)


def edge_mask():
    """0 along the rim of a frame, so that neighbors do not bleed into each other, and at the root of the flame, so that
    a sprite does not start with a hard edge."""
    across = np.minimum(np.arange(FRAME_WIDTH), np.arange(FRAME_WIDTH)[::-1])
    down = np.arange(FRAME_HEIGHT)
    sides = smooth_step(across, 1, 10)[None, :]
    return sides * (smooth_step(down, 1, 14) * smooth_step(down[::-1], 6, 64))[:, None]


def simulate(flame, cells):
    """Yields how hot the gas is, 0 to 1, for every frame."""
    box = Box(cells, flame.seed, height=2)
    right, up, depth = box.place
    height = up + 1.0  # Above the bottom of the frame.
    from_middle = np.sqrt(right**2 + depth**2)
    gaps = box.noise(3, 9, -0.8)
    stir, _ = box.make_incompressible([box.noise(*flame.stir_swells, -1.0) for _ in range(3)])
    calm = smooth_step(0.5 - np.maximum(np.abs(right), np.abs(depth)), 0.0, 0.08)
    calm = calm * smooth_step(height, 0.0, 0.06) * smooth_step(2.0 - height, 0.0, 0.25)
    layer = smooth_step(height, 0.04, 0.08) * smooth_step(height, 0.2, 0.13)
    bowl = np.sqrt(np.clip((height - 0.03) / 0.12, 0.0, 1.0))  # A flat bottom would show as a straight edge.

    velocity = [np.zeros(box.shape, np.float32) for _ in range(3)]
    curl = np.zeros((3, *box.shape), np.float32)
    burning = np.zeros(box.shape, np.float32)
    step = 1.0 / (FRAMES_PER_SEC * STEPS_PER_FRAME)
    for index in range((WARM_UP_FRAMES + LOOP_SEARCH_FRAMES + FRAMES + CROSSFADE_FRAMES) * STEPS_PER_FRAME):
        # The gaps come from one still noise that slides through the source, and the stirring from another one.
        slid = index * step * flame.flicker_per_sec * cells / 6.0
        patches = np.take(gaps, [int(slid) % box.shape[1], (int(slid) + 1) % box.shape[1]], axis=1)
        patches = patches[:, :1] * (1.0 - slid % 1.0) + patches[:, 1:] * (slid % 1.0)
        reach = flame.source_radius * bowl * (1.0 + 0.5 * flame.source_patchiness * patches)
        source = layer * smooth_step(reach - from_middle, 0.0, 0.05)
        burning = np.maximum(burning, source)

        path = trace_paths(*velocity, np.float32(step * cells))
        burning = advect(burning, path)
        velocity = [advect(part, path) for part in velocity]
        loss = np.float32(step / flame.burning_sec) * (1.0 + flame.thin_gas_burns_faster * (1.0 - burning) ** 2)
        burning = calm * np.maximum(burning - loss, 0.0)
        velocity[1] += np.float32(step * flame.lift) * burning
        velocity[1] += source * np.maximum(flame.gas_speed - velocity[1], 0.0)
        turned = int(index * step * cells * 0.7)
        for part, push in zip(velocity, stir, strict=True):
            part += np.float32(step * flame.stir_force) * np.minimum(burning * 3.0, 1.0) * np.roll(push, turned, axis=1)
            part *= calm * lose(VELOCITY_LOSS_PER_SEC, step)
        boost_vorticity(*velocity, curl, burning, np.float32(flame.vorticity_boost * step))
        velocity, curl = box.make_incompressible(velocity, np.float32(flame.swelling_per_sec) * burning)
        if (index + 1) % STEPS_PER_FRAME == 0 and index >= WARM_UP_FRAMES * STEPS_PER_FRAME:
            yield burning


def bake_frames(flame, cells):
    """[row, column]: how much light the flame sends to the viewer, 0 to 1."""
    # Fresh gas has not met air yet and stays dark, so the flame is a hollow sheet at the root and shows threads above.
    count = LOOP_SEARCH_FRAMES + FRAMES + CROSSFADE_FRAMES
    for index, burning in enumerate(simulate(flame, cells)):
        body = smooth_step(burning, 0.0, 0.6) * (1.0 - 0.9 * smooth_step(burning, 0.7, 0.95))
        skin = np.exp(-(((burning - SKIN_BURNING) / SKIN_WIDTH) ** 2)) * smooth_step(burning, 0.0, 0.1)
        light = (body + flame.threads * (SKIN_GAIN * skin - body)).sum(0) * (flame.thickness / cells)
        glow = Image.fromarray((1.0 - np.exp(-light))[::-1]).resize((FRAME_WIDTH, FRAME_HEIGHT), Image.BICUBIC)
        yield np.clip(np.asarray(glow), 0.0, 1.0)
        print(f"[make_effect_texture] frame {index + 1} of {count}", flush=True)


def cut_loop(frames):
    """The frames that end most like they start; the first ones grow out of what follows the last."""
    fade = CROSSFADE_FRAMES
    small = frames[:, ::4, ::4]
    starts = range(LOOP_SEARCH_FRAMES)
    start = min(starts, key=lambda s: np.abs(small[s : s + fade] - small[s + FRAMES : s + FRAMES + fade]).mean())
    loop = frames[start : start + FRAMES].copy()
    for index in range(fade):
        weight = (index + 1) / (fade + 1)
        loop[index] = frames[start + FRAMES + index] * (1.0 - weight) + loop[index] * weight
    return loop

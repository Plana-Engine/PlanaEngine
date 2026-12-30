"""A ragged wood flame of fine threads: the tall flames in the middle of a campfire."""

from effect_kit.flame import Flame

CONTENT = "engine/content"
RECIPE = Flame(
    seed=3,
    cells=96,
    source_radius=0.125,
    source_patchiness=0.8,
    flicker_per_sec=6.0,
    gas_speed=2.2,
    burning_sec=1.4,
    thin_gas_burns_faster=3.0,
    lift=37.0,
    swelling_per_sec=0.0,
    stir_force=6.5,
    stir_swells=(2, 6),
    vorticity_boost=3.5,
    thickness=8.5,
    threads=0.45,
)

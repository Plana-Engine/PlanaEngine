"""A calmer wood flame of smooth, pointed tongues: the low flames around the logs of a campfire."""

from effect_kit.flame import Flame

CONTENT = "engine/content"
RECIPE = Flame(
    seed=7,
    cells=96,
    source_radius=0.13,
    source_patchiness=0.8,
    flicker_per_sec=6.0,
    gas_speed=2.4,
    burning_sec=1.7,
    thin_gas_burns_faster=4.5,
    lift=32.0,
    swelling_per_sec=0.0,
    stir_force=3.5,
    stir_swells=(2, 6),
    vorticity_boost=2.0,
    thickness=8.0,
    threads=0.2,
)

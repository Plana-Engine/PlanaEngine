"""A yellow wood flame that splits into tongues: campfires, torches, burning wreckage."""

from effect_kit.flame import Flame

CONTENT = "engine/content"
RECIPE = Flame(
    seed=3,
    cells=96,
    source_radius=0.14,
    source_patchiness=0.8,
    flicker_per_sec=6.0,
    gas_speed=2.4,
    burning_sec=0.9,
    lift=22.0,
    swelling_per_sec=0.3,
    stir_force=5.0,
    stir_swells=(2, 6),
    vorticity_boost=6.0,
    thickness=8.0,
)

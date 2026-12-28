"""A soft puff of rising smoke, for many puffs over each other: columns of smoke, steam, dust."""

from effect_kit.puff import Puff

CONTENT = "engine/content"
RECIPE = Puff(
    seed=11,
    cells=160,
    length_sec=4.0,
    start_radius=0.16,
    lumpiness=0.16,
    buoyancy=0.35,
    cooling_per_sec=0.45,
    stir_speed=0.2,
    stir_force=0.45,
    start_swells=(2, 16),
    start_falloff=-1.75,
    stir_swells=(2, 7),
    vorticity_boost=0.28,
    density_loss_per_sec=0.1,
    thin_smoke_loss_per_sec=0.1,
    extinction=80.0,
    opacity_extinction_share=0.25,
    scatter_forward=0.45,
    many_times_scattered=((0.24, 0.45, 1.0), (0.08, 0.13, 3.0)),
    viewer_light_tilt_deg=50.0,
    made_for_overlap=True,
)

"""Dense, curling smoke torn up by an explosion."""

from effect_kit.puff import Puff

CONTENT = "engine/content"
RECIPE = Puff(
    seed=21,
    cells=160,
    length_sec=2.1,
    start_radius=0.17,
    lumpiness=0.27,
    buoyancy=0.38,
    cooling_per_sec=0.8,
    stir_speed=0.25,
    stir_force=1.5,
    start_swells=(2.5, 24),
    start_falloff=-1.3,
    stir_swells=(5, 22),
    vorticity_boost=2.0,
    density_loss_per_sec=0.05,
    thin_smoke_loss_per_sec=0.05,
    extinction=170.0,
    opacity_extinction_share=0.4,
    scatter_forward=0.35,
    many_times_scattered=((0.34, 0.45, 1.0), (0.14, 0.13, 3.0)),
    viewer_light_tilt_deg=0.0,
    made_for_overlap=False,
)

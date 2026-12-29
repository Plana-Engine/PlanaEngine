"""A piece of an explosion that is thrown out: it folds more, burns in its cracks and is soon all smoke."""

from effect_kit.puff import Fire, Puff

CONTENT = "engine/content"
RECIPE = Puff(
    seed=8,
    cells=144,
    length_sec=1.9,
    start_radius=0.17,
    lumpiness=0.3,
    buoyancy=0.4,
    cooling_per_sec=0.8,
    stir_speed=0.6,
    stir_force=2.0,
    start_swells=(2.5, 20),
    start_falloff=-0.9,
    stir_swells=(4, 18),
    vorticity_boost=3.0,
    density_loss_per_sec=0.1,
    thin_smoke_loss_per_sec=0.1,
    extinction=280.0,
    opacity_extinction_share=0.65,
    scatter_forward=0.35,
    many_times_scattered=((0.34, 0.45, 1.0), (0.14, 0.13, 3.0)),
    viewer_light_tilt_deg=0.0,
    made_for_overlap=True,
    fills_frame=True,
    fire=Fire(
        burning_sec=1.5,
        lift=0.5,
        swelling_per_sec=2.2,
        swelling_sec=0.16,
        patchiness=0.45,
        hot_color=(1.0, 0.43, 0.075),
        contrast=2.7,
    ),
)

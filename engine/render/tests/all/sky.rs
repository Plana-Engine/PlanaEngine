use plana_core::math::{Vec3, WorldPosition};
use plana_render::scene::{BuiltinMesh, RenderScene};
use plana_render::settings::{AntiAliasingMode, EnvironmentSettings, SkyAtmosphereSettings};
use plana_render::sky_atmosphere::{light_through_atmosphere, radius_km_at};
use plana_render::{Picture, Renderer};

use crate::is_near;
use crate::pictures::{
    engine_assets, largest_difference, mean_difference, object, open_renderer, pixel,
};

fn light_at(elevation_deg: f32) -> Vec3 {
    let air = SkyAtmosphereSettings::default();
    let radius_km = radius_km_at(&air, 0.0);
    light_through_atmosphere(air.haze_scale, radius_km, elevation_deg.to_radians().sin())
}

#[test]
fn the_air_dims_and_reddens_the_light_of_a_low_sun() {
    // Integrated offline with 2000 steps.
    let references = [
        (90.0, Vec3::new(0.9048, 0.8674, 0.7668)),
        (10.0, Vec3::new(0.5818, 0.4586, 0.2289)),
        (2.0, Vec3::new(0.1997, 0.0840, 0.0068)),
    ];
    for (elevation_deg, expected) in references {
        let share = light_at(elevation_deg);
        for (value, expected) in share.to_array().into_iter().zip(expected.to_array()) {
            assert!(is_near(value, expected, 0.004), "sun at {elevation_deg}");
        }
    }
    assert_eq!(light_at(-2.0), Vec3::ZERO);
}

#[test]
fn the_disc_of_the_sun_sets_bit_by_bit() {
    let mut previous = light_at(0.5).x;
    for step in (-11..=9).rev() {
        let now = light_at(0.05 * step as f32).x;
        assert!(now <= previous && previous - now < 0.02);
        previous = now;
    }
}

#[test]
fn a_computed_sky_closes_only_when_its_clouds_do_and_any_other_bit_by_bit() {
    let mut sky = EnvironmentSettings {
        sun_intensity: 100.0,
        cloud_cover: 0.5,
        cloud_transmittance: 0.2,
        ..EnvironmentSettings::default()
    };
    assert_eq!(sky.sun_intensity_below_clouds(), 50.0);
    sky.sky_atmosphere = Some(SkyAtmosphereSettings::default());
    assert_eq!(sky.sun_intensity_below_clouds(), 100.0);
    assert_eq!(sky.daylight_below_clouds(), 1.0);
    sky.cloud_cover = 1.0;
    assert_eq!(sky.sun_intensity_below_clouds(), 0.0);
    assert!(is_near(sky.daylight_below_clouds(), 0.2, 1e-6));
}

const SIZE: (u32, u32) = (320, 180);

#[derive(Clone, Copy, Debug)]
enum SkyKind {
    Colors,
    Atmosphere,
}

/// The camera looks at the horizon below the sun, past a ball.
fn sky_with_sun(kind: SkyKind, sun_elevation_deg: f32) -> RenderScene {
    let mut scene = RenderScene::default();
    scene.camera.world_origin = WorldPosition::new(0.0, 2.0, 0.0);
    scene.camera.forward = Vec3::FORWARD;
    scene.post_process.anti_aliasing = AntiAliasingMode::None;
    scene.post_process.auto_exposure_enabled = false;
    let ball = object(1, BuiltinMesh::Sphere, WorldPosition::new(1.2, 1.0, -4.0));
    scene.objects = vec![ball];
    turn_sun(&mut scene, sun_elevation_deg);
    match kind {
        SkyKind::Colors => scene.environment.sun_intensity = 1.0,
        SkyKind::Atmosphere => {
            scene.environment.sky_atmosphere = Some(SkyAtmosphereSettings::default());
            // 128,000 lux through a camera set to EV 14.
            shine_above_the_air(&mut scene, 6.5);
        }
    }
    scene
}

fn shine_above_the_air(scene: &mut RenderScene, intensity: f32) {
    scene.environment.sun_intensity = intensity;
    scene.environment.sky_intensity = intensity;
}

fn turn_sun(scene: &mut RenderScene, elevation_deg: f32) {
    let (sin, cos) = elevation_deg.to_radians().sin_cos();
    scene.direction_to_sun = Vec3::new(0.0, sin, -cos);
}

fn draw(renderer: &mut Renderer, scene: &RenderScene, frames: u32) -> Picture {
    let assets = engine_assets();
    for _ in 0..frames {
        renderer.draw(scene, &assets, SIZE).unwrap();
    }
    renderer.read_picture().unwrap()
}

/// Each channel from 0 to 255.
fn color(picture: &Picture, (x, y): (u32, u32)) -> [i32; 4] {
    pixel(picture, x, y).map(i32::from)
}

const HIGH: (u32, u32) = (160, 2);
const NEAR_HORIZON: (u32, u32) = (80, 81);

#[test]
fn a_sky_with_air_is_blue_at_noon_red_at_sunset_and_black_at_night() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let mut scene = sky_with_sun(SkyKind::Atmosphere, 60.0);
    let noon = draw(&mut renderer, &scene, 1);
    let [red, green, blue, _] = color(&noon, HIGH);
    assert!(blue > red + 40 && blue > green + 15);
    assert!(color(&noon, NEAR_HORIZON)[0] > red + 20);

    let painted_blue = Vec3::new(0.5, 0.7, 1.0);
    let mut painted = scene.clone();
    let air = painted.environment.sky_atmosphere.as_mut().unwrap();
    air.colors.zenith_factor = painted_blue;
    air.colors.horizon_factor = painted_blue;
    let painted = color(&draw(&mut renderer, &painted, 20), HIGH);
    assert!(painted[0] < red - 10);
    assert!(painted[2] - painted[0] > blue - red);

    turn_sun(&mut scene, 1.0);
    shine_above_the_air(&mut scene, 52.0);
    let sunset = color(&draw(&mut renderer, &scene, 20), NEAR_HORIZON);
    assert!(sunset[0] > sunset[2] + 30, "{sunset:?}");

    turn_sun(&mut scene, -20.0);
    let night = color(&draw(&mut renderer, &scene, 20), HIGH);
    assert_eq!(night, [0, 0, 0, 255]);
}

#[test]
fn the_light_of_a_sky_follows_the_sun() {
    const NIGHT_DEG: f32 = -60.0;
    const NOON_DEG: f32 = 60.0;
    const START_DEG: f32 = 30.0;
    const END_DEG: f32 = 16.0;
    const MOVING_FRAMES: u32 = 28;
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    for kind in [SkyKind::Colors, SkyKind::Atmosphere] {
        // So far apart that the light of the sky is made anew in the same frame.
        let mut draw_after_jump = |from_deg: f32, to_deg: f32| {
            draw(&mut renderer, &sky_with_sun(kind, from_deg), 1);
            draw(&mut renderer, &sky_with_sun(kind, to_deg), 1)
        };
        let expected = draw_after_jump(NIGHT_DEG, END_DEG);
        let from_noon = draw_after_jump(NOON_DEG, END_DEG);
        let rest = largest_difference(&from_noon, &expected);
        assert!(rest <= 1, "{kind:?} after a jump differs by {rest} of 255");

        let before = draw_after_jump(NIGHT_DEG, START_DEG);
        for frame in 1..MOVING_FRAMES {
            let share = frame as f32 / MOVING_FRAMES as f32;
            let sun_deg = START_DEG + (END_DEG - START_DEG) * share;
            draw(&mut renderer, &sky_with_sun(kind, sun_deg), 1);
        }
        let scene = sky_with_sun(kind, END_DEG);
        let whole = mean_difference(&before, &expected);
        let behind = mean_difference(&draw(&mut renderer, &scene, 1), &expected);
        assert!(whole > 0.005, "{kind:?} changes by {whole}");
        assert!(
            behind < 0.5 * whole,
            "{kind:?} is behind by {behind} of {whole}"
        );
        let settled = draw(&mut renderer, &scene, 20);
        let rest = largest_difference(&settled, &expected);
        assert!(rest <= 1, "{kind:?} differs by {rest} of 255");
    }
}

use std::sync::Arc;

use plana_core::math::{Vec2, Vec3, WorldPosition};
use plana_render::scene::{
    BuiltinMesh, LocalLight, LocalLightShape, ObjectShape, Placement, RenderScene, SceneObject,
    SpotLight,
};
use plana_render::settings::{AntiAliasingMode, SkyAtmosphereSettings};
use plana_render::soft_ground::{GroundMark, GroundMarks, MarkShape};

use crate::post_process::assert_frames_look_like;

fn add_fog(scene: &mut RenderScene) {
    let fog = &mut scene.volumetrics;
    fog.enabled = true;
    fog.density_per_m = 0.05;
    fog.height_density_per_m = 0.3;
    fog.temporal_blend = 0.0;
    fog.albedo = Vec3::new(0.9, 0.95, 1.0);
    fog.ambient_radiance_nits = Vec3::new(0.1, 0.12, 0.15);
}

fn add_mountain(scene: &mut RenderScene) {
    let shape = ObjectShape::Builtin {
        mesh: BuiltinMesh::Box,
        checker: true,
    };
    let placement = Placement {
        position: WorldPosition::new(-2500.0, 0.0, -8000.0),
        scale: Vec3::new(3000.0, 1600.0, 1000.0),
        ..Placement::default()
    };
    scene.objects.push(SceneObject::new(9, shape, placement));
}

fn add_roof(scene: &mut RenderScene) {
    let shape = ObjectShape::Builtin {
        mesh: BuiltinMesh::Box,
        checker: false,
    };
    let placement = Placement {
        position: WorldPosition::new(-1.6, 1.7, -0.6),
        scale: Vec3::new(1.6, 0.1, 1.6),
        ..Placement::default()
    };
    scene.objects.push(SceneObject::new(9, shape, placement));
}

#[test]
fn rain_snow_and_sand_fall_beside_a_roof() {
    assert_frames_look_like([
        ("rain", 4, |scene, frame| {
            add_roof(scene);
            scene.elapsed_sec = 0.02 * frame as f32;
            let weather = &mut scene.weather;
            weather.rain_mm_per_hour = 30.0;
            weather.rain_travel_m = Vec3::new(0.01, -0.16, 0.0) * frame as f32;
            weather.rain_velocity_mps = Vec3::new(1.0, -8.0, 0.5);
            weather.ground_wetness = 0.8;
            weather.puddle_fill = 0.6;
        }),
        ("snow_and_sand", 12, |scene, frame| {
            add_roof(scene);
            scene.post_process.anti_aliasing = AntiAliasingMode::Taa;
            scene.elapsed_sec = 0.02 * frame as f32;
            let weather = &mut scene.weather;
            weather.snow_mm_per_hour = 5.0;
            weather.snow_travel_m = Vec3::new(0.01, -0.02, 0.0) * frame as f32;
            weather.dust_density_per_m = 0.02;
            weather.wind_velocity_mps = Vec3::new(9.0, 0.0, 1.0);
            weather.air_travel_m = Vec3::new(0.18, 0.0, 0.02) * frame as f32;
            weather.snow_cover = 0.5;
        }),
        ("lightning", 2, |scene, _| {
            scene.camera.forward = Vec3::NEG_Z;
            scene.camera.far_plane_m = 5000.0;
            let weather = &mut scene.weather;
            weather.lightning_illuminance = 0.8;
            weather.lightning_seed = 11;
        }),
    ]);
}

fn add_marks(scene: &mut RenderScene) {
    let mark = |shape, x: f64, z: f64, half_along_m| GroundMark {
        center: WorldPosition::new(x, 0.0, z),
        half_along_m,
        half_width_m: 0.1,
        snow_depth_m: 0.1,
        mud_depth_m: 0.06,
        fallen_snow_m: 0.0,
        shape,
    };
    let ahead = Vec2::new(0.0, -0.28);
    let marks = vec![
        mark(MarkShape::LeftFoot, -0.4, 1.2, ahead),
        mark(MarkShape::RightFoot, 0.0, 0.9, ahead),
        mark(MarkShape::Round, 0.9, 1.0, Vec2::new(0.3, 0.2)),
    ];
    scene.ground_marks = Arc::new(GroundMarks {
        made_count: marks.len() as u64,
        marks,
    });
}

#[test]
fn feet_and_bodies_leave_marks_in_snow_and_mud() {
    assert_frames_look_like([
        ("marks_in_snow", 4, |scene, _| {
            add_marks(scene);
            scene.weather.snow_cover = 1.0;
            scene.weather.snow_depth_m = 0.1;
        }),
        ("marks_under_new_snow", 4, |scene, _| {
            add_marks(scene);
            scene.weather.snow_cover = 1.0;
            scene.weather.snow_depth_m = 0.1;
            scene.weather.fallen_snow_m = 0.07;
        }),
        ("marks_in_mud", 4, |scene, _| {
            add_marks(scene);
            scene.weather.ground_wetness = 0.7;
            scene.weather.puddle_fill = 0.4;
        }),
    ]);
}

#[test]
fn fog_and_air_lie_before_the_scene() {
    assert_frames_look_like([
        ("fog", 4, |scene, _| add_fog(scene)),
        ("fog_smoothed", 16, |scene, frame| {
            add_fog(scene);
            scene.volumetrics.temporal_blend = 0.85;
            scene.camera.world_origin = WorldPosition::new(0.02 * f64::from(frame), 1.6, 3.6);
        }),
        ("weather_haze", 4, |scene, _| {
            add_fog(scene);
            scene.volumetrics.enabled = false;
            let weather = &mut scene.weather;
            weather.fog_density_per_m = 0.03;
            weather.dust_density_per_m = 0.03;
            weather.wind_velocity_mps = Vec3::new(7.0, 0.0, 2.0);
            weather.air_travel_m = Vec3::new(3.0, 0.0, 1.0);
        }),
    ]);
}

fn add_lamps_in_fog(scene: &mut RenderScene) {
    add_fog(scene);
    scene.volumetrics.spot_beams_enabled = true;
    scene.environment.sun_intensity = 0.0;
    scene.environment.sky_intensity = 0.1;
    let lamp = |(x, y, z), direction, color| LocalLight {
        direction,
        color,
        intensity: 12.0,
        ..LocalLight::new(
            LocalLightShape::Spot(SpotLight {
                inner_cone_radians: 0.3,
                outer_cone_radians: 0.5,
                ..Default::default()
            }),
            WorldPosition::new(x, y, z),
        )
    };
    let through_the_ball = LocalLight {
        cast_shadows: true,
        ..lamp(
            (-2.4, 1.6, 0.2),
            Vec3::new(1.0, -0.45, 0.0),
            Vec3::new(1.0, 0.6, 0.3),
        )
    };
    let from_above = lamp(
        (1.8, 2.6, 0.6),
        Vec3::new(-0.2, -1.0, -0.2),
        Vec3::new(0.4, 0.6, 1.0),
    );
    scene.local_lights = vec![through_the_ball, from_above];
}

#[test]
fn spot_lights_throw_beams_through_fog() {
    assert_frames_look_like([("fog_beams", 4, |scene, _| add_lamps_in_fog(scene))]);
}

#[test]
fn mountains_fade_into_the_air() {
    assert_frames_look_like([("air", 4, |scene, _| {
        scene.environment.sky_atmosphere = Some(SkyAtmosphereSettings::default());
        scene.camera.far_plane_m = 20_000.0;
        add_mountain(scene);
    })]);
}

#[test]
fn single_clouds_drift_in_a_sky_with_an_atmosphere() {
    assert_frames_look_like([("clouds", 4, |scene, _| {
        scene.environment.sky_atmosphere = Some(SkyAtmosphereSettings::default());
        scene.environment.cloud_cover = 0.4;
        scene.weather.cloud_travel_m = Vec3::new(700.0, 0.0, 300.0);
        scene.camera.forward = Vec3::new(0.0, 0.25, -1.0).normalize();
    })]);
}

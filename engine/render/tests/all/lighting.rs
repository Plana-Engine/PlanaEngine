use plana_core::math::{Vec2, Vec3, WorldPosition};
use plana_render::scene::{Decal, LocalLight, LocalLightShape, SpotLight};
use plana_render::settings::{AntiAliasingMode, ScreenReflectionQuality};

use crate::pictures::{
    assert_draws, assert_looks_like, assert_no_complaints, engine_assets, open_renderer,
    sunlit_shapes,
};

#[test]
fn near_things_hide_the_sky_and_the_sun() {
    let mut scene = sunlit_shapes();
    scene.post_process.ambient_occlusion.enabled = true;
    scene.environment.contact_shadow_length_m = 0.2;
    assert_draws(&scene, "occlusion_and_contact_shadows.png");
}

#[test]
fn local_lights_of_every_kind_light_the_shapes() {
    let mut scene = sunlit_shapes();
    scene.environment.sun_intensity = 0.0;
    scene.environment.sky_intensity = 0.1;
    let light = |shape, (x, y, z)| LocalLight::new(shape, WorldPosition::new(x, y, z));
    let rect = LocalLightShape::Rect {
        half_size_m: Vec2::new(0.8, 0.4),
        two_sided: false,
    };
    let spot = LocalLightShape::Spot(SpotLight {
        inner_cone_radians: 0.3,
        outer_cone_radians: 0.5,
        ..Default::default()
    });
    scene.local_lights = vec![
        LocalLight {
            direction: Vec3::new(0.2, -0.3, 1.0),
            color: Vec3::new(0.5, 1.0, 0.6),
            intensity: 4.0,
            cast_shadows: true,
            ..light(rect, (-0.6, 0.9, -1.8))
        },
        LocalLight {
            color: Vec3::new(1.0, 0.3, 0.8),
            intensity: 0.5,
            range_m: 2.0,
            source_area_m2: 0.02,
            ..light(LocalLightShape::Point, (0.9, 0.3, 0.9))
        },
        LocalLight {
            color: Vec3::new(1.0, 0.6, 0.3),
            intensity: 3.0,
            cast_shadows: true,
            ..light(LocalLightShape::Point, (-1.4, 1.2, 0.8))
        },
        LocalLight {
            direction: Vec3::new(-0.7, -0.65, -0.6),
            color: Vec3::new(0.4, 0.6, 1.0),
            intensity: 12.0,
            cast_shadows: true,
            ..light(spot, (2.6, 2.4, 1.4))
        },
    ];
    assert_draws(&scene, "local_lights.png");
}

#[test]
fn decals_paint_and_wet_the_ground_and_the_shapes() {
    let mut scene = sunlit_shapes();
    let paint = Decal {
        position: WorldPosition::new(-0.9, 0.0, 0.6),
        right: Vec3::new(0.8, 0.0, 0.6),
        up: Vec3::new(0.6, 0.0, -0.8),
        forward: -Vec3::UP,
        half_extents_m: Vec3::new(0.7, 0.4, 0.2),
        color: Vec3::new(0.1, 0.4, 0.9),
        opacity: 0.8,
        roughness: 0.2,
        roughness_blend: 1.0,
        sort_order: 1,
        ..Default::default()
    };
    let under = Decal {
        position: WorldPosition::new(-0.4, 0.0, 0.8),
        color: Vec3::new(0.9, 0.7, 0.1),
        opacity: 1.0,
        sort_order: 0,
        ..paint.clone()
    };
    let wet = Decal {
        position: WorldPosition::new(1.2, 0.5, 0.4),
        up: Vec3::FORWARD,
        forward: -Vec3::UP,
        half_extents_m: Vec3::new(0.9, 0.9, 0.8),
        opacity: 0.0,
        wetness_ratio: 1.0,
        ..Default::default()
    };
    scene.decals = vec![paint, under, wet];
    assert_draws(&scene, "decals.png");
}

#[test]
fn a_polished_ground_reflects_the_shapes() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let mut scene = sunlit_shapes();
    scene.post_process.anti_aliasing = AntiAliasingMode::Taa;
    scene.post_process.screen_reflections.quality = ScreenReflectionQuality::High;
    scene.post_process.screen_reflections.max_roughness = 1.0;
    scene.decals = vec![Decal {
        up: Vec3::FORWARD,
        forward: -Vec3::UP,
        half_extents_m: Vec3::new(5.0, 5.0, 0.1),
        color: Vec3::new(0.2, 0.2, 0.25),
        roughness: 0.1,
        roughness_blend: 1.0,
        ..Default::default()
    }];
    for _ in 0..16 {
        renderer.draw(&scene, &engine_assets(), (640, 360)).unwrap();
    }
    assert_looks_like(&renderer.read_picture().unwrap(), "screen_reflections.png");
    assert_no_complaints();
}

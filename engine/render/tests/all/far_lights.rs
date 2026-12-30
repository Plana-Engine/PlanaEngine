//! Lights of the parts of a level that are far away.

use plana_core::math::{Vec2, Vec3, WorldPosition};
use plana_render::Picture;
use plana_render::scene::{
    BuiltinMesh, LightGlow, LocalLight, LocalLightShape, RenderScene, SpotLight,
};

use crate::pictures::{
    assert_no_complaints, engine_assets, largest_difference, mean_difference, mean_luma, object,
    open_renderer, sunlit_shapes,
};

fn dark_shapes() -> RenderScene {
    let mut scene = sunlit_shapes();
    scene.environment.sun_intensity = 0.0;
    scene.environment.sky_intensity = 0.02;
    scene
}

fn draw(scenes: &[&RenderScene]) -> Option<Vec<Picture>> {
    let mut renderer = open_renderer()?;
    let pictures = scenes.iter().map(|scene| {
        for _ in 0..2 {
            renderer.draw(scene, &engine_assets(), (640, 360)).unwrap();
        }
        renderer.read_picture().unwrap()
    });
    let pictures = pictures.collect();
    drop(renderer);
    assert_no_complaints();
    Some(pictures)
}

#[test]
fn a_far_light_lights_surfaces_as_a_near_one_without_shadows_does() {
    let light = |shape, (x, y, z)| LocalLight::new(shape, WorldPosition::new(x, y, z));
    let spot = LocalLightShape::Spot(SpotLight {
        inner_cone_radians: 0.3,
        outer_cone_radians: 0.6,
        ..SpotLight::default()
    });
    let lights = vec![
        LocalLight {
            direction: Vec3::NEG_Y,
            intensity: 9.0,
            ..light(spot, (1.3, 2.5, 0.2))
        },
        LocalLight {
            color: Vec3::new(1.0, 0.6, 0.3),
            ..light(LocalLightShape::Point, (-1.4, 1.2, 0.8))
        },
    ];
    // Lights of each other kind stand in the same list.
    let mut dark = dark_shapes();
    let rect = LocalLightShape::Rect {
        half_size_m: Vec2::splat(0.3),
        two_sided: false,
    };
    dark.local_lights = vec![
        light(rect, (-0.6, 0.9, 1.5)),
        LocalLight {
            source_area_m2: 0.02,
            intensity: 0.4,
            cast_shadows: true,
            ..light(LocalLightShape::Point, (0.9, 0.3, 0.9))
        },
    ];
    let mut near = dark.clone();
    near.local_lights.extend(lights.iter().cloned());
    let mut far = dark.clone();
    far.far_lights = lights;

    let Some(pictures) = draw(&[&dark, &near, &far]) else {
        return;
    };
    let [dark, near, far] = &pictures[..] else {
        unreachable!()
    };
    assert!(mean_difference(dark, near) > 0.02, "setup");
    assert!(largest_difference(near, far) <= 1);
}

#[test]
fn a_far_lamp_is_seen_at_any_distance_unless_something_hides_it() {
    let lamp_at = |distance_m: f32| {
        let mut scene = dark_shapes();
        scene.camera.forward = Vec3::NEG_Z;
        scene.camera.far_plane_m = 8000.0;
        let camera = scene.camera.world_origin;
        scene.light_glows = vec![LightGlow {
            position: camera.translated(Vec3::NEG_Z * distance_m),
            // It arrives equally bright from everywhere.
            intensity: Vec3::splat(distance_m * distance_m * 8.0e-6),
            size_m: 0.3,
        }];
        scene
    };
    let mut hidden = lamp_at(300.0);
    let in_front = hidden.camera.world_origin.translated(Vec3::NEG_Z * 8.0);
    hidden.objects.push(object(4, BuiltinMesh::Box, in_front));
    let mut off = hidden.clone();
    off.light_glows.clear();
    let Some(pictures) = draw(&[&lamp_at(300.0), &lamp_at(3000.0), &hidden, &off]) else {
        return;
    };
    let middle = |picture: &Picture| mean_luma(picture, 317..323, 177..183);
    let beside = mean_luma(&pictures[0], 330..336, 177..183);
    let [near, distant] = [0, 1].map(|index| middle(&pictures[index]));
    assert!(near > beside + 0.04, "{near} {beside}");
    assert!((near - distant).abs() < 0.02, "{near} {distant}");
    assert_eq!(largest_difference(&pictures[2], &pictures[3]), 0);
}

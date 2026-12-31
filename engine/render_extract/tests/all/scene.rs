use plana_core::asset_path::{MaterialPath, MeshPath};
use plana_core::logging;
use plana_core::math::{Vec2, Vec3, Vec4, WorldPosition};
use plana_core::string_id::StringId;
use plana_render::scene::{
    BuiltinMesh, LocalLight, ObjectShape, Placement, RenderScene, SceneObject, ShadingOverride,
};
use plana_render_extract::{Clouds, Fog, FrameRequest, PostProcess, PostProcessVolume, Toon};
use plana_water::components::Sea;
use plana_world::components::{
    ChildOf, Environment, Exposure, LightFlicker, MaterialOverride, Mesh, ParticleEffect,
    ParticlePlayback, PointLight, RectLight, ShadingModelOverride, SpotLight, Transform,
    Visibility, VisibilityMode,
};
use plana_world::entity::EntityId;

use crate::is_near;
use crate::stage::{Stage, objects_of};

fn box_mesh() -> Mesh {
    Mesh {
        mesh_asset_path: Some(MeshPath::new("engine://primitives/box")),
        ..Mesh::default()
    }
}
fn visibility(mode: VisibilityMode) -> Visibility {
    Visibility { value: mode }
}
fn light_of(scene: &RenderScene, entity: EntityId) -> &LocalLight {
    let mut lights = scene.local_lights.iter();
    lights
        .find(|light| light.entity_id == entity.to_bits())
        .unwrap()
}

#[test]
fn a_mesh_is_drawn_with_its_material_override_and_a_hidden_parent_hides_it() {
    let (mut stage, _) = Stage::with_camera();
    let plain = Mesh {
        cast_shadows: false,
        ..box_mesh()
    };
    let plain = stage.spawn("Plain", [0.0; 3], plain);
    let tinted = stage.spawn("Tinted", [0.0; 3], box_mesh());
    let tint_color = Vec4::new(0.2, 0.4, 0.6, 1.0);
    stage.world.insert(
        tinted,
        MaterialOverride {
            tint_color,
            uv_scale: Vec2::new(4.0, 2.0),
            shading_model: ShadingModelOverride::Unlit,
            ..MaterialOverride::default()
        },
    );
    let parent = stage.spawn("Hidden", [0.0; 3], box_mesh());
    stage
        .world
        .insert(parent, visibility(VisibilityMode::Hidden));
    let child = stage.spawn("Child", [0.0; 3], box_mesh());
    let shown = stage.spawn("Shown", [0.0; 3], box_mesh());
    stage
        .world
        .insert(shown, visibility(VisibilityMode::Visible));
    for child in [child, shown] {
        let parent = stage.world.entities().make_ref(parent);
        stage.world.insert(
            child,
            ChildOf {
                parent: Some(parent),
            },
        );
    }
    stage.tick();

    let scene = stage.draw();
    let [plain] = objects_of(&scene, plain)[..] else {
        panic!("one box");
    };
    let shape = ObjectShape::Builtin {
        mesh: BuiltinMesh::Box,
        checker: false,
    };
    assert_eq!(plain.shape, shape);
    assert!(!plain.cast_shadows);
    assert_eq!(plain.tint_color, Vec4::splat(1.0));
    assert_eq!(plain.shading, ShadingOverride::FromMaterial);
    let tinted = objects_of(&scene, tinted)[0];
    assert!(tinted.cast_shadows);
    assert_eq!(tinted.tint_color, tint_color);
    assert_eq!(tinted.uv_scale, Vec2::new(4.0, 2.0));
    assert_eq!(tinted.shading, ShadingOverride::Unlit);
    let count = |entity| objects_of(&scene, entity).len();
    assert_eq!((count(parent), count(child), count(shown)), (0, 0, 1));
}

#[test]
fn a_mesh_and_a_material_that_change_after_a_picture_are_in_the_next_one() {
    let (mut stage, _) = Stage::with_camera();
    let first = stage.spawn("First", [0.0; 3], box_mesh());
    let material = |path| MaterialOverride {
        material_asset_path: Some(MaterialPath::new(path)),
        ..MaterialOverride::default()
    };
    let sphere = Mesh {
        mesh_asset_path: Some(MeshPath::new("engine://primitives/sphere")),
        ..Mesh::default()
    };
    let mut draw = |change: &dyn Fn(&mut Stage) -> EntityId| {
        let entity = change(&mut stage);
        stage.tick();
        let scene = stage.draw();
        let [object] = objects_of(&scene, entity)[..] else {
            panic!("one object");
        };
        let ObjectShape::Builtin { mesh, .. } = object.shape else {
            panic!("a built-in mesh");
        };
        (mesh, object.material)
    };
    let red = StringId::new("game://red.material.json");
    let blue = StringId::new("game://blue.material.json");
    assert_eq!(draw(&|_| first), (BuiltinMesh::Box, None));
    let shown = draw(&|stage| {
        stage
            .world
            .insert(first, material("game://red.material.json"));
        first
    });
    assert_eq!(shown, (BuiltinMesh::Box, Some(red)));
    let shown = draw(&|stage| {
        stage.world.insert(first, sphere.clone());
        stage
            .world
            .insert(first, material("game://blue.material.json"));
        first
    });
    assert_eq!(shown, (BuiltinMesh::Sphere, Some(blue)));
    let shown = draw(&|stage| {
        stage.world.despawn(first);
        let second = stage.spawn("Second", [0.0; 3], box_mesh());
        assert_eq!(second.index, first.index);
        second
    });
    assert_eq!(shown, (BuiltinMesh::Box, None));
}

#[test]
fn the_exposure_of_the_camera_scales_every_light_of_the_scene_and_the_fog() {
    let (mut stage, camera) = Stage::with_camera();
    let sky = stage.spawn("Sky", [0.0; 3], Environment::default());
    let mut fog = Fog::default();
    fog.fog.density_per_m = 0.01;
    fog.fog.ambient_radiance_nits = Vec3::splat(100.0);
    stage.world.insert(sky, fog);
    let lights = [
        stage.spawn("Point", [0.0; 3], PointLight::default()),
        stage.spawn("Spot", [0.0; 3], SpotLight::default()),
        stage.spawn("Rect", [0.0; 3], RectLight::default()),
    ];
    stage.tick();
    let mut draw_at = |ev100: f32| {
        stage.world.insert(camera, Exposure { ev100 });
        stage.draw()
    };
    let night = draw_at(5.0);
    let day = draw_at(14.0);
    let assert_scaled = |night: f32, day: f32| {
        assert!((night / day - 512.0).abs() < 0.01, "{night} {day}");
    };
    assert!(day.environment.sky_intensity > 0.0);
    assert_scaled(
        night.environment.sky_intensity,
        day.environment.sky_intensity,
    );
    for light in lights {
        let intensity = |scene| light_of(scene, light).intensity;
        assert_scaled(intensity(&night), intensity(&day));
    }
    let ambient = |scene: &RenderScene| scene.volumetrics.ambient_radiance_nits.x;
    assert_scaled(ambient(&night), ambient(&day));
}

#[test]
fn a_flicker_moves_what_is_drawn_and_not_the_values_of_the_light() {
    const SWING_RATIO: f32 = 0.4;
    const SWAY_M: f32 = 0.05;
    let (mut stage, _) = Stage::with_camera();
    let light = PointLight {
        intensity_lm: 500.0,
        ..PointLight::default()
    };
    let fire = stage.spawn("Fire", [0.0; 3], light);
    stage.tick();
    let steady = light_of(&stage.draw(), fire).intensity;

    let flicker = LightFlicker {
        brightness_swing_ratio: SWING_RATIO,
        speed_hz: 5.0,
        sway_m: SWAY_M,
    };
    stage.world.insert(fire, flicker);
    let (mut dimmest, mut brightest, mut farthest_m) = (steady, steady, 0.0_f64);
    for _ in 0..60 {
        stage.tick();
        let scene = stage.draw();
        let light = light_of(&scene, fire);
        dimmest = dimmest.min(light.intensity);
        brightest = brightest.max(light.intensity);
        farthest_m = farthest_m.max(light.position.distance_to(WorldPosition::default()));
        assert_eq!(light.intensity, light_of(&stage.draw(), fire).intensity);
    }
    assert!(dimmest < steady * 0.95 && dimmest >= steady * (1.0 - SWING_RATIO) * 0.999);
    assert!(brightest > steady * 1.05 && brightest <= steady * (1.0 + SWING_RATIO) * 1.001);
    assert!(farthest_m > 0.001 && farthest_m <= f64::from(SWAY_M) * 1.8);
    assert_eq!(stage.world.expect::<PointLight>(fire).intensity_lm, 500.0);
}

#[test]
fn volumes_blend_over_the_values_of_the_camera_in_the_order_of_their_priority() {
    let mut stage = Stage::new();
    let camera = stage.spawn_camera([0.0; 3]);
    stage.world.insert(camera, PostProcess::default());
    let saturation = |stage: &mut Stage| {
        stage.tick();
        stage.draw().post_process.color_grading.saturation
    };
    assert_eq!(saturation(&mut stage), 1.0);

    let mut spawn_volume = |saturation: f32, priority: i32| {
        let mut volume = PostProcessVolume {
            half_extents_m: Vec3::splat(5.0),
            priority,
            ..PostProcessVolume::default()
        };
        volume.color_grading.saturation = Some(saturation);
        stage.spawn("Volume", [0.0; 3], volume)
    };
    let high = spawn_volume(0.2, 1);
    let low = spawn_volume(0.6, 0);
    assert!(is_near(saturation(&mut stage), 0.2));
    let mut volume = stage.world.expect::<PostProcessVolume>(high).clone();
    volume.blend_weight = 0.5;
    stage.world.insert(high, volume);
    assert!(is_near(saturation(&mut stage), 0.4));

    stage.world.insert(high, visibility(VisibilityMode::Hidden));
    assert!(is_near(saturation(&mut stage), 0.6));
    let beside = plana_world::components::Transform::at(5.5, 0.0, 0.0);
    stage.world.insert(low, beside);
    assert!(is_near(saturation(&mut stage), 0.8));
    let look = stage.world.expect::<PostProcess>(camera);
    assert_eq!(look.color_grading.saturation, 1.0);
}

#[test]
fn a_second_sea_is_not_drawn_and_is_reported_once() {
    let (mut stage, _) = Stage::with_camera();
    let sea = Sea {
        material: Some(MaterialPath::new("engine://materials/checker")),
        ..Sea::default()
    };
    stage.spawn("NearSea", [0.0; 3], sea.clone());
    stage.spawn("FarSea", [5000.0, 0.0, 0.0], sea);
    let ((), logged) = logging::capture(|| {
        for _ in 0..3 {
            stage.tick();
            let scene = stage.draw();
            assert!(scene.sea.is_some());
            let mut shapes = scene.objects.iter().map(|object| object.shape);
            assert_eq!(shapes.next(), Some(ObjectShape::Sea));
            assert_eq!(shapes.next(), None);
        }
    });
    let reports = logged.iter().filter(|(_, text)| text.contains("one sea"));
    assert_eq!(reports.count(), 1);
}

#[test]
fn clouds_and_snow_reach_the_scene_and_the_clouds_drift_with_the_wind() {
    let (mut stage, _) = Stage::with_camera();
    let environment = Environment {
        snow_depth_m: 0.1,
        ..Environment::default()
    };
    let toward = environment.wind_direction();
    let sky = stage.spawn("Sky", [0.0; 3], environment);
    let closed = Clouds {
        cover_ratio: 1.0,
        ..Clouds::default()
    };
    stage.world.insert(sky, closed);
    stage.tick();
    let first = stage.draw();
    assert_eq!(first.environment.cloud_cover, 1.0);
    assert_eq!(first.environment.sun_intensity_below_clouds(), 0.0);
    assert_eq!(first.snow_depth_m, 0.1);
    stage.tick();
    let drifted = stage.draw().cloud_travel_m - first.cloud_travel_m;
    assert!(drifted.dot(toward) > 0.0, "{drifted}");

    stage.world.despawn(sky);
    stage.tick();
    let empty = stage.draw();
    assert_eq!(empty.environment.cloud_cover, 0.0);
    assert_eq!(empty.snow_depth_m, 0.0);
}

#[test]
fn a_scene_without_a_toon_component_has_the_default_look_of_the_renderer() {
    let (mut stage, _) = Stage::with_camera();
    stage.tick();
    assert_eq!(stage.draw().toon, Toon::default().to_settings());
}

#[test]
fn a_picture_gets_the_steps_of_the_water_since_the_one_before() {
    let (mut stage, _) = Stage::with_camera();
    let ticks_of = |scene: &RenderScene| -> Vec<u64> {
        scene.water_steps.iter().map(|step| step.tick).collect()
    };
    stage.tick();
    assert_eq!(ticks_of(&stage.draw()), [1]);
    for _ in 0..40 {
        stage.tick();
    }
    let since_then: Vec<u64> = (2..=41).collect();
    let beside_the_game = FrameRequest::default();
    assert_eq!(ticks_of(&stage.draw_with(1.0, beside_the_game)), since_then);
    assert_eq!(ticks_of(&stage.draw()), since_then);
    assert_eq!(stage.draw().water_steps, []);
}

#[test]
fn an_effect_that_is_over_leaves_the_entity_that_was_not_made_for_it() {
    // An effect without a file is over at once.
    let (mut stage, _camera) = Stage::with_camera();
    let [chest, puff] =
        [ParticlePlayback::Once, ParticlePlayback::OnceThenDespawn].map(|playback| {
            let effect = ParticleEffect {
                playback,
                ..ParticleEffect::default()
            };
            stage.spawn("Effect", [0.0; 3], effect)
        });
    stage.tick();
    stage.draw();
    stage.tick();
    assert!(stage.world.get::<Transform>(chest).is_some());
    assert!(stage.world.get::<ParticleEffect>(chest).is_none());
    assert!(stage.world.get::<Transform>(puff).is_none());
}

#[test]
fn a_mesh_that_the_world_or_the_far_view_still_shows_stays_on_the_gpu() {
    let (mut stage, _) = Stage::with_camera();
    let mesh = Mesh {
        mesh_asset_path: Some(MeshPath::new("game://near.glb")),
        ..Mesh::default()
    };
    stage.spawn("Near", [0.0; 3], mesh);
    stage.tick();
    let meshes = ["near", "far", "coming", "passed"];
    let meshes = meshes.map(|name| StringId::new(&format!("game://{name}.glb")));
    let [_, far, coming, passed] = meshes;
    let shape = ObjectShape::Cooked(far);
    let request = FrameRequest {
        more_objects: vec![SceneObject::new(1, shape, Placement::default())],
        coming_meshes: vec![coming],
        gone_meshes: meshes.to_vec(),
        ..FrameRequest::default()
    };
    assert_eq!(stage.draw_with(1.0, request).gone_meshes, [passed]);
}

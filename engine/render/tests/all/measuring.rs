//! Scenes that are drawn with and without some of their things, to compare the times.

use plana_asset::format::MaterialRecord;
use plana_core::math::{Vec3, WorldPosition};
use plana_render::scene::{
    BuiltinMesh, LeftOut, LocalLight, LocalLightShape, ObjectShape, ReflectionProbe, RenderScene,
};

use crate::particles::emitter;
use crate::pictures::{
    MadeMaterial, assert_no_complaints, engine_assets, open_renderer, sunlit_shapes,
};

const SIZE: (u32, u32) = (64, 36);

fn leaving_out(mut scene: RenderScene, left_out: LeftOut) -> RenderScene {
    scene.left_out = Some(left_out);
    scene
}

#[test]
fn a_measured_frame_has_the_times_of_its_own_passes() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    let time = renderer.measure(&sunlit_shapes(), &assets, SIZE).unwrap();
    assert!(time.cpu_ms > 0.0 && time.gpu.frame_ms > 0.0, "{time:?}");
    assert!(time.gpu.passes.iter().any(|pass| pass.pass == "surfaces"));
    assert_no_complaints();
}

#[test]
fn particles_that_are_left_out_are_still_alive_afterwards() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    let mut sparks = emitter(71, WorldPosition::new(0.0, 1.0, 0.0));
    sparks.lifetime_sec = [100.0, 100.0].into();
    let mut scene = sunlit_shapes();
    crate::particles::emit(&mut scene, 1, vec![(sparks.clone(), 30)]);
    renderer.measure(&scene, &assets, SIZE).unwrap();
    let mut without = scene.clone();
    without.particle_emitters.clear();
    let left_out = LeftOut {
        emitters: vec![sparks],
        ..LeftOut::default()
    };
    let without = leaving_out(without, left_out);
    for _ in 0..3 {
        renderer.measure(&without, &assets, SIZE).unwrap();
    }
    for _ in 0..4 {
        renderer.measure(&scene, &assets, SIZE).unwrap();
        renderer.read_picture().unwrap();
    }
    let counts = renderer.live_particle_counts().unwrap();
    assert_eq!(counts.get(&71), Some(&30));
    assert_no_complaints();
}

#[test]
fn a_material_that_is_left_out_looks_plain_and_comes_back() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    let mut picture_of = |scene: &RenderScene| {
        renderer.measure(scene, &assets, SIZE).unwrap();
        let paths: Vec<_> = renderer.drawn_materials().map(str::to_owned).collect();
        (renderer.read_picture().unwrap().rgba8, paths)
    };
    let mut scene = sunlit_shapes();
    for object in &mut scene.objects {
        object.shape = ObjectShape::Builtin {
            mesh: BuiltinMesh::Box,
            checker: false,
        };
    }
    let (plain, paths) = picture_of(&scene);
    assert!(paths.is_empty(), "{paths:?}");

    let glowing = MaterialRecord {
        emissive_nits: [5000.0; 3],
        ..MaterialRecord::default()
    };
    let glowing = MadeMaterial::new(&assets, glowing);
    glowing.cover(&mut scene);
    let (seen, paths) = picture_of(&scene);
    assert_ne!(seen, plain);
    assert_eq!(paths.len(), 1);
    let left_out = LeftOut {
        materials: paths.into_iter().collect(),
        ..LeftOut::default()
    };
    assert_eq!(picture_of(&leaving_out(scene.clone(), left_out)).0, plain);
    assert_eq!(picture_of(&scene).0, seen);
    assert_no_complaints();
}

#[test]
fn leaving_out_a_light_does_not_capture_reflections_again() {
    let Some(mut renderer) = open_renderer() else {
        return;
    };
    let assets = engine_assets();
    let mut lit = sunlit_shapes();
    lit.reflection_probes = vec![ReflectionProbe {
        entity_id: 1,
        position: WorldPosition::new(0.0, 1.0, 0.0),
        half_extents_m: Vec3::splat(4.0),
        blend_distance_m: 0.5,
        recapture_serial: 0,
    }];
    lit.local_lights = vec![LocalLight {
        color: Vec3::ONE,
        intensity: 100.0,
        range_m: 8.0,
        ..LocalLight::new(LocalLightShape::Point, WorldPosition::new(0.0, 2.0, 1.0))
    }];
    let mut dark = lit.clone();
    dark.local_lights.clear();
    let mut captures_after = |scene: &RenderScene| {
        for _ in 0..12 {
            renderer.measure(scene, &assets, SIZE).unwrap();
        }
        renderer.inspect()["reflection_probes"]["captures"].as_u64()
    };
    let first = captures_after(&lit);
    assert_ne!(first, Some(0));
    let measured = leaving_out(dark.clone(), LeftOut::default());
    assert_eq!(captures_after(&measured), first);
    assert!(
        captures_after(&dark) > first,
        "it notices the light otherwise"
    );
    assert_no_complaints();
}

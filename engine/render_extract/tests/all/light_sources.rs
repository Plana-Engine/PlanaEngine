use plana_asset::format::MeshEmission;
use plana_asset::mesh::Mesh as MeshAsset;
use plana_core::asset_path::MeshPath;
use plana_core::logging;
use plana_core::math::Vec3;
use plana_world::components::{Mesh, PointLight, Transform, Visibility, VisibilityMode};
use plana_world::entity::EntityId;

use crate::stage::{Stage, objects_of};

const GLOWING: &str = "engine://test/glowing";
const DARK: &str = "engine://test/dark";

fn spawn_mesh(stage: &mut Stage, path: &'static str) -> EntityId {
    let mesh = Mesh {
        mesh_asset_path: Some(MeshPath::new(path)),
        ..Mesh::default()
    };
    stage.spawn("Source", [0.0; 3], mesh)
}

#[test]
fn a_light_says_once_why_it_does_not_shine_from_a_mesh() {
    let (mut stage, camera) = Stage::with_camera();
    let glowing = MeshAsset {
        emission: Some(MeshEmission {
            nits_m2: [2.0; 3],
            area_m2: 1.0,
        }),
        ..MeshAsset::default()
    };
    let _meshes = [
        stage.assets.add_made(GLOWING, glowing),
        stage.assets.add_made(DARK, MeshAsset::default()),
    ];
    let square = spawn_mesh(&mut stage, GLOWING);
    let dark = spawn_mesh(&mut stage, DARK);
    let stretched = spawn_mesh(&mut stage, GLOWING);
    let place = Transform {
        scale: Vec3::new(1.0, 2.0, 1.0),
        ..Transform::default()
    };
    stage.world.insert(stretched, place);
    for (name, source) in [
        ("First", square),
        ("Second", square),
        ("Of stretched", stretched),
        ("Of dark", dark),
        ("Of camera", camera),
    ] {
        let light = PointLight {
            source_mesh: Some(stage.world.entities().make_ref(source)),
            ..PointLight::default()
        };
        stage.spawn(name, [0.0; 3], light);
    }
    stage.tick();
    let ((), lines) = logging::capture(|| {
        for _ in 0..2 {
            stage.draw();
        }
    });
    let count = |light: &str, reason: &str| {
        let is_it = |line: &str| line.contains(light) && line.contains(reason);
        lines.iter().filter(|(_, line)| is_it(line)).count()
    };
    assert_eq!(count("", "ignores its source_mesh"), 4);
    assert_eq!(count("", "another light already has this source"), 1);
    assert_eq!(
        count("Of stretched", "scaled differently along its axes"),
        1
    );
    assert_eq!(count("Of dark", "does not glow"), 1);
    assert_eq!(count("Of camera", "has no Mesh"), 1);
}

#[test]
fn a_lamp_that_is_off_has_a_dark_bulb() {
    let (mut stage, _camera) = Stage::with_camera();
    let glowing = MeshAsset {
        emission: Some(MeshEmission {
            nits_m2: [2.0; 3],
            area_m2: 1.0,
        }),
        ..MeshAsset::default()
    };
    let _mesh = stage.assets.add_made(GLOWING, glowing);
    let bulb = Mesh {
        mesh_asset_path: Some(MeshPath::new(GLOWING)),
        ..Mesh::default()
    };
    let bulb = stage.spawn("Bulb", [0.0; 3], bulb);
    let light = PointLight {
        source_mesh: Some(stage.world.entities().make_ref(bulb)),
        intensity_lm: 100.0,
        ..PointLight::default()
    };
    let light = stage.spawn("Light", [0.0; 3], light);
    let glow = |stage: &mut Stage| {
        stage.tick();
        let scene = stage.draw();
        let objects = objects_of(&scene, bulb);
        assert_eq!(objects.len(), 1);
        objects[0].emission_scale
    };

    let lit = glow(&mut stage);
    assert!(lit.x > 0.0 && lit != Vec3::splat(1.0), "setup: {lit}");

    stage
        .world
        .get_mut::<PointLight>(light)
        .unwrap()
        .intensity_lm = 0.001;
    let dim = glow(&mut stage);
    assert!(dim.x < lit.x * 1.0e-3, "setup: {dim}");

    stage
        .world
        .get_mut::<PointLight>(light)
        .unwrap()
        .intensity_lm = 0.0;
    assert_eq!(glow(&mut stage), Vec3::ZERO, "0 lumens");

    stage
        .world
        .get_mut::<PointLight>(light)
        .unwrap()
        .intensity_lm = 100.0;
    let hidden = Visibility {
        value: VisibilityMode::Hidden,
    };
    stage.world.insert(light, hidden);
    assert_eq!(glow(&mut stage), Vec3::ZERO, "a hidden light");
}

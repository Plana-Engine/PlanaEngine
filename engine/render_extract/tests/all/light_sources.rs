use plana_asset::format::MeshEmission;
use plana_asset::mesh::Mesh as MeshAsset;
use plana_core::asset_path::MeshPath;
use plana_core::logging;
use plana_core::math::Vec3;
use plana_world::components::{Mesh, PointLight, Transform};
use plana_world::entity::EntityId;

use crate::stage::Stage;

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

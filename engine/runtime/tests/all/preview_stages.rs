//! What stands around a prefab that is opened by itself.

use std::path::Path;

use plana_core::angle::Degrees;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::DVec3;
use plana_platform::files::Files;
use plana_runtime::entity_bounds::{Bounds, frame_bounds};
use plana_world::components::{DirectionalLight, GlobalTransform};
use plana_world::world_systems::choose_active_camera;

use crate::arena::{ARENA, Disk, Play, at, entity, file, uuid, write};

const BOX: &str = "game://prefabs/box.prefab.json";
const BOX_ROOT: u8 = 40;
const LID: u8 = 41;

/// Copies the prefabs that the stages are made of.
pub fn add_stage_prefabs(disk: &Disk) {
    let stages = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../content/editor/prefabs");
    let copies = disk.folder.path().join("engine/editor/prefabs");
    for folder in ["preview_stage", "prefab_thumbnail", "particle_preview"] {
        std::fs::create_dir_all(copies.join(folder)).unwrap();
        for file in std::fs::read_dir(stages.join(folder)).unwrap() {
            let file = file.unwrap();
            std::fs::copy(file.path(), copies.join(folder).join(file.file_name())).unwrap();
        }
    }
}

fn start() -> Play {
    let disk = Disk::new();
    add_stage_prefabs(&disk);
    let mesh = json_object! { "MeshAssetPath": "engine://primitives/box" };
    let root = json_object! { "Transform": Json::object(), "Mesh": mesh };
    let mut lid = json_object! { "Transform": at(0.0) };
    lid.set(
        "ChildOf",
        json_object! { "Parent": uuid(BOX_ROOT).to_string() },
    );
    let parts = vec![entity(BOX_ROOT, "Box", root), entity(LID, "Lid", lid)];
    write(&disk.game(), "prefabs/box.prefab.json", &file(5, parts));
    let mut play = Play::on(disk, |_| {});
    play.load_scene(BOX).unwrap();
    play
}

#[test]
fn a_prefab_is_opened_on_a_stage_that_a_save_leaves_out() {
    let mut play = start();
    assert_eq!(play.find_open_prefab_root(), play.entity(BOX_ROOT));
    let camera = choose_active_camera(&play.world).entity.unwrap();
    assert!(play.world.is_spawned_at_runtime(camera));
    assert!(!play.world.query::<&DirectionalLight>().is_empty());
    let floor = play.world.find_by_name("PreviewFloor").unwrap();
    let floor = play.world.expect::<GlobalTransform>(floor).position;
    assert!((floor.y + 0.5).abs() < 1e-6);

    play.edit_x(LID, 1.5);
    play.save_scene(BOX).unwrap();
    let saved = play.files().read_json(BOX).unwrap();
    assert_eq!(saved.get("Entities").elements().len(), 2);
    assert!(play.scene_edits().is_empty());
}

#[test]
fn stopping_sets_the_stage_again_and_the_next_scene_has_none() {
    let mut play = start();
    play.edit_x(LID, 1.5);
    play.frames(5);
    play.stop_play().unwrap();
    assert_eq!(play.x_of(LID), 1.5);
    assert_eq!(play.count_named("PreviewFloor"), 1);
    assert_eq!(play.find_open_prefab_root(), play.entity(BOX_ROOT));

    play.load_scene(ARENA).unwrap();
    assert_eq!(play.count_named("PreviewFloor"), 0);
    assert_eq!(play.find_open_prefab_root(), None);
}

#[test]
fn a_camera_backs_off_until_the_whole_box_is_in_view() {
    let subject = Bounds {
        min: DVec3::new(-1.0, 0.0, -1.0),
        max: DVec3::new(1.0, 2.0, 1.0),
    };
    let view = frame_bounds(&subject, DVec3::new(0.0, 0.0, -1.0), Degrees(60.0));
    assert!((view.position.y - 1.0).abs() < 1e-6);
    assert!((view.position.z + subject.radius_m() / 0.5 * 1.05).abs() < 1e-6);
    assert!((view.forward().z - 1.0).abs() < 1e-6);
}

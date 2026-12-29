use std::sync::Arc;

use plana_anim::components::{LeaderPose, SkinnedMesh};
use plana_anim::runtime::{MorphWeight, SkinnedMeshRuntime};
use plana_asset::humanoid::{Avatar, BoneId, BoneMapping};
use plana_core::asset_path::MeshPath;
use plana_core::logging;
use plana_core::math::{Mat4, Vec3};
use plana_render::scene::Poses;
use plana_render_extract::{FrameRequest, HistoryUse, Toon};
use plana_world::components::{ANIMATION_WRITE, Mesh, Transform};
use plana_world::entity::EntityId;

use crate::is_near;
use crate::stage::{MANIFEST, SKINNED_MODEL, Stage, objects_of};

fn spawn_character(stage: &mut Stage, name: &str) -> EntityId {
    let mesh = Mesh {
        mesh_asset_path: Some(MeshPath::new(SKINNED_MODEL)),
        ..Mesh::default()
    };
    let entity = stage.spawn(name, [0.0; 3], mesh);
    stage.world.insert(entity, SkinnedMesh::default());
    entity
}

fn pose_at(stage: &mut Stage, character: EntityId, x: f32) {
    stage.set_pose(character, None, &[Vec3::ZERO, Vec3::new(x, 1.5, 0.0)]);
}

fn draw_at(stage: &mut Stage, alpha: f64) -> Poses {
    let request = FrameRequest {
        history: HistoryUse::Record,
        ..FrameRequest::default()
    };
    stage.draw_with(alpha, request).poses.unwrap()
}

#[test]
fn bones_are_copied_once_a_tick_and_blend_from_the_tick_before() {
    let (mut stage, _) = Stage::with_camera();
    let character = spawn_character(&mut stage, "Hero");
    stage.tick();
    pose_at(&mut stage, character, 1.0);
    stage.tick();
    pose_at(&mut stage, character, 2.0);
    let first = draw_at(&mut stage, 0.25);
    let bone_x = |poses: &Poses| {
        let at = |list: &plana_render::scene::BonePaletteList| list.matrices[1].w_axis.x;
        (at(&poses.from), at(&poses.to))
    };
    assert_eq!(bone_x(&first), (1.0, 2.0));
    assert_eq!(first.alpha, 0.25);

    let between = draw_at(&mut stage, 0.75);
    assert!(Arc::ptr_eq(&between.from, &first.from));
    assert!(Arc::ptr_eq(&between.to, &first.to));

    stage.tick();
    pose_at(&mut stage, character, 3.0);
    let next = draw_at(&mut stage, 0.25);
    assert!(Arc::ptr_eq(&next.from, &first.to));
    assert_eq!(bone_x(&next), (2.0, 3.0));

    let latest = draw_at(&mut stage, 1.0);
    assert!(Arc::ptr_eq(&latest.from, &latest.to));
    assert_eq!(bone_x(&latest), (3.0, 3.0));
}

#[test]
fn a_part_shows_the_pose_of_its_leader_where_that_stands() {
    let (mut stage, _) = Stage::with_camera();
    let leader = spawn_character(&mut stage, "Hero");
    stage.world.insert(leader, Transform::at(3.0, 0.0, 0.0));
    let coat = spawn_character(&mut stage, "Coat");
    let follows = LeaderPose {
        leader: stage.world.entities().make_ref(leader),
    };
    stage.world.insert(coat, follows);
    stage.tick();
    pose_at(&mut stage, leader, 1.0);
    let of_coat = SkinnedMeshRuntime {
        shows_leader_pose: true,
        ..SkinnedMeshRuntime::default()
    };
    stage.world.insert_with(&ANIMATION_WRITE, coat, of_coat);
    let scene = stage.draw();
    let (body, coat) = (objects_of(&scene, leader)[0], objects_of(&scene, coat)[0]);
    assert_eq!(scene.poses.as_ref().unwrap().to.slices.len(), 1);
    assert_eq!(coat.bones.unwrap(), body.bones.unwrap());
    assert_eq!(coat.placement, body.placement);
    assert_eq!(coat.character_id, Some(leader.to_bits()));
}

#[test]
fn a_face_grows_and_rises_with_its_character() {
    let (mut stage, _) = Stage::with_camera();
    let character = spawn_character(&mut stage, "Hero");
    let mut avatar = Avatar::default();
    avatar.bones[BoneId::Head as usize] = BoneMapping {
        joint_index: Some(1),
        ..BoneMapping::default()
    };
    let head = Vec3::new(0.0, 1.5, 0.0);
    let scaled = Transform {
        scale: Vec3::splat(1.5),
        ..Transform::default()
    };
    stage.world.insert(character, scaled);
    stage.tick();
    stage.set_pose(character, Some(avatar), &[Vec3::ZERO, head]);
    let scene = stage.draw();
    let face = objects_of(&scene, character)[0].face.unwrap();
    let toon = Toon::default().face;
    assert!(is_near(face.radius_m, toon.radius_m * 1.5));
    let height_m = (1.5 + toon.center_height_m) * 1.5;
    assert!(is_near(face.center.y as f32, height_m));
    assert!((face.forward - Vec3::NEG_Z).length() < 1e-5);
    assert!((face.right - Vec3::X).length() < 1e-5);
}

#[test]
fn a_skinned_model_without_a_skinned_mesh_is_not_drawn_and_names_the_fix_once() {
    let (mut stage, _) = Stage::with_camera();
    stage.assets.load_manifest(MANIFEST).unwrap();
    let character = spawn_character(&mut stage, "RigidHero");
    stage.world.remove::<SkinnedMesh>(character);
    stage.tick();
    let ((), logged) = logging::capture(|| {
        for _ in 0..2 {
            assert_eq!(objects_of(&stage.draw(), character).len(), 0);
        }
    });
    let mut reports = logged
        .iter()
        .filter(|(_, text)| text.contains("SkinnedMesh"));
    assert!(reports.next().unwrap().1.contains("RigidHero"));
    assert!(reports.next().is_none());

    stage.world.insert(character, SkinnedMesh::default());
    pose_at(&mut stage, character, 1.0);
    let scene = stage.draw();
    let parts = objects_of(&scene, character);
    assert_eq!(parts.len(), 3);
    assert!(parts.iter().all(|part| part.bones.is_some()));
}

#[test]
fn a_morph_that_ends_is_drawn_once_more_so_that_its_vertices_move_back() {
    let (mut stage, _) = Stage::with_camera();
    let character = spawn_character(&mut stage, "Hero");
    let mut draw_blink = |weight: Option<f32>| {
        stage.tick();
        let blink = weight.map(|weight| MorphWeight {
            mesh_path: String::new(),
            name: "blink".to_owned(),
            index: None,
            weight,
        });
        let mut pose = SkinnedMeshRuntime {
            morph_weights: blink.into_iter().collect(),
            ..SkinnedMeshRuntime::default()
        };
        *pose.skinning_matrices.edit() = vec![Mat4::IDENTITY; 2];
        stage.world.insert_with(&ANIMATION_WRITE, character, pose);
        let request = FrameRequest {
            history: HistoryUse::Record,
            ..FrameRequest::default()
        };
        let scene = stage.draw_with(1.0, request);
        let channels = scene.morph_channels.iter();
        let weights = channels.map(|morph| (morph.previous_weight, morph.weight));
        weights.collect::<Vec<_>>()
    };
    // The first frame has no frame before it, so nothing moves.
    assert_eq!(draw_blink(Some(0.25)), [(0.25, 0.25)]);
    assert_eq!(draw_blink(Some(0.75)), [(0.25, 0.75)]);
    assert_eq!(draw_blink(None), [(0.75, 0.0)]);
    assert_eq!(draw_blink(None), []);
    assert_eq!(draw_blink(Some(0.5)), [(0.0, 0.5)]);
}

#[test]
fn a_part_that_no_joint_moves_stands_where_its_node_is() {
    let (mut stage, _) = Stage::with_camera();
    stage.assets.load_manifest(MANIFEST).unwrap();
    let character = spawn_character(&mut stage, "Hero");
    stage.tick();
    pose_at(&mut stage, character, 1.0);
    let scene = stage.draw();
    let heights: Vec<f32> = objects_of(&scene, character)
        .iter()
        .map(|part| part.mesh_to_model.unwrap().w_axis.y)
        .collect();
    assert_eq!(heights, [0.0, 0.0, 9.0]);
}

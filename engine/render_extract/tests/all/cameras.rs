use plana_anim::components::SkinnedMesh;
use plana_asset::format::MeshHeader;
use plana_asset::humanoid::{Avatar, BoneId, BoneMapping};
use plana_asset::mesh::Mesh as MeshAsset;
use plana_core::asset_path::MeshPath;
use plana_core::math::{Quat, Vec3, Vec4, WorldPosition};
use plana_render::camera::Projection as RenderProjection;
use plana_render::scene::RenderScene;
use plana_render_extract::PostProcess;
use plana_render_extract::Toon;
use plana_world::components::{
    Camera, DepthOfField, DepthOfFieldRuntime, Mesh, Projection, ProjectionKind, Transform,
};
use plana_world::debug_draw::{DebugDraw, DebugDrawParams, DebugMesh};
use plana_world::entity::EntityId;

use crate::is_near;
use crate::stage::{Stage, objects_of};

fn focus_m(scene: &RenderScene) -> f32 {
    assert!(scene.post_process.depth_of_field.enabled);
    scene.post_process.depth_of_field.focus_distance_m
}

fn move_to(stage: &mut Stage, entity: EntityId, z: f64) {
    stage.world.insert(entity, Transform::at(0.0, 1.0, z));
    stage.tick();
}

#[test]
fn a_lens_follows_the_face_of_its_target() {
    let (mut stage, camera) = Stage::with_camera();
    let hero = stage.spawn("Hero", [0.0; 3], Mesh::default());
    stage.world.insert(hero, SkinnedMesh::default());
    let mut avatar = Avatar::default();
    avatar.bones[BoneId::Head as usize] = BoneMapping {
        joint_index: Some(1),
        ..BoneMapping::default()
    };
    let lens = DepthOfField {
        focus_target: Some(stage.world.entities().make_ref(hero)),
        aperture_f_stop: 4.0,
        sensor_height_mm: 36.0,
        ..DepthOfField::default()
    };
    stage.world.insert(camera, lens.clone());
    stage.tick();
    // The head stands half a meter in front of the feet; without a pose the feet count.
    assert!(is_near(focus_m(&stage.draw()), 6.0));
    let head = Vec3::new(0.0, 1.5, 0.5);
    stage.set_pose(hero, Some(avatar), &[Vec3::ZERO, head]);
    let scene = stage.draw();
    assert!(is_near(focus_m(&scene), 5.5));
    assert_eq!(scene.post_process.depth_of_field.aperture_f_stop, 4.0);
    assert_eq!(scene.post_process.depth_of_field.sensor_height_mm, 36.0);
    let kept = stage.world.expect::<DepthOfFieldRuntime>(camera);
    assert!(is_near(kept.focus_distance_m, 5.5));

    move_to(&mut stage, camera, 7.0);
    assert!(is_near(focus_m(&stage.draw()), 6.5));

    let smooth = DepthOfField {
        focus_smoothing_per_sec: 8.0,
        ..lens
    };
    stage.world.insert(camera, smooth);
    move_to(&mut stage, camera, 8.0);
    let pulled_m = focus_m(&stage.draw());
    assert!(pulled_m > 6.51 && pulled_m < 7.4, "{pulled_m}");
    for _ in 0..120 {
        stage.draw();
    }
    assert!((focus_m(&stage.draw()) - 7.5).abs() < 0.03);

    let without_target = DepthOfField {
        focus_target: None,
        focus_distance_m: 1.25,
        ..lens
    };
    stage.world.insert(camera, without_target);
    assert!(is_near(focus_m(&stage.draw()), 1.25));
}

const PREVIEW_RADIUS_M: f32 = 0.5;

/// With a mesh for the cameras that the Editor shows.
fn editor_stage() -> (Stage, EntityId, impl Sized) {
    let (mut stage, camera) = Stage::with_camera();
    let mesh = MeshAsset {
        header: MeshHeader {
            bounding_sphere: [0.0, 0.0, 0.0, PREVIEW_RADIUS_M],
            ..MeshHeader::default()
        },
        ..MeshAsset::default()
    };
    let path = "engine://editor/models/editor_camera/editor_camera.gltf";
    let kept = stage.assets.add_made(path, mesh);
    stage.world.set_resource(DebugDrawParams {
        cameras: true,
        ..DebugDrawParams::default()
    });
    (stage, camera, kept)
}

fn look_from(stage: &mut Stage, z: f64) {
    let viewer = &mut stage.extractor().viewer_camera;
    viewer.enabled = true;
    viewer.pose = Some(Transform::at(0.0, 1.0, z));
}

#[test]
fn the_cameras_of_the_scene_are_shown_to_the_viewer_camera_only() {
    let (mut stage, camera, _kept) = editor_stage();
    stage.tick();
    let count = |stage: &mut Stage| objects_of(&stage.draw(), camera).len();
    assert_eq!(count(&mut stage), 0);
    // It starts at the camera of the game, so inside its mesh.
    stage.extractor().viewer_camera.enabled = true;
    assert_eq!(count(&mut stage), 0);
    look_from(&mut stage, 12.0);
    let scene = stage.draw();
    let [preview] = objects_of(&scene, camera)[..] else {
        panic!("one preview");
    };
    assert!(!preview.cast_shadows);
    assert_eq!(
        preview.placement.position,
        WorldPosition::new(0.0, 1.0, 6.0)
    );

    let mesh = Mesh {
        mesh_asset_path: Some(MeshPath::new("engine://primitives/box")),
        ..Mesh::default()
    };
    stage.world.insert(camera, mesh);
    assert_eq!(count(&mut stage), 1);
    let hides = DebugDrawParams::default();
    stage.world.set_resource(hides);
    stage.world.remove::<Mesh>(camera);
    assert_eq!(count(&mut stage), 0);
}

#[test]
fn a_debug_mesh_is_an_object_of_the_entity_that_it_marks() {
    let (mut stage, camera) = Stage::with_camera();
    stage.tick();
    let mark = DebugMesh {
        model: "engine://editor/models/arrow/arrow.gltf",
        entity: camera,
        position: WorldPosition::new(1.0, 0.0, 2.0),
        rotation: Quat::IDENTITY,
        scale: 0.5,
        color: Vec4::new(0.0, 0.0, 1.0, 1.0),
    };
    let debug = stage.world.service_mut::<DebugDraw>().unwrap();
    debug.mesh(mark);
    let scene = stage.draw();
    let [object] = objects_of(&scene, camera)[..] else {
        panic!("one object");
    };
    assert_eq!(object.placement.position, mark.position);
    assert_eq!(object.tint_color, mark.color);
    assert!(!object.cast_shadows);
}

#[test]
fn a_camera_too_close_to_fit_the_view_is_not_shown() {
    let (mut stage, camera, _kept) = editor_stage();
    stage.tick();
    let mut is_shown_from = |distance_m: f32| {
        look_from(&mut stage, 6.0 + f64::from(distance_m));
        !objects_of(&stage.draw(), camera).is_empty()
    };
    let fov = plana_core::angle::Radians::from(Projection::default().fov_y_deg).0;
    let framing_m = PREVIEW_RADIUS_M / (0.5 * fov).sin();
    assert!(!is_shown_from(0.8 * framing_m));
    assert!(is_shown_from(framing_m));
}

#[test]
fn an_orthographic_view_shows_a_camera_that_is_smaller_than_it() {
    let (mut stage, camera, _kept) = editor_stage();
    stage.tick();
    look_from(&mut stage, 6.1);
    let mut is_shown_at = |height_m: f32| {
        stage.extractor().viewer_camera.lens = Projection {
            kind: ProjectionKind::Orthographic,
            orthographic_height_m: height_m,
            ..Projection::default()
        };
        !objects_of(&stage.draw(), camera).is_empty()
    };
    assert!(is_shown_at(2.0));
    assert!(!is_shown_at(0.5));
}

#[test]
fn the_viewer_camera_has_its_own_lens_and_cuts() {
    let (mut stage, camera) = Stage::with_camera();
    stage.world.insert(camera, DepthOfField::default());
    stage.world.insert(camera, Toon::default());
    stage.tick();
    let game = stage.draw();
    assert_ne!(game.camera_cut_key, 0);
    look_from(&mut stage, 20.0);
    let viewed = stage.draw();
    assert_eq!(
        viewed.camera.world_origin,
        WorldPosition::new(0.0, 1.0, 20.0)
    );
    assert!(!viewed.post_process.depth_of_field.enabled);
    assert_ne!(viewed.camera_cut_key, game.camera_cut_key);
    let RenderProjection::Perspective { .. } = viewed.camera.projection else {
        panic!("the lens of the viewer is a perspective one");
    };

    let camera_kind = stage.world.expect::<Camera>(camera);
    assert!(camera_kind.is_active);
}

#[test]
fn the_viewer_camera_has_no_motion_blur_of_the_game_camera() {
    let (mut stage, camera) = Stage::with_camera();
    let mut look = PostProcess::default();
    look.motion_blur.enabled = true;
    stage.world.insert(camera, look);
    stage.tick();
    assert!(stage.draw().post_process.motion_blur.enabled);
    look_from(&mut stage, 20.0);
    assert!(!stage.draw().post_process.motion_blur.enabled);
}

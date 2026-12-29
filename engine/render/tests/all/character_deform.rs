//! Characters are deformed once per frame on the GPU. Each test draws a deformed column next to an ordinary mesh whose
//! vertices the test deformed itself: the pictures must match.

use std::f32::consts::FRAC_PI_2;
use std::sync::Arc;

use plana_asset::asset_manager::AssetManager;
use plana_asset::cloth_folds::{
    ClothFolds, ClothFoldsHeader, FOLD_ATLAS_TILES_PER_ROW, FOLD_SHOWN_TILES_PER_ROW,
    FOLD_TILE_TEXELS, Fabric, FoldArmBones, FoldBones, FoldLegBones,
};
use plana_asset::fold_poses::{BodySide, FoldExample, FoldParts, FoldPose, fold_examples};
use plana_asset::format::{
    LodSlice, MaterialRecord, MeshHeader, MorphDelta, OctahedralNormal, OctahedralTangent,
    PartRole, ShadingModel, SkinnedVertex, StaticVertex, SubmeshRecord, vertex_flag,
};
use plana_asset::lease::Lease;
use plana_asset::material::Material;
use plana_asset::mesh::Mesh;
use plana_core::asset_path::MeshPath;
use plana_core::math::{Mat3, Mat4, Quat, Vec3, WorldPosition};
use plana_core::string_id::StringId;
use plana_core::uuid::Uuid;
use plana_render::scene::{
    BonePaletteList, MorphWeight, ObjectShape, ParticleEmitter, ParticleShape, Placement, Poses,
    RenderScene, SceneObject, SkinnedBones,
};
use plana_render::settings::{AntiAliasingMode, ScreenReflectionQuality, VisualizationMode};
use plana_render::{Picture, Renderer};

use crate::growth::square;
use crate::particles::emitter;
use crate::pictures::{
    add_material, assert_no_complaints, engine_assets, open_renderer, solid_box,
};

const RING_COUNT: u32 = 13;
const COLUMN_HEIGHT_M: f32 = 2.0;
const COLUMN_VERTICES: u32 = RING_COUNT * 2 * 4;
const COLUMN: &str = "engine://test/column";
const MIRROR: &str = "engine://test/column_mirror";
const KNEE_FOLDS: &str = "engine://test/knee_folds";
const CENTER: WorldPosition = WorldPosition::new(0.0, 0.0, 0.0);
const BEHIND_CAMERA: WorldPosition = WorldPosition::new(0.0, 0.0, 5.0);
/// A pixel on an edge may fall on either side of it, so a few may differ.
const EDGE_PIXEL_SHARE: f64 = 0.001;
const VISIBLE_SHARE: f64 = 0.005;
/// Until a mirror shows a scene without noise.
const SETTLE_FRAMES: u32 = 64;

#[derive(Clone, Copy)]
struct Pose {
    lower_bone: Mat4,
    upper_bone: Mat4,
    bulge: f32,
}

const STRAIGHT: Pose = Pose {
    lower_bone: Mat4::IDENTITY,
    upper_bone: Mat4::IDENTITY,
    bulge: 0.0,
};

fn bent_and_moved(angle_radians: f32, offset: Vec3) -> Pose {
    let joint = Vec3::new(0.0, COLUMN_HEIGHT_M * 0.5, 0.0);
    let turn = Mat4::from_quat(Quat::from_axis_angle(Vec3::NEG_Z, angle_radians));
    Pose {
        lower_bone: Mat4::from_translation(offset),
        upper_bone: Mat4::from_translation(offset + joint) * turn * Mat4::from_translation(-joint),
        bulge: 0.0,
    }
}

fn bent(angle_radians: f32) -> Pose {
    bent_and_moved(angle_radians, Vec3::ZERO)
}

/// Four sides, each with its own vertices, so every side is lit flat.
fn column() -> Mesh {
    const HALF_WIDTH_M: f32 = 0.2;
    let mut mesh = Mesh::default();
    for side in 0..4_u8 {
        let turn = Quat::from_axis_angle(Vec3::Y, FRAC_PI_2 * f32::from(side));
        let (normal, tangent) = (turn * Vec3::NEG_Z, turn * Vec3::X);
        let first_vertex = mesh.vertices.len() as u32;
        for ring in 0..RING_COUNT {
            let height = ring as f32 / (RING_COUNT - 1) as f32;
            for across in [-HALF_WIDTH_M, HALF_WIDTH_M] {
                let up = Vec3::Y * (height * COLUMN_HEIGHT_M);
                mesh.vertices.push(StaticVertex {
                    position: (normal * HALF_WIDTH_M + tangent * across + up).to_array(),
                    normal: OctahedralNormal::new(normal),
                    tangent: OctahedralTangent::new(tangent.extend(1.0).to_array()),
                    ..Default::default()
                });
                let upper_weight = (height * 65535.0) as u16;
                mesh.skin_vertices.push(SkinnedVertex {
                    joints: [0, 1, 0, 0],
                    weights: [u16::MAX - upper_weight, upper_weight, 0, 0],
                });
                mesh.morph_deltas.push(MorphDelta {
                    position: (normal * (0.6 * height * (1.0 - height))).to_array(),
                    ..Default::default()
                });
            }
        }
        for ring in 0..RING_COUNT - 1 {
            let corner = first_vertex + ring * 2;
            let corners = [0, 2, 1, 1, 2, 3].map(|offset| corner + offset);
            mesh.indices.extend(corners);
        }
    }
    mesh.morph_names = vec!["bulge".to_owned()];
    mesh.default_morph_weights = vec![0.0];
    let index_count = mesh.indices.len() as u32;
    let bounding_sphere = [0.0, COLUMN_HEIGHT_M * 0.5, 0.0, 4.0];
    mesh.header = MeshHeader {
        vertex_flags: vertex_flag::HAS_SKINNING | vertex_flag::HAS_MORPH_TARGETS,
        morph_target_count: 1,
        total_vertex_count: COLUMN_VERTICES,
        total_index_count: index_count,
        submesh_count: 1,
        bounding_sphere,
        ..Default::default()
    };
    let mut submesh = SubmeshRecord {
        vertex_count: COLUMN_VERTICES,
        bounding_sphere,
        bounds_min: [-0.5, 0.0, -0.5],
        bounds_max: [0.5, COLUMN_HEIGHT_M, 0.5],
        lod_count: 2,
        ..Default::default()
    };
    submesh.lods[0].index_count = index_count;
    // The coarser level keeps the first side alone.
    submesh.lods[1] = LodSlice {
        index_count: index_count / 4,
        simplify_error_relative: 0.5,
        ..Default::default()
    };
    mesh.submeshes = vec![submesh];
    mesh
}

fn deformed_by_the_test(pose: &Pose) -> Mesh {
    let mut mesh = column();
    let moves = mesh.skin_vertices.iter().zip(&mesh.morph_deltas);
    for (vertex, (skin, delta)) in mesh.vertices.iter_mut().zip(moves) {
        let upper_weight = f32::from(skin.weights[1]) / 65535.0;
        let bone = blend(&pose.lower_bone, &pose.upper_bone, upper_weight);
        let turn = Mat3::from_mat4(bone);
        let morphed = vector(vertex.position) + vector(delta.position) * pose.bulge;
        vertex.position = bone.transform_point3(morphed).to_array();
        let normal = turn.inverse().transpose() * vertex.normal.direction();
        vertex.normal = OctahedralNormal::new(normal);
        let [x, y, z, _] = vertex.tangent.direction_and_side();
        let tangent = (turn * Vec3::new(x, y, z)).normalize();
        vertex.tangent = OctahedralTangent::new(tangent.extend(1.0).to_array());
    }
    mesh.skin_vertices.clear();
    mesh.morph_deltas.clear();
    mesh.morph_names.clear();
    mesh.default_morph_weights.clear();
    mesh.header.vertex_flags = 0;
    mesh.header.morph_target_count = 0;
    mesh
}

fn vector([x, y, z]: [f32; 3]) -> Vec3 {
    Vec3::new(x, y, z)
}

fn blend(from: &Mat4, to: &Mat4, alpha: f32) -> Mat4 {
    *from * (1.0 - alpha) + *to * alpha
}

fn empty_scene() -> RenderScene {
    let mut scene = RenderScene::default();
    scene.camera.world_origin = WorldPosition::new(0.0, 1.0, 4.0);
    scene.camera.forward = Vec3::NEG_Z;
    scene.post_process.anti_aliasing = AntiAliasingMode::None;
    scene.post_process.auto_exposure_enabled = false;
    scene
}

/// A mirror wall in front of the camera, which shows what stands behind the camera.
fn mirror_scene() -> RenderScene {
    let mut scene = empty_scene();
    scene.post_process.anti_aliasing = AntiAliasingMode::Taa;
    scene.post_process.screen_reflections.quality = ScreenReflectionQuality::High;
    scene
        .objects
        .push(solid_box(CENTER, Vec3::new(12.0, 8.0, 0.1), MIRROR));
    scene
}

fn object(mesh: &str, position: WorldPosition) -> SceneObject {
    let placement = Placement {
        position,
        ..Default::default()
    };
    SceneObject {
        ..SceneObject::new(0, ObjectShape::Cooked(StringId::new(mesh)), placement)
    }
}

/// Returns the first of the added bones.
fn append_pose(poses: &mut Option<Poses>, pose: &Pose) -> u32 {
    let mut list = poses.take().map_or_else(BonePaletteList::default, |poses| {
        BonePaletteList::clone(&poses.to)
    });
    let first = list.matrices.len() as u32;
    list.matrices.extend([pose.lower_bone, pose.upper_bone]);
    let list = Arc::new(list);
    *poses = Some(Poses {
        from: Arc::clone(&list),
        to: list,
        alpha: 1.0,
    });
    first
}

fn add_moving(scene: &mut RenderScene, position: WorldPosition, pose: &Pose, previous: &Pose) {
    let first_morph = scene.morph_channels.len() as u32;
    scene.morph_channels.push(MorphWeight {
        target_name: String::new(),
        target_index: Some(0),
        weight: pose.bulge,
        previous_weight: previous.bulge,
    });
    let column = object(COLUMN, position);
    let added = SceneObject {
        bones: Some(SkinnedBones {
            offset: append_pose(&mut scene.poses, pose),
            count: 2,
            previous_offset: Some(append_pose(&mut scene.previous_poses, previous)),
        }),
        previous_placement: Some(column.placement),
        morph_channels: first_morph..first_morph + 1,
        ..column
    };
    scene.objects.push(added);
}

fn add_deformed(scene: &mut RenderScene, position: WorldPosition, pose: &Pose) {
    add_moving(scene, position, pose, pose);
}

struct Stage {
    assets: AssetManager,
    renderer: std::sync::MutexGuard<'static, Renderer>,
    meshes: Vec<Lease<Mesh>>,
    _mirror: Lease<Material>,
}

impl Stage {
    fn open() -> Option<Self> {
        let renderer = open_renderer()?;
        let assets = engine_assets();
        let mirror = MaterialRecord {
            metallic: 1.0,
            roughness: 0.0,
            ..Default::default()
        };
        Some(Self {
            renderer,
            meshes: vec![assets.add_made(COLUMN, column())],
            _mirror: add_material(&assets, MIRROR, mirror),
            assets,
        })
    }

    fn open_with_rays() -> Option<Self> {
        Self::open().filter(|stage| stage.renderer.traces_rays())
    }

    fn add_mesh(&mut self, mesh: Mesh) -> String {
        let path = format!("engine://test/expected_column_{}", self.meshes.len());
        self.meshes.push(self.assets.add_made(&path, mesh));
        path
    }

    fn add_expected(&mut self, scene: &mut RenderScene, position: WorldPosition, pose: &Pose) {
        let path = self.add_mesh(deformed_by_the_test(pose));
        scene.objects.push(object(&path, position));
    }

    fn draw(&mut self, scene: &RenderScene, frame_count: u32) -> Picture {
        self.draw_next(scene, frame_count);
        self.renderer.read_picture().unwrap()
    }

    fn draw_next(&mut self, scene: &RenderScene, frame_count: u32) {
        for _ in 0..frame_count {
            self.renderer.draw(scene, &self.assets, (320, 240)).unwrap();
        }
        assert_no_complaints();
    }

    fn count_deformed_vertices(&mut self, scene: &RenderScene) -> u32 {
        self.draw_next(scene, 1);
        self.renderer.frame_counts().deformed_vertices
    }

    fn count_built_ray_meshes(&mut self, scene: &RenderScene) -> u32 {
        self.draw_next(scene, 1);
        self.renderer.frame_counts().built_ray_meshes
    }
}

fn different_share(a: &Picture, b: &Picture) -> f64 {
    assert_eq!((a.width, a.height), (b.width, b.height));
    let pixels = a.rgba8.chunks(4).zip(b.rgba8.chunks(4));
    let different = pixels.filter(|(a, b)| a.iter().zip(*b).any(|(a, b)| a.abs_diff(*b) > 3));
    different.count() as f64 / f64::from(a.width * a.height)
}

fn assert_alike(a: &Picture, b: &Picture) {
    let share = different_share(a, b);
    assert!(share <= EDGE_PIXEL_SHARE, "{share} of the pixels differ");
}

fn assert_different(a: &Picture, b: &Picture) {
    let share = different_share(a, b);
    assert!(share > VISIBLE_SHARE, "only {share} of the pixels differ");
}

#[test]
fn characters_that_share_a_mesh_are_each_drawn_in_their_own_pose() {
    let Some(mut stage) = Stage::open() else {
        return;
    };
    let left = WorldPosition::new(-0.9, 0.0, 0.0);
    let right = WorldPosition::new(0.9, 0.0, 0.0);
    let bulging = Pose {
        bulge: 1.0,
        ..STRAIGHT
    };
    let poses = [(left, bent(0.9)), (right, bulging)];
    let [mut deformed, mut expected, mut straight] = std::array::from_fn(|_| empty_scene());
    for (position, pose) in &poses {
        add_deformed(&mut deformed, *position, pose);
        stage.add_expected(&mut expected, *position, pose);
        stage.add_expected(&mut straight, *position, &STRAIGHT);
    }
    let deformed = stage.draw(&deformed, 4);
    assert_alike(&deformed, &stage.draw(&expected, 4));
    assert_different(&deformed, &stage.draw(&straight, 4));
}

#[test]
fn frames_between_two_ticks_draw_the_pose_between_them() {
    let Some(mut stage) = Stage::open() else {
        return;
    };
    let (before, after) = (bent(-0.3), bent(0.9));
    let mut between = empty_scene();
    add_deformed(&mut between, CENTER, &after);
    let mut first_tick = None;
    append_pose(&mut first_tick, &before);
    let from = first_tick.unwrap().to;
    // The second frame finds the bones of both ticks on the GPU.
    for alpha in [0.25, 0.75] {
        let poses = between.poses.as_mut().unwrap();
        poses.from = Arc::clone(&from);
        poses.alpha = alpha;
        let blended = Pose {
            lower_bone: blend(&before.lower_bone, &after.lower_bone, alpha),
            upper_bone: blend(&before.upper_bone, &after.upper_bone, alpha),
            bulge: 0.0,
        };
        let mut expected = empty_scene();
        stage.add_expected(&mut expected, CENTER, &blended);
        let mut latest = empty_scene();
        stage.add_expected(&mut latest, CENTER, &after);
        let between = stage.draw(&between, 4);
        assert_alike(&between, &stage.draw(&expected, 4));
        assert_different(&between, &stage.draw(&latest, 4));
    }
}

#[test]
fn a_deformed_character_moves_on_the_screen_from_its_previous_pose() {
    let Some(mut stage) = Stage::open() else {
        return;
    };
    let [mut moving, mut expected, mut still] = std::array::from_fn(|_| {
        let mut scene = empty_scene();
        scene.post_process.visualization_mode = VisualizationMode::MotionVectors;
        scene
    });
    let previous = bent_and_moved(0.0, Vec3::new(0.1, 0.0, 0.0));
    add_moving(&mut moving, CENTER, &STRAIGHT, &previous);
    stage.add_expected(&mut expected, CENTER, &STRAIGHT);
    expected.objects[0].previous_placement = Some(Placement {
        position: WorldPosition::new(0.1, 0.0, 0.0),
        ..Default::default()
    });
    add_deformed(&mut still, CENTER, &STRAIGHT);
    let moving = stage.draw(&moving, 4);
    assert_alike(&moving, &stage.draw(&expected, 4));
    assert_different(&moving, &stage.draw(&still, 4));
}

#[test]
fn characters_keep_their_poses_when_many_more_appear() {
    let Some(mut stage) = Stage::open() else {
        return;
    };
    let [mut one, mut many, mut expected] = std::array::from_fn(|_| empty_scene());
    for index in 0..60_u8 {
        let (column, row) = (f64::from(index % 10), f64::from(index / 10));
        let position = WorldPosition::new(column * 0.6 - 2.7, 0.0, row * -2.0);
        let pose = bent(f32::from(index % 5) * 0.2);
        if index == 0 {
            add_deformed(&mut one, position, &pose);
        }
        add_deformed(&mut many, position, &pose);
        stage.add_expected(&mut expected, position, &pose);
    }
    let one = stage.draw(&one, 4);
    let many = stage.draw(&many, 4);
    assert_alike(&many, &stage.draw(&expected, 4));
    assert_different(&many, &one);
}

#[test]
fn a_mirror_shows_a_character_behind_the_camera_in_its_present_pose() {
    let Some(mut stage) = Stage::open_with_rays() else {
        return;
    };
    let standing = bent_and_moved(0.0, Vec3::new(-1.5, 0.0, 0.0));
    let fallen = bent_and_moved(1.5, Vec3::new(1.0, 0.0, 0.0));
    // In the second scene the fallen one takes over the vertices, and so the ray structure, of the standing one.
    let cases = [vec![standing, fallen], vec![fallen]];
    let pictures = cases.map(|poses| {
        let [mut deformed, mut expected] = std::array::from_fn(|_| mirror_scene());
        for pose in &poses {
            add_deformed(&mut deformed, BEHIND_CAMERA, pose);
            stage.add_expected(&mut expected, BEHIND_CAMERA, pose);
        }
        let deformed = stage.draw(&deformed, SETTLE_FRAMES);
        (deformed, expected)
    });
    // Drawn after both, so that nothing else takes the vertices in between.
    let [both, only_fallen] = pictures.map(|(deformed, expected)| {
        assert_alike(&deformed, &stage.draw(&expected, SETTLE_FRAMES));
        deformed
    });
    let empty = stage.draw(&mirror_scene(), SETTLE_FRAMES);
    assert_different(&only_fallen, &empty);
    assert_different(&both, &only_fallen);
}

#[test]
fn a_character_that_changes_its_level_of_detail_builds_no_ray_mesh_of_the_others_again() {
    let Some(mut stage) = Stage::open_with_rays() else {
        return;
    };
    let mut scene = mirror_scene();
    for x in [-1.0, 0.0, 1.0] {
        add_deformed(&mut scene, WorldPosition::new(x, 0.0, 0.0), &STRAIGHT);
    }
    stage.draw_next(&scene, 4);
    assert_eq!(stage.count_built_ray_meshes(&scene), 0);
    scene.objects[1].forced_lod = Some(1);
    assert_eq!(stage.count_built_ray_meshes(&scene), 1);
    assert_eq!(stage.count_built_ray_meshes(&scene), 0);
}

#[test]
fn a_character_that_disappears_makes_no_other_build_its_ray_mesh_again() {
    let Some(mut stage) = Stage::open_with_rays() else {
        return;
    };
    let [mut four, mut without_first, mut expected] = std::array::from_fn(|_| mirror_scene());
    for index in 0..4_u8 {
        let position = WorldPosition::new(f64::from(index) - 1.5, 0.0, 5.0);
        let pose = bent(f32::from(index) * 0.4);
        let lod = Some(u32::from(index % 2));
        add_deformed(&mut four, position, &pose);
        four.objects.last_mut().unwrap().forced_lod = lod;
        if index > 0 {
            add_deformed(&mut without_first, position, &pose);
            without_first.objects.last_mut().unwrap().forced_lod = lod;
            stage.add_expected(&mut expected, position, &pose);
            expected.objects.last_mut().unwrap().forced_lod = lod;
        }
    }
    stage.draw_next(&four, 4);
    for scene in [&four, &without_first, &four] {
        assert_eq!(stage.count_built_ray_meshes(scene), 0);
    }
    let without_first = stage.draw(&without_first, SETTLE_FRAMES);
    assert_alike(&without_first, &stage.draw(&expected, SETTLE_FRAMES));
}

#[test]
fn a_mirror_keeps_showing_a_character_when_a_new_mesh_moves_the_index_buffer() {
    let Some(mut stage) = Stage::open_with_rays() else {
        return;
    };
    let mut scene = mirror_scene();
    add_deformed(&mut scene, BEHIND_CAMERA, &bent(0.3));
    let before = stage.draw(&scene, SETTLE_FRAMES);
    let mut many_indices = deformed_by_the_test(&STRAIGHT);
    many_indices.indices.resize(1_100_000, 0);
    many_indices.header.total_index_count = 1_100_000;
    let path = stage.add_mesh(many_indices);
    let out_of_sight = WorldPosition::new(300.0, 0.0, 9.0);
    scene.objects.push(object(&path, out_of_sight));
    assert_alike(&before, &stage.draw(&scene, 4));
}

fn sunny_scene(to_sun: Vec3) -> RenderScene {
    let mut scene = empty_scene();
    scene.direction_to_sun = to_sun.normalize();
    scene.environment.sun_intensity = 3.0;
    let floor = WorldPosition::new(0.0, -0.5, 0.0);
    scene.objects = vec![SceneObject {
        material: None,
        ..solid_box(floor, Vec3::new(40.0, 1.0, 40.0), "")
    }];
    scene
}

#[test]
fn characters_are_deformed_only_when_they_or_their_shadows_can_be_seen() {
    let Some(mut stage) = Stage::open() else {
        return;
    };
    let in_view = WorldPosition::new(1.2, 0.0, 0.0);
    let behind_camera = WorldPosition::new(0.0, 0.0, 11.0);
    let sun_ahead = Vec3::new(0.0, 0.15, -1.0);
    let sun_behind = Vec3::new(0.0, 0.15, 1.0);
    let pose = bent(0.9);

    let mut leads_away = sunny_scene(sun_ahead);
    add_deformed(&mut leads_away, in_view, &STRAIGHT);
    add_deformed(&mut leads_away, behind_camera, &pose);
    assert_eq!(stage.count_deformed_vertices(&leads_away), COLUMN_VERTICES);
    leads_away.post_process.gpu_culling_enabled = false;
    let all = stage.count_deformed_vertices(&leads_away);
    assert_eq!(all, COLUMN_VERTICES * 2);
    leads_away.post_process.gpu_culling_enabled = true;
    leads_away.post_process.anti_aliasing = AntiAliasingMode::Taa;
    leads_away.post_process.ray_traced_shadows = true;
    leads_away.post_process.screen_reflections.quality = ScreenReflectionQuality::Off;
    assert_eq!(stage.count_deformed_vertices(&leads_away), COLUMN_VERTICES);
    leads_away.post_process.anti_aliasing = AntiAliasingMode::None;

    // The camera turns to a character that was not up to date.
    leads_away.camera.forward = Vec3::Z;
    let mut expected = sunny_scene(sun_ahead);
    expected.camera.forward = Vec3::Z;
    stage.add_expected(&mut expected, in_view, &STRAIGHT);
    stage.add_expected(&mut expected, behind_camera, &pose);
    let turned = stage.draw(&leads_away, 1);
    assert_alike(&turned, &stage.draw(&expected, 4));

    let mut shadow_in_view = sunny_scene(sun_behind);
    add_deformed(&mut shadow_in_view, behind_camera, &pose);
    let mut expected = sunny_scene(sun_behind);
    stage.add_expected(&mut expected, behind_camera, &pose);
    let shadow = stage.draw(&shadow_in_view, 4);
    assert_alike(&shadow, &stage.draw(&expected, 4));
    assert_different(&shadow, &stage.draw(&sunny_scene(sun_behind), 4));
}

#[test]
fn a_small_characters_ragdoll_is_drawn_as_far_as_its_limbs_reach() {
    let Some(mut stage) = Stage::open() else {
        return;
    };
    for (reach_m, is_drawn) in [(2.0, false), (4.0, true)] {
        let mut scene = empty_scene();
        scene.environment.sun_intensity = 0.0;
        add_deformed(&mut scene, WorldPosition::new(0.0, 1.0, 9.0), &STRAIGHT);
        scene.objects[0].placement.scale = Vec3::splat(0.5);
        scene.objects[0].bounds_radius_m = Some(reach_m);
        assert_eq!(stage.count_deformed_vertices(&scene) > 0, is_drawn);
    }
}

#[test]
fn an_object_that_was_behind_the_camera_a_frame_ago_is_not_sharpened() {
    let Some(mut stage) = Stage::open() else {
        return;
    };
    let [sharpened, plain] = [1.0, 0.0].map(|strength| {
        let mut scene = empty_scene();
        scene.post_process.anti_aliasing = AntiAliasingMode::Taa;
        scene.post_process.advanced.taa_motion_sharpen_strength = strength;
        stage.renderer.forget_last_frame();
        stage.draw_next(&scene, 2);
        stage.add_expected(&mut scene, CENTER, &STRAIGHT);
        scene.objects[0].previous_placement = Some(Placement {
            position: WorldPosition::new(0.0, 1.0, 9.0),
            ..Default::default()
        });
        stage.draw(&scene, 1)
    });
    assert_eq!(different_share(&sharpened, &plain), 0.0);
}

#[test]
fn a_character_is_deformed_by_the_vertices_of_the_level_of_detail_it_is_drawn_in() {
    let Some(mut stage) = Stage::open() else {
        return;
    };
    let pose = bent(0.9);
    let [mut coarse, mut expected] = std::array::from_fn(|_| empty_scene());
    add_deformed(&mut coarse, CENTER, &pose);
    stage.add_expected(&mut expected, CENTER, &pose);
    for scene in [&mut coarse, &mut expected] {
        scene.objects[0].forced_lod = Some(1);
    }
    let picture = stage.draw(&coarse, 4);
    let deformed = stage.renderer.frame_counts().deformed_vertices;
    assert_eq!(deformed, RING_COUNT * 2);
    assert_alike(&picture, &stage.draw(&expected, 4));
}

#[test]
fn a_character_shows_its_new_pose_in_the_frame_that_moves_all_vertices_into_a_larger_buffer() {
    let Some(mut stage) = Stage::open() else {
        return;
    };
    let mut emitters = Vec::new();
    // Each brings more vertices than the buffer holds at first, and together more than the other tests need.
    for (key, angle_radians) in [(1, 0.9), (2, 0.0), (3, 0.9), (4, 0.0)] {
        let path = stage.add_mesh(square(520));
        emitters.push(ParticleEmitter {
            shape: ParticleShape::Mesh(MeshPath::from_text(&path)),
            max_particles: 1,
            ..emitter(key, BEHIND_CAMERA)
        });
        let mut scene = empty_scene();
        add_deformed(&mut scene, CENTER, &bent(angle_radians));
        scene.particle_emitters.clone_from(&emitters);
        let at_once = stage.draw(&scene, 1);
        assert_alike(&at_once, &stage.draw(&scene, 1));
    }
}

/// Folds of the same slope everywhere, for a left knee that is bent by 90 degrees.
fn knee_folds() -> ClothFolds {
    let examples = fold_examples(FoldParts {
        arms_and_waist: false,
        legs: true,
    });
    let bent = |example: &FoldExample| {
        example.pose == FoldPose::Knee(90) && example.side == Some(BodySide::Left)
    };
    let entry = (examples.iter().position(bent).unwrap() as u32) << 24;
    // One color for the whole block of BC7: mode 5 with twice the same end.
    let [red, green, blue, alpha] = [200_u128, 128, 128, 255];
    let mut block = 1_u128 << 5;
    for (index, seven_bits) in [red, red, green, green, blue, blue].iter().enumerate() {
        block |= (seven_bits >> 1) << (8 + 7 * index);
    }
    block |= alpha << 50 | alpha << 58;
    let blocks = FOLD_ATLAS_TILES_PER_ROW * (FOLD_TILE_TEXELS / 4).pow(2);
    let leg = FoldLegBones { upper: 0, lower: 1 };
    ClothFolds {
        logical_path: KNEE_FOLDS.to_owned(),
        content_hash: Uuid::from_seed(1, 0),
        header: ClothFoldsHeader {
            fabric: Fabric::Cotton,
            covers_arms_and_waist: 0,
            covers_legs: 1,
            layer_count: 1,
            tile_count: FOLD_ATLAS_TILES_PER_ROW,
            tiles_per_row: 1,
            shown_tile_count: FOLD_SHOWN_TILES_PER_ROW,
            bones: FoldBones {
                hips: 0,
                chest: 0,
                arms: [FoldArmBones {
                    upper: 0,
                    lower: 0,
                    upper_direction: [1.0, 0.0, 0.0],
                    lower_direction: [1.0, 0.0, 0.0],
                }; 2],
                legs: [leg; 2],
            },
        },
        examples,
        places: vec![1],
        entry_starts: (0..=FOLD_SHOWN_TILES_PER_ROW)
            .map(|tile| tile.min(1))
            .collect(),
        entries: vec![entry],
        atlas: (0..blocks).flat_map(|_| block.to_le_bytes()).collect(),
    }
}

#[test]
fn folds_of_cloth_show_in_the_pose_that_makes_them() {
    let Some(mut stage) = Stage::open() else {
        return;
    };
    let _folds = stage.assets.add_made(KNEE_FOLDS, knee_folds());
    let record = MaterialRecord {
        shading_model: ShadingModel::Toon,
        part_role: PartRole::Cloth,
        ..Default::default()
    };
    let mut draw = |cloth_folds: Option<&str>, bend: f32| {
        let material = Material {
            record,
            cloth_folds: cloth_folds.map(str::to_owned),
            ..Material::default()
        };
        let material_path = format!("engine://test/cloth_{}", stage.meshes.len());
        let _material = stage.assets.add_made(&material_path, material);
        let mut mesh = column();
        mesh.material_paths = vec![material_path];
        let path = stage.add_mesh(mesh);
        let turn = Quat::from_rotation_x(-bend);
        let middle = Vec3::Y * (COLUMN_HEIGHT_M * 0.5);
        let mut scene = empty_scene();
        add_deformed(
            &mut scene,
            CENTER,
            &Pose {
                upper_bone: Mat4::from_translation(middle)
                    * Mat4::from_quat(turn)
                    * Mat4::from_translation(-middle),
                ..STRAIGHT
            },
        );
        scene.objects[0].shape = ObjectShape::Cooked(StringId::new(&path));
        stage.draw(&scene, 4)
    };
    assert_alike(&draw(Some(KNEE_FOLDS), 0.0), &draw(None, 0.0));
    assert_different(&draw(Some(KNEE_FOLDS), FRAC_PI_2), &draw(None, FRAC_PI_2));
}

/// The runtime prepares the assets until all is loaded, and then draws the first picture of the scene.
#[test]
fn folds_are_right_in_the_first_picture_after_a_scene_was_prepared() {
    const MATERIAL: &str = "engine://test/prepared_cloth";
    let Some(mut stage) = Stage::open() else {
        return;
    };
    let _folds = stage.assets.add_made(KNEE_FOLDS, knee_folds());
    let material = Material {
        record: MaterialRecord {
            shading_model: ShadingModel::Toon,
            part_role: PartRole::Cloth,
            ..Default::default()
        },
        cloth_folds: Some(KNEE_FOLDS.to_owned()),
        ..Material::default()
    };
    let _material = stage.assets.add_made(MATERIAL, material);
    let mut mesh = column();
    mesh.material_paths = vec![MATERIAL.to_owned()];
    let path = stage.add_mesh(mesh);
    let in_pose = |pose: &Pose| {
        let mut scene = empty_scene();
        add_deformed(&mut scene, CENTER, pose);
        scene.objects[0].shape = ObjectShape::Cooked(StringId::new(&path));
        scene
    };
    let bent = in_pose(&bent(FRAC_PI_2));
    let is_ready = (0..100).any(|_| (stage.renderer.prepare_assets(&bent, &stage.assets)).unwrap());
    assert!(is_ready);
    let first = stage.draw(&bent, 4);
    // Another pose in between mixes the folds anew.
    assert_different(&stage.draw(&in_pose(&STRAIGHT), 4), &first);
    assert_alike(&first, &stage.draw(&bent, 4));
}

#[test]
fn the_ray_meshes_of_a_scene_stay_when_those_of_the_scene_before_leave() {
    let Some(mut stage) = Stage::open_with_rays() else {
        return;
    };
    let places = [-1.0, 1.0].map(|x| WorldPosition::new(x, 0.0, 5.0));
    let mut before = mirror_scene();
    stage.add_expected(&mut before, places[0], &STRAIGHT);
    stage.draw_next(&before, 2);

    let mut after = mirror_scene();
    stage.add_expected(&mut after, places[1], &bent(0.5));
    stage.renderer.mark_assets_unused();
    assert_eq!(stage.count_built_ray_meshes(&after), 1);
    assert!(stage.renderer.free_unused_assets(&[]) > 0);
    assert_eq!(stage.count_built_ray_meshes(&after), 0);

    // It lies where the mesh of the first scene was.
    stage.add_expected(&mut after, places[0], &bent(-0.8));
    assert_eq!(stage.count_built_ray_meshes(&after), 1);
    let reused = stage.draw(&after, SETTLE_FRAMES);
    drop(stage);
    let mut stage = Stage::open_with_rays().unwrap();
    let mut fresh = mirror_scene();
    stage.add_expected(&mut fresh, places[1], &bent(0.5));
    stage.add_expected(&mut fresh, places[0], &bent(-0.8));
    assert_alike(&reused, &stage.draw(&fresh, SETTLE_FRAMES));
}

use std::f32::consts::TAU;

use plana_anim::cloth::{ClothPose, ClothSim, ClothStep};
use plana_anim::cloth_rig::ClothRig;
use plana_anim::components::SpringBone;
use plana_anim::shown_pose::ShownPoses;
use plana_asset::cloth::Cloth;
use plana_asset::format::{ClothVertex, SkinnedVertex, UnderlayPoint};
use plana_asset::humanoid::{Avatar, BodyShape, BoneId};
use plana_asset::skeleton::Skeleton;
use plana_asset::spring_bones::{Spring, SpringBoneSet, SpringJoint};
use plana_core::math::{Mat4, Vec3, WorldPosition};
use plana_world::components::{Camera, Projection, Transform};
use plana_world::entity::EntityId;

use crate::stage::{MadeCharacter, Stage, avatar_of};
use crate::{TICK_SEC, skeleton};

const COLUMNS: u32 = 24;
const ROWS: u32 = 7;
const TOP_M: f32 = 1.0;
const HEM_M: f32 = 0.4;
const RADIUS_M: f32 = 0.2;
const HIPS: u32 = 0;
const BELT: u32 = 1;

/// Hips with a skirt around them that is sewn on at the top.
fn wearer() -> Skeleton {
    let mut wearer = skeleton(&[
        ("Hips", None, Vec3::Y * TOP_M),
        ("Belt", Some(HIPS), Vec3::ZERO),
        ("Strand", Some(HIPS), Vec3::ZERO),
        ("StrandEnd", Some(2), Vec3::NEG_Y * (TOP_M - HEM_M)),
    ]);
    let bind = wearer.bind_model_matrices();
    for (joint, bind) in wearer.joints.iter_mut().zip(bind) {
        joint.inverse_bind_matrix = bind.inverse();
    }
    let cloth = &mut wearer.cloth;
    for row in 0..ROWS {
        let hanging_length_m = (TOP_M - HEM_M) * row as f32 / (ROWS - 1) as f32;
        for column in 0..COLUMNS {
            let (sin, cos) = (TAU * column as f32 / COLUMNS as f32).sin_cos();
            cloth.vertices.push(ClothVertex {
                position_m: [cos * RADIUS_M, TOP_M - hanging_length_m, sin * RADIUS_M],
                hanging_length_m,
                skin: SkinnedVertex::default(),
            });
            if row > 0 {
                let next = (column + 1) % COLUMNS;
                let (above, here) = ((row - 1) * COLUMNS, row * COLUMNS);
                cloth
                    .triangles
                    .push([above + column, here + next, here + column]);
                cloth
                    .triangles
                    .push([above + column, above + next, here + next]);
            }
        }
    }
    wearer
}

struct Worn {
    skeleton: Skeleton,
    rig: ClothRig,
    sim: ClothSim,
    models: Vec<Mat4>,
    skinning: Vec<Mat4>,
    step: ClothStep,
}

impl Worn {
    fn new(skeleton: Skeleton, avatar: Option<&Avatar>) -> Self {
        Self {
            rig: ClothRig::new(&skeleton, avatar).unwrap(),
            sim: ClothSim::default(),
            models: skeleton.bind_model_matrices(),
            skinning: vec![Mat4::IDENTITY; skeleton.joints.len()],
            step: ClothStep {
                delta_sec: TICK_SEC,
                ..ClothStep::default()
            },
            skeleton,
        }
    }

    fn cloth(&self) -> &Cloth {
        &self.skeleton.cloth
    }

    /// Each tick the entity moves as far as given.
    fn ticks(&mut self, count: usize, moved_m: impl Fn(usize) -> Vec3) {
        for tick in 0..count {
            self.step.entity_position = self.step.entity_position.translated(moved_m(tick));
            let pose = ClothPose {
                cloth: &self.skeleton.cloth,
                rig: &self.rig,
                model_matrices: &self.models,
                skinning_matrices: &self.skinning,
            };
            self.sim.step(&pose, &self.step);
        }
    }
    fn stand(&mut self, count: usize) {
        self.ticks(count, |_| Vec3::ZERO);
    }

    fn hem_m(&self) -> &[Vec3] {
        &self.sim.positions_m[((ROWS - 1) * COLUMNS) as usize..]
    }
    fn highest_hem_m(&self) -> f32 {
        let heights_m = self.hem_m().iter().map(|place_m| place_m.y);
        heights_m.fold(f32::MIN, f32::max)
    }
    /// How far the middle of the hem stands off the middle of the body.
    fn hem_offset_m(&self) -> Vec3 {
        let middle_m = self.hem_m().iter().sum::<Vec3>() / COLUMNS as f32;
        middle_m.with_y(0.0)
    }
}

#[test]
fn cloth_keeps_its_shape_without_a_force_and_hangs_from_its_seam() {
    let mut worn = Worn::new(wearer(), None);
    worn.step.gravity_mps2 = Vec3::ZERO;
    worn.stand(30);
    for (vertex, place_m) in worn.cloth().vertices.iter().zip(&worn.sim.positions_m) {
        assert!(place_m.distance(vertex.position_m.into()) < 1e-3);
    }
    worn.step.gravity_mps2 = ClothStep::default().gravity_mps2;
    worn.stand(120);
    for place_m in &worn.sim.positions_m[..COLUMNS as usize] {
        assert!((place_m.y - TOP_M).abs() < 1e-4);
    }
    assert!((worn.highest_hem_m() - HEM_M).abs() < 0.03);
}

#[test]
fn cloth_trails_behind_a_body_that_moves_off_and_flies_with_the_wind() {
    let mut worn = Worn::new(wearer(), None);
    worn.stand(30);
    let still_m = worn.hem_offset_m().x;
    worn.ticks(5, |_| Vec3::X * 0.05);
    assert!(worn.hem_offset_m().x < still_m - 0.02);

    let mut in_wind = Worn::new(wearer(), None);
    in_wind.step.wind_mps = Vec3::X * 4.0;
    in_wind.stand(60);
    assert!(in_wind.hem_offset_m().x > still_m + 0.02);
}

#[test]
fn a_skirt_stays_down_in_a_jump_and_a_long_fall() {
    let mut worn = Worn::new(wearer(), None);
    worn.stand(30);
    let falls = |start_mps: f32| {
        move |tick: usize| Vec3::Y * ((start_mps - 9.81 * tick as f32 * TICK_SEC) * TICK_SEC)
    };
    let mut highest_m = f32::MIN;
    for tick in 0..90 {
        worn.ticks(1, |_| falls(5.0)(tick));
        highest_m = highest_m.max(worn.highest_hem_m());
    }
    assert!(highest_m < HEM_M + 0.25, "the hem rose to {highest_m} m");
}

#[test]
fn a_leg_pushes_the_cloth_out_of_its_way() {
    const LEG_RADIUS_M: f32 = 0.08;
    let knee_m = Vec3::new(0.0, -0.4, -0.2);
    let skeleton = wearer();
    let mut avatar = avatar_of(&skeleton, &[(BoneId::Hips, HIPS)]);
    avatar.body_shapes.push(BodyShape {
        bone: BoneId::Hips,
        start_m: Vec3::ZERO,
        end_m: knee_m,
        start_radius_m: LEG_RADIUS_M,
        end_radius_m: LEG_RADIUS_M,
        flat_ends: false,
    });
    let mut worn = Worn::new(skeleton, Some(&avatar));
    worn.stand(60);
    for place_m in &worn.sim.positions_m {
        let from_hip_m = *place_m - Vec3::Y * TOP_M;
        let share = (from_hip_m.dot(knee_m) / knee_m.length_squared()).clamp(0.0, 1.0);
        let distance_m = from_hip_m.distance(knee_m * share);
        assert!(
            distance_m > LEG_RADIUS_M - 0.001,
            "{distance_m} m from the leg"
        );
    }
}

#[test]
fn cloth_stays_outside_the_clothes_under_it() {
    let mut skeleton = wearer();
    skeleton.cloth.underlay.push(UnderlayPoint {
        position_m: [0.18, 0.7, 0.0],
        gap_m: 0.02,
        normal: [1.0, 0.0, 0.0],
        skin: SkinnedVertex {
            joints: [BELT as u16, 0, 0, 0],
            ..SkinnedVertex::default()
        },
        ..UnderlayPoint::default()
    });
    let mut worn = Worn::new(skeleton, None);
    worn.skinning[BELT as usize] = Mat4::from_translation(Vec3::X * 0.05);
    worn.stand(30);
    let out_m = worn.sim.positions_m.iter().map(|place_m| place_m.x);
    assert!(out_m.fold(f32::MIN, f32::max) > 0.23);
}

#[test]
fn cloth_goes_on_the_same_from_a_copied_state() {
    let run = |worn: &mut Worn| worn.ticks(20, |_| Vec3::new(0.01, 0.0, 0.02));
    let mut worn = Worn::new(wearer(), None);
    worn.step.wind_mps = Vec3::new(2.0, 0.0, 1.0);
    run(&mut worn);
    let (saved, place) = (worn.sim.clone(), worn.step.entity_position);
    run(&mut worn);
    let first = std::mem::replace(&mut worn.sim, saved);
    worn.step.entity_position = place;
    run(&mut worn);
    assert_eq!(first.positions_m, worn.sim.positions_m);
}

fn spawn_wearer(stage: &mut Stage, name: &'static str) -> EntityId {
    let skeleton = wearer();
    let strand = |name: &str| SpringJoint {
        joint_name: name.to_owned(),
        ..SpringJoint::default()
    };
    let avatar = Avatar {
        spring_bones: SpringBoneSet {
            springs: vec![Spring {
                joints: vec![strand("Strand"), strand("StrandEnd")],
                ..Spring::default()
            }],
            ..SpringBoneSet::default()
        },
        ..avatar_of(&skeleton, &[(BoneId::Hips, HIPS)])
    };
    let made = MadeCharacter {
        name,
        skeleton,
        avatar: Some(avatar),
    };
    let entity = stage.spawn_made(&made);
    stage.world.insert(entity, SpringBone::default());
    entity
}

/// The matrices of the cloth, which come after those of the joints.
fn cloth_matrices(stage: &Stage, entity: EntityId) -> Vec<Mat4> {
    let poses = ShownPoses::of(&stage.world);
    let joint_count = poses.model_matrices(entity).len();
    poses.skinning_matrices(entity)[joint_count..].to_vec()
}
fn follows_bones(stage: &Stage, entity: EntityId) -> bool {
    let bones = ShownPoses::of(&stage.world).skinning_matrices(entity)[HIPS as usize];
    let cloth = cloth_matrices(stage, entity);
    assert_eq!(cloth.len(), (COLUMNS * ROWS) as usize);
    cloth.iter().all(|vertex| vertex.abs_diff_eq(bones, 1e-6))
}

#[test]
fn only_the_cloth_of_a_character_that_is_seen_moves_on_its_own() {
    let mut stage = Stage::without_content();
    let camera = stage.world.spawn("Camera");
    stage.world.insert(camera, Transform::default());
    stage.world.insert(camera, Camera::default());
    stage.world.insert(camera, Projection::default());
    let [shown, bare, tiny] = ["Shown", "Bare", "Tiny"].map(|name| spawn_wearer(&mut stage, name));
    stage.world.remove::<SpringBone>(bare);
    stage.place(tiny, WorldPosition::new(0.0, 0.0, 500.0), 0.0);
    stage.world.update_active_camera();
    stage.world.sync_transforms();
    stage.ticks(5);
    assert!(!follows_bones(&stage, shown));
    assert!(follows_bones(&stage, bare));
    assert!(follows_bones(&stage, tiny));
}

#[test]
fn cloth_stands_still_in_a_pause_and_starts_again_after_a_teleport() {
    let mut stage = Stage::without_content();
    let wearer = spawn_wearer(&mut stage, "Wearer");
    stage.ticks(5);
    let before = cloth_matrices(&stage, wearer);
    stage.tick(0.0);
    stage.tick(0.0);
    assert_eq!(cloth_matrices(&stage, wearer), before);

    stage.place(wearer, WorldPosition::new(50.0, 0.0, 0.0), 0.0);
    let mut transform = stage.world.get_mut::<Transform>(wearer).unwrap();
    transform.edit(|transform| transform.teleport_serial += 1);
    stage.world.sync_transforms();
    stage.ticks(1);
    let hem = cloth_matrices(&stage, wearer);
    let moved = hem.iter().map(|vertex| vertex.w_axis.truncate().length());
    assert!(moved.fold(0.0, f32::max) < 0.05);
}

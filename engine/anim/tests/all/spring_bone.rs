use std::f32::consts::PI;

use plana_anim::pose::{JointTransform, bind_pose, compute_skinning_matrices};
use plana_anim::spring_bone::{
    SpringBoneSim, SpringBoneStep, SpringBoneTuning, SpringBoneWind, SwungPose,
};
use plana_anim::spring_bone_rig::SpringBoneRig;
use plana_asset::skeleton::Skeleton;
use plana_asset::spring_bones::{
    Collider, ColliderGroup, Spring, SpringBoneSet, SpringJoint, Swing,
};
use plana_core::json_object;
use plana_core::math::{Mat4, Quat, Vec3, WorldPosition};
use plana_world::world::{TuningOwner, World};

use crate::{TICK_SEC, assert_near, distance, model_matrices, position, skeleton};

const ROOT: u32 = 0;
const HEAD: u32 = 1;
const HAIR_A: u32 = 2;
const HAIR_B: u32 = 3;
const HAIR_C: u32 = 4;
const HAIR_D: u32 = 5;
const RIBBON_A: u32 = 6;
const RIBBON_B: u32 = 7;
const RIBBON_C: u32 = 8;
const LEG: u32 = 9;

/// Hair that hangs from the head, a ribbon that sticks out of it to the side, and a leg behind them.
fn character() -> Skeleton {
    let mut character = skeleton(&[
        ("Root", None, Vec3::ZERO),
        ("Head", Some(ROOT), Vec3::new(0.0, 1.5, 0.0)),
        ("HairA", Some(HEAD), Vec3::new(0.0, 0.1, -0.1)),
        ("HairB", Some(HAIR_A), Vec3::new(0.0, -0.15, 0.0)),
        ("HairC", Some(HAIR_B), Vec3::new(0.0, -0.15, 0.0)),
        ("HairD", Some(HAIR_C), Vec3::new(0.0, -0.15, 0.0)),
        ("RibA", Some(HEAD), Vec3::new(0.1, 0.0, 0.0)),
        ("RibB", Some(RIBBON_A), Vec3::new(0.15, 0.0, 0.0)),
        ("RibC", Some(RIBBON_B), Vec3::new(0.15, 0.0, 0.0)),
        ("Leg", Some(ROOT), Vec3::new(0.0, 1.45, -0.35)),
    ]);
    let bind = model_matrices(&character, &bind_pose(&character));
    for (joint, bind) in character.joints.iter_mut().zip(bind) {
        joint.inverse_bind_matrix = bind.inverse();
    }
    character
}

fn swing(stiffness: f32, gravity_power: f32, drag_force: f32) -> Swing {
    Swing {
        stiffness,
        gravity_power,
        drag_force,
        ..Swing::default()
    }
}

fn spring(joint_names: &[&str], swing: &Swing) -> Spring {
    Spring {
        joints: joint_names
            .iter()
            .map(|&name| SpringJoint {
                joint_name: name.to_owned(),
                swing: swing.clone(),
                ..SpringJoint::default()
            })
            .collect(),
        ..Spring::default()
    }
}
fn hair(swing: &Swing) -> Spring {
    spring(&["HairA", "HairB", "HairC", "HairD"], swing)
}
fn ribbon(swing: &Swing) -> Spring {
    spring(&["RibA", "RibB", "RibC"], swing)
}

fn sphere(joint_name: &str, offset: Vec3, radius: f32) -> Collider {
    Collider {
        joint_name: joint_name.to_owned(),
        offset,
        radius,
        ..Collider::default()
    }
}

/// Springs of which the first touches the one collider.
fn with_collider(mut springs: Vec<Spring>, collider: Collider) -> SpringBoneSet {
    springs[0].collider_group_indices = vec![0];
    SpringBoneSet {
        colliders: vec![collider],
        collider_groups: vec![group(0)],
        springs,
    }
}
fn group(collider: u32) -> ColliderGroup {
    ColliderGroup {
        collider_indices: vec![collider],
        ..ColliderGroup::default()
    }
}

fn only(springs: Vec<Spring>) -> SpringBoneSet {
    SpringBoneSet {
        springs,
        ..SpringBoneSet::default()
    }
}

struct Swinging {
    skeleton: Skeleton,
    local_poses: Vec<JointTransform>,
    rest: Vec<Mat4>,
    model: Vec<Mat4>,
    skin: Vec<Mat4>,
    rig: SpringBoneRig,
    sim: SpringBoneSim,
    tuning: SpringBoneTuning,
    step: SpringBoneStep,
}

impl Swinging {
    fn new(springs: &SpringBoneSet) -> Self {
        let skeleton = character();
        Self {
            local_poses: bind_pose(&skeleton),
            rig: SpringBoneRig::new(&skeleton, springs, 512),
            skeleton,
            rest: Vec::new(),
            model: Vec::new(),
            skin: Vec::new(),
            sim: SpringBoneSim::default(),
            tuning: SpringBoneTuning::default(),
            step: SpringBoneStep {
                delta_sec: TICK_SEC,
                tick_sec: TICK_SEC,
                ..SpringBoneStep::default()
            },
        }
    }

    fn tick(&mut self) {
        self.rest = model_matrices(&self.skeleton, &self.local_poses);
        self.model = self.rest.clone();
        compute_skinning_matrices(&self.skeleton, &self.rest, &mut self.skin);
        self.step.sim_time_sec += f64::from(self.step.delta_sec);
        let mut pose = SwungPose {
            skeleton: &self.skeleton,
            local_poses: &self.local_poses,
            model_matrices: &mut self.model,
            skinning_matrices: &mut self.skin,
        };
        self.sim
            .step(&self.rig, &self.tuning, &self.step, &mut pose);
        assert!(self.max_bone_length_error() < 1e-5);
    }
    fn run(&mut self, ticks: u32) {
        for _ in 0..ticks {
            self.tick();
        }
    }

    fn local(&mut self, joint: u32) -> &mut JointTransform {
        &mut self.local_poses[joint as usize]
    }
    fn move_by(&mut self, offset: Vec3) {
        self.step.entity_position = self.step.entity_position.translated(offset);
    }

    fn position(&self, joint: u32) -> Vec3 {
        position(&self.model, joint)
    }
    fn rest_position(&self, joint: u32) -> Vec3 {
        position(&self.rest, joint)
    }
    /// How far the joint is from its animated place.
    fn deviation(&self, joint: u32) -> f32 {
        distance(self.position(joint), self.rest_position(joint))
    }
    fn max_deviation(&self) -> f32 {
        (0..self.model.len() as u32)
            .map(|joint| self.deviation(joint))
            .fold(0.0, f32::max)
    }
    fn max_bone_length_error(&self) -> f32 {
        let joints = self.skeleton.joints.iter().enumerate();
        joints
            .filter_map(|(joint, description)| Some((joint as u32, description.parent?)))
            .map(|(joint, parent)| {
                let length = distance(self.position(joint), self.position(parent));
                let rest_length = distance(self.rest_position(joint), self.rest_position(parent));
                (length - rest_length).abs()
            })
            .fold(0.0, f32::max)
    }
}

/// The share of the way that a head shakes at a tick, twice a second.
fn shake(tick: u16) -> f32 {
    0.7 * (f32::from(tick) * 4.0 * PI / 60.0).sin()
}
fn shaken_head(yaw_rad: f32) -> Quat {
    Quat::from_axis_angle(Vec3::Y, yaw_rad) * Quat::from_axis_angle(Vec3::X, 0.4 * yaw_rad)
}

#[test]
fn strands_keep_their_bone_lengths_and_come_to_rest() {
    let mut swinging = Swinging::new(&only(vec![
        hair(&swing(1.0, 0.0, 0.4)),
        ribbon(&swing(1.0, 0.0, 0.4)),
    ]));
    assert_eq!(swinging.rig.chain_count, 2);
    assert_eq!(swinging.rig.sim_joints.len(), 5); // The last joints are tails only.
    assert_eq!(swinging.rig.nodes.len(), 7);
    swinging.run(10);
    assert!(swinging.sim.initialized);
    assert!(swinging.max_deviation() < 1e-6);
    assert_eq!(swinging.sim.last_substeps, swinging.tuning.substeps);

    let mut peak = 0.0_f32;
    for _ in 0..12 {
        swinging.move_by(Vec3::new(0.05, 0.0, 0.02));
        swinging.tick();
        peak = peak.max(swinging.max_deviation());
    }
    assert!(peak > 0.02);
    swinging.run(900);
    assert!(swinging.max_deviation() < 1e-4);
    assert_eq!(swinging.position(HEAD), swinging.rest_position(HEAD));
    for (joint, skeleton_joint) in swinging.skeleton.joints.iter().enumerate() {
        let expected = swinging.model[joint] * skeleton_joint.inverse_bind_matrix;
        assert_eq!(swinging.skin[joint], expected);
    }
}

#[test]
fn gravity_droops_a_ribbon() {
    let springs = only(vec![ribbon(&swing(0.2, 1.0, 0.4))]);
    let mut swinging = Swinging::new(&springs);
    swinging.run(240);
    let droop_m = swinging.rest_position(RIBBON_C).y - swinging.position(RIBBON_C).y;
    assert!(droop_m > 0.05);

    let mut weightless = Swinging::new(&springs);
    weightless.step.gravity_scale = 0.0;
    weightless.run(240);
    assert!(weightless.max_deviation() < 1e-6);
}

#[test]
fn wind_pushes_hanging_hair_downwind() {
    let springs = only(vec![hair(&swing(0.3, 0.0, 0.4))]);
    let in_wind = |ticks: u32, edit: fn(&mut SpringBoneStep)| {
        let mut swinging = Swinging::new(&springs);
        swinging.tuning.wind = SpringBoneWind {
            direction: Vec3::X,
            strength: 1.0,
            gust_strength: 0.5,
            ..SpringBoneWind::default()
        };
        edit(&mut swinging.step);
        swinging.run(ticks);
        swinging
    };
    let pushed_m =
        |swinging: &Swinging| swinging.position(HAIR_D).x - swinging.rest_position(HAIR_D).x;
    assert!(pushed_m(&in_wind(240, |_| ())) > 0.03);
    let turned = in_wind(240, |step| {
        step.entity_rotation = Quat::from_axis_angle(Vec3::Y, PI);
    });
    assert!(pushed_m(&turned) < -0.03);
    let sheltered = in_wind(60, |step| step.wind_scale = 0.0);
    assert!(sheltered.max_deviation() < 1e-6);
}

#[test]
fn a_headwind_blows_hair_to_the_back_whichever_way_the_character_faces() {
    let springs = only(vec![hair(&swing(0.3, 0.0, 0.4))]);
    let mut swinging = Swinging::new(&springs);
    swinging.step.headwind_strength = 1.0;
    swinging.step.entity_rotation = Quat::from_axis_angle(Vec3::Y, PI / 2.0);
    swinging.run(240);
    let moved = swinging.position(HAIR_D) - swinging.rest_position(HAIR_D);
    assert!(moved.dot(Vec3::NEG_Z) < -0.03);
    assert_near(moved.x, 0.0, 1e-4);
}

#[test]
fn the_wind_depends_only_on_the_time_and_the_place_along_it() {
    let mut wind = SpringBoneWind {
        direction: Vec3::new(2.0, 0.0, 0.0),
        strength: 0.5,
        gust_strength: 0.25,
        gust_frequency_hz: 0.5,
        spatial_phase_per_m: 1.0,
    };
    let place = WorldPosition::new(10.0, 1.5, -4.0);
    let force = wind.force_at(3.25, place);
    assert_eq!(force, wind.force_at(3.25, place));
    assert_eq!((force.y, force.z), (0.0, 0.0));
    assert_near(force.x, 0.5, 0.25 + 1e-5);
    assert_ne!(force, wind.force_at(3.75, place));
    let downwind = WorldPosition::new(11.0, 1.5, -4.0);
    assert_ne!(force, wind.force_at(3.25, downwind));
    let beside = WorldPosition::new(10.0, 9.0, 7.0);
    assert_eq!(force, wind.force_at(3.25, beside));
    wind.direction = Vec3::ZERO;
    assert_eq!(wind.force_at(3.25, place), Vec3::ZERO);
}

#[test]
fn the_wind_is_calm_unless_the_tuning_of_a_world_turns_it_on() {
    let wind = SpringBoneTuning::default().wind;
    for sim_time_sec in [0.0, 1.3, 7.9] {
        let force = wind.force_at(sim_time_sec, WorldPosition::new(2.0, 1.0, -3.0));
        assert_eq!(force.length(), 0.0);
    }
}

fn distance_to_segment(point: Vec3, start: Vec3, end: Vec3) -> f32 {
    let along = end - start;
    let length_squared = along.dot(along);
    let share = if length_squared > 1e-12 {
        ((point - start).dot(along) / length_squared).clamp(0.0, 1.0)
    } else {
        0.0
    };
    distance(point, start + along * share)
}

#[test]
fn tails_never_end_inside_a_collider() {
    const HIT_RADIUS: f32 = 0.02;
    const RADIUS: f32 = 0.1;
    let ribbon = ribbon(&Swing {
        hit_radius: HIT_RADIUS,
        ..swing(0.05, 1.2, 0.3)
    });
    let min_clearance_m = |collider: &Collider, collides: bool| {
        let mut springs = with_collider(vec![ribbon.clone()], collider.clone());
        if !collides {
            springs.springs[0].collider_group_indices.clear();
        }
        let mut swinging = Swinging::new(&springs);
        swinging.tuning.wind = SpringBoneWind {
            direction: Vec3::new(0.0, 0.0, 1.0),
            strength: 0.15,
            gust_strength: 0.3,
            ..SpringBoneWind::default()
        };
        assert_eq!(swinging.rig.colliders.len(), 1);
        let mut clearance_m = f32::INFINITY;
        for tick in 0..420 {
            let phase = f64::from(tick) * 0.05;
            swinging.step.entity_position =
                WorldPosition::new(0.08 * phase.sin(), 0.0, 0.05 * (phase * 1.7).cos());
            swinging.tick();
            for tail in [RIBBON_B, RIBBON_C] {
                let tail = swinging.position(tail);
                let gap_m = distance_to_segment(
                    tail,
                    collider.offset,
                    collider.tail.unwrap_or(collider.offset),
                );
                clearance_m = clearance_m.min(gap_m - RADIUS - HIT_RADIUS);
            }
        }
        clearance_m
    };
    let ball = sphere("Root", Vec3::new(0.1, 1.32, 0.0), RADIUS);
    let capsule = Collider {
        offset: Vec3::new(0.1, 1.32, -0.3),
        tail: Some(Vec3::new(0.1, 1.32, 0.3)),
        ..ball.clone()
    };
    for collider in [ball, capsule] {
        assert!(min_clearance_m(&collider, false) < -0.03);
        assert_near(min_clearance_m(&collider, true), 0.0, 1.5e-3);
    }
}

#[test]
fn a_joint_stays_within_its_swing_limit() {
    const MAX_ANGLE_RAD: f32 = 0.35;
    let max_swing_rad = |swinging: &Swinging| {
        [(HEAD, RIBBON_A), (RIBBON_A, RIBBON_B)]
            .map(|(parent, joint)| {
                let to_tail = swinging.local_poses[joint as usize + 1].translation;
                let rest = swinging.model[parent as usize].transform_vector3(to_tail);
                let bone = swinging.position(joint + 1) - swinging.position(joint);
                let cosine = rest.normalize().dot(bone.normalize());
                cosine.clamp(-1.0, 1.0).acos()
            })
            .into_iter()
            .fold(0.0, f32::max)
    };
    let free = only(vec![ribbon(&swing(0.05, 2.0, 0.4))]);
    let mut unlimited = Swinging::new(&free);
    unlimited.run(240);
    assert!(max_swing_rad(&unlimited) > MAX_ANGLE_RAD + 0.3);
    assert_eq!(unlimited.sim.last_angle_clamps, 0);
    assert_eq!(unlimited.sim.last_penetrations, 0);

    let mut limited = free.clone();
    for joint in &mut limited.springs[0].joints {
        joint.swing.max_angle_rad = MAX_ANGLE_RAD;
    }
    let mut clamped = Swinging::new(&limited);
    let mut peak_speed = 0.0_f32;
    for _ in 0..240 {
        clamped.tick();
        assert!(max_swing_rad(&clamped) <= MAX_ANGLE_RAD + 1e-3);
        peak_speed = peak_speed.max(clamped.sim.last_max_angular_speed_rad_per_sec);
    }
    assert!(clamped.sim.last_angle_clamps > 0);
    assert_near(max_swing_rad(&clamped), MAX_ANGLE_RAD, 2e-3);
    assert!(peak_speed > 2.0);
    assert!(clamped.sim.last_max_angular_speed_rad_per_sec < 0.1 * peak_speed);

    let clamps = clamped.sim.last_angle_clamps;
    clamped.step.delta_sec = 0.0;
    clamped.tick();
    assert_eq!(clamped.sim.last_angle_clamps, clamps);

    let mut wide = free.clone();
    wide.springs[0].joints[0].swing.max_angle_rad = 4.0;
    wide.springs[0].joints[1].swing.max_angle_rad = -1.0;
    for joint in &Swinging::new(&wide).rig.sim_joints {
        assert_eq!(joint.swing.max_angle_rad, 0.0);
    }

    let ball = sphere("Root", Vec3::new(0.25, 1.38, 0.0), 0.1);
    let mut pushed = Swinging::new(&with_collider(free.springs, ball));
    pushed.run(120);
    assert!(pushed.sim.last_penetrations > 0);
}

#[test]
fn the_swing_does_not_depend_on_the_number_of_substeps() {
    let springs = only(vec![hair(&Swing {
        max_angle_rad: 0.3,
        ..swing(1.0, 0.0, 0.4)
    })]);
    let peak_lag_and_speed = |substeps: u32| {
        let mut swinging = Swinging::new(&springs);
        swinging.tuning.substeps = substeps;
        swinging.tuning.anchor_inertia_scale = 1.0;
        let (mut peak_lag, mut peak_speed) = (0.0_f32, 0.0_f32);
        let mut previous_lag = None;
        for tick in 0..150 {
            swinging.local(HEAD).rotation = if tick < 90 {
                shaken_head(shake(tick))
            } else {
                Quat::IDENTITY
            };
            swinging.tick();
            peak_lag = peak_lag.max(swinging.max_deviation());
            let lag = swinging.position(HAIR_D) - swinging.rest_position(HAIR_D);
            if let Some(previous) = previous_lag.replace(lag) {
                peak_speed = peak_speed.max(distance(lag, previous) / TICK_SEC);
            }
        }
        assert!(swinging.max_deviation() < 0.01);
        (peak_lag, peak_speed)
    };
    let (lag_of_one, speed_of_one) = peak_lag_and_speed(1);
    assert!(lag_of_one > 0.05);
    for substeps in [2, 4] {
        let (lag, speed) = peak_lag_and_speed(substeps);
        assert_near(lag, lag_of_one, 0.25 * lag_of_one);
        assert!(speed < 1.25 * speed_of_one);
    }
}

#[test]
fn strands_ride_their_anchor_by_the_anchor_inertia_share() {
    let springs = only(vec![hair(&swing(0.2, 0.0, 0.4))]);
    let peak_lag = |tuning_scale: f32, entity_scale: f32| {
        let mut swinging = Swinging::new(&springs);
        assert_eq!(swinging.rig.anchor_joints, [HEAD]);
        let mut joints = swinging.rig.sim_joints.iter();
        assert!(joints.all(|joint| joint.anchor == Some(0)));
        swinging.tuning.anchor_inertia_scale = tuning_scale;
        swinging.step.anchor_inertia_scale = entity_scale;
        let mut peak = 0.0_f32;
        for tick in 0..90 {
            let yaw_rad = shake(tick);
            let head = swinging.local(HEAD);
            head.rotation = shaken_head(yaw_rad);
            head.translation.x = 0.05 * yaw_rad;
            swinging.tick();
            peak = peak.max(swinging.max_deviation());
        }
        peak
    };
    let (full, fifth) = (peak_lag(1.0, 1.0), peak_lag(0.2, 1.0));
    assert!(full > 0.05);
    assert!(fifth > 0.05 * full && fifth < 0.35 * full);
    assert!(peak_lag(0.0, 1.0) < 1e-3);
    assert_near(peak_lag(0.4, 0.5), fifth, 1e-4 * fifth);
}

#[test]
fn the_pull_toward_the_pose_brings_soft_hair_back() {
    let pulled_hair = |pull_toward_pose: f32| {
        only(vec![hair(&Swing {
            pull_toward_pose,
            ..swing(0.0, 0.0, 0.3)
        })])
    };
    let left_after_a_shove = |pull_toward_pose: f32| {
        let mut swinging = Swinging::new(&pulled_hair(pull_toward_pose));
        let mut peak = 0.0_f32;
        for _ in 0..12 {
            swinging.move_by(Vec3::new(0.05, 0.0, 0.02));
            swinging.tick();
            peak = peak.max(swinging.max_deviation());
        }
        assert!(peak > 0.02);
        swinging.run(240);
        swinging.max_deviation()
    };
    assert!(left_after_a_shove(0.0) > 0.01);
    assert!(left_after_a_shove(0.1) < 1e-3);
    for (pull, expected) in [(4.0, 1.0), (-1.0, 0.0)] {
        let rig = Swinging::new(&pulled_hair(pull)).rig;
        assert_eq!(rig.sim_joints[0].swing.pull_toward_pose, expected);
    }
}

#[test]
fn a_strand_takes_its_linked_neighbor_along_when_a_leg_pushes_it() {
    const RADIUS: f32 = 0.05;
    let center = Vec3::new(0.0, 1.45, -0.13);
    // The distance of the touched strand to the leg, and the swing of the one next to it.
    let push = |linked: bool, max_angle_rad: f32| {
        let still = swing(1.0, 0.0, 0.5);
        let mut springs = vec![hair(&still), ribbon(&still)];
        springs[0].joints[0].swing.max_angle_rad = max_angle_rad;
        if linked {
            springs[0].joints[0].side_joint_names = vec!["RibA".to_owned()];
            springs[1].joints[0].side_joint_names = vec!["HairA".to_owned(), "Missing".to_owned()];
        }
        let leg = sphere("Root", center, RADIUS);
        let mut swinging = Swinging::new(&with_collider(springs, leg));
        swinging.run(120);
        assert!(swinging.deviation(HAIR_B) < 0.15 * 3.0 * max_angle_rad + 1e-5);
        let distance_m = distance(swinging.position(HAIR_B), center);
        (distance_m, swinging.deviation(RIBBON_B))
    };
    let (loose_distance_m, loose_neighbor_m) = push(false, 0.02);
    let (linked_distance_m, linked_neighbor_m) = push(true, 0.02);
    assert!(loose_distance_m < RADIUS - 0.005);
    assert!(linked_distance_m < RADIUS - 0.005);
    assert!(push(true, 0.2).0 > RADIUS - 0.001);
    assert!(loose_neighbor_m < 1e-4);
    assert!(linked_neighbor_m > 0.002);
}

#[test]
fn a_leg_that_moves_into_the_top_of_a_strand_does_not_throw_the_strand_up() {
    let springs = vec![hair(&swing(0.9, 0.06, 0.45))];
    let leg = sphere("RibA", Vec3::ZERO, 0.07);
    let mut swinging = Swinging::new(&with_collider(springs, leg));
    swinging.local(RIBBON_A).translation = Vec3::new(0.02, 0.07, -0.07);
    let mut last_tail = Vec3::ZERO;
    for tick in 0..240 {
        swinging.tick();
        let tail = swinging.position(HAIR_B);
        assert!(tail.y < swinging.position(HAIR_A).y, "tick {tick}");
        assert!(
            tick <= 120 || distance(tail, last_tail) < 1e-3,
            "tick {tick}"
        );
        last_tail = tail;
    }
}

#[test]
fn a_strand_moves_along_with_a_body_part_that_comes_closer_than_in_the_bind_pose() {
    const RADIUS: f32 = 0.1;
    let offset = Vec3::new(0.01, -0.2, -0.1);
    let distance_to_body_m = |body_follow_fraction: f32| {
        let springs = vec![hair(&Swing {
            max_angle_rad: 0.01,
            ..swing(1.0, 0.0, 0.5)
        })];
        // The ribbon is not simulated here, so its animated pose moves the sphere.
        let thigh = sphere("RibA", offset, RADIUS);
        let mut swinging = Swinging::new(&with_collider(springs, thigh));
        swinging.tuning.body_follow_fraction = body_follow_fraction;
        for tick in 0..60_u8 {
            swinging.local(RIBBON_A).translation.x = 0.1 - 0.001 * f32::from(tick);
            swinging.tick();
        }
        distance(
            swinging.position(HAIR_C),
            swinging.position(RIBBON_A) + offset,
        )
    };
    assert!(distance_to_body_m(0.0) < RADIUS - 0.02);
    assert!(distance_to_body_m(1.0) > RADIUS - 0.005);
}

#[test]
fn linked_strands_stay_together_when_a_leg_comes_close_to_one_of_them() {
    let still = swing(1.0, 0.0, 0.5);
    let mut springs = vec![hair(&still), ribbon(&still)];
    springs[0].joints[0].side_joint_names = vec!["RibA".to_owned()];
    springs[1].joints[0].side_joint_names = vec!["HairA".to_owned()];
    let leg = sphere("Leg", Vec3::ZERO, 0.15);
    let mut swinging = Swinging::new(&with_collider(springs, leg));
    for tick in 0..120_u8 {
        swinging.local(LEG).translation.z = -0.35 + 0.003 * f32::from(tick.min(60));
        swinging.tick();
    }
    let pushed_m = |joint: u32| swinging.position(joint).z - swinging.rest_position(joint).z;
    assert!(pushed_m(HAIR_B) > 0.05);
    assert!(pushed_m(RIBBON_B) > 0.6 * pushed_m(HAIR_B));
}

/// An MMD thigh holds the skirt around it in the bind pose already.
#[test]
fn a_collider_pushes_only_where_it_goes_deeper_than_in_the_bind_pose() {
    let springs = vec![hair(&swing(1.0, 0.0, 0.5))];
    let body = sphere("RibA", Vec3::new(-0.1, -0.4, -0.04), 0.1);
    let mut swinging = Swinging::new(&with_collider(springs, body));
    let last = swinging.rig.sim_joints.last().unwrap();
    assert_eq!(last.collider_refs.len(), 1);
    assert_near(last.collider_refs[0].allowance, 0.1 - 0.0781, 1e-3);
    swinging.run(30);
    assert!(swinging.max_deviation() < 1e-4);
    swinging.local(RIBBON_A).translation.z -= 0.05;
    swinging.run(30);
    assert!((0.01..0.1).contains(&swinging.max_deviation()));
}

fn rigid_hair(gravity_power: f32) -> Spring {
    hair(&Swing {
        turns_with_parent: true,
        ..swing(1.0, gravity_power, 0.5)
    })
}

/// Such as a strip of an MMD skirt on locked joints.
#[test]
fn a_strand_of_rigid_joints_moves_only_for_colliders() {
    let offset = Vec3::new(-0.1, -0.35, -0.25); // 0.15 m behind the tip of the hair
    let body = sphere("RibA", offset, 0.05);
    let mut swinging = Swinging::new(&with_collider(vec![rigid_hair(1.0)], body));
    assert_eq!(swinging.rig.sim_joints.len(), 1);
    assert!(swinging.rig.sim_joints[0].turns_as_rod);
    assert_eq!(swinging.rig.sim_joints[0].tail_path.len(), 3);
    swinging.run(20);
    assert!(swinging.max_deviation() < 1e-5);

    swinging.local(RIBBON_A).translation.z += 0.14;
    swinging.tick();
    let center = swinging.position(RIBBON_A) + offset;
    assert!(distance(swinging.position(HAIR_D), center) > 0.05 - 1e-4);
    assert!(swinging.max_deviation() > 0.02);

    swinging.local(RIBBON_A).translation.z -= 0.14;
    swinging.tick();
    assert!(swinging.max_deviation() < 1e-5);
}

#[test]
fn a_rigid_strand_collides_along_its_length_and_carries_its_colliders() {
    let body_offset = Vec3::new(-0.1, -0.125, -0.2); // 0.1 m behind the middle of the strand
    let tip_offset = Vec3::new(0.4, 0.35, 0.1); // at the tip of the ribbon
    let mut hair = rigid_hair(1.0);
    hair.collider_group_indices = vec![0, 1];
    let mut ribbon = spring(&["RibB", "RibC"], &swing(1.0, 0.0, 0.5));
    ribbon.collider_group_indices = vec![1];
    let mut swinging = Swinging::new(&SpringBoneSet {
        colliders: vec![
            sphere("RibA", body_offset, 0.05),
            sphere("HairD", tip_offset, 0.02),
        ],
        collider_groups: vec![group(0), group(1)],
        springs: vec![hair, ribbon],
    });
    let [rod, ribbon] = &swinging.rig.sim_joints[..] else {
        panic!("two simulated joints");
    };
    assert!(rod.turns_as_rod);
    assert_eq!(rod.driven_colliders, [1]);
    assert_eq!(rod.collider_refs.len(), 1);
    assert_eq!(ribbon.collider_refs.len(), 1);
    swinging.run(10);
    assert!(swinging.max_deviation() < 1e-5);

    swinging.local(RIBBON_A).translation.z += 0.08;
    swinging.tick();
    let center = swinging.position(RIBBON_A) + body_offset;
    let (top, tip) = (swinging.position(HAIR_B), swinging.position(HAIR_D));
    assert!(distance_to_segment(center, top, tip) > 0.05 - 1e-3);
    assert!(swinging.deviation(HAIR_D) > 0.02);
}

#[test]
fn rigid_joints_swing_with_the_joint_above_them() {
    let mut sideways = hair(&Swing {
        gravity_direction: Vec3::X,
        ..swing(0.05, 2.0, 0.4)
    });
    sideways.joints[1].swing.turns_with_parent = true;
    sideways.joints[2].swing.turns_with_parent = true;
    let mut swinging = Swinging::new(&only(vec![sideways.clone()]));
    assert_eq!(swinging.rig.chain_count, 1);
    assert_eq!(swinging.rig.sim_joints.len(), 1);
    assert_eq!(swinging.rig.sim_joints[0].joint, HAIR_A);
    assert_eq!(swinging.rig.sim_joints[0].tail_path.len(), 3);
    swinging.run(120);
    assert!(swinging.position(HAIR_D).x - swinging.rest_position(HAIR_D).x > 0.2);
    let bone = |from: u32, to: u32| (swinging.position(to) - swinging.position(from)).normalize();
    assert!(bone(HAIR_B, HAIR_C).dot(bone(HAIR_C, HAIR_D)) > 0.99999);

    for joint in &mut sideways.joints {
        joint.swing.turns_with_parent = true;
    }
    let mut frozen = Swinging::new(&only(vec![sideways]));
    assert!(frozen.rig.sim_joints.is_empty());
    assert_eq!(frozen.rig.chain_count, 0);
    frozen.tick();
    assert!(frozen.max_deviation() < 1e-6);

    let mut virtual_end = hair(&swing(0.05, 2.0, 0.4));
    virtual_end.joints[3].swing.turns_with_parent = true;
    virtual_end.end_tail_local_offset = Vec3::new(0.0, -0.1, 0.0);
    let rig = Swinging::new(&only(vec![virtual_end])).rig;
    assert_eq!(rig.sim_joints.len(), 3);
    assert_eq!(rig.sim_joints[2].tail_path, [HAIR_D]);
    assert_near(rig.sim_joints[2].virtual_tail.y, -0.1, 1e-6);
}

fn limp_hair() -> SpringBoneSet {
    only(vec![hair(&swing(0.0, 0.0, 1.0))])
}

#[test]
fn a_fast_move_of_the_entity_is_carried_beyond_the_inertia_clamp() {
    let lag_after_move_m = |clamp_m: f32, move_m: f32| {
        let mut swinging = Swinging::new(&limp_hair());
        swinging.tuning.substeps = 1;
        swinging.tuning.inertia_clamp_speed_mps = clamp_m / TICK_SEC;
        swinging.tick();
        swinging.move_by(Vec3::X * move_m);
        swinging.tick();
        assert_eq!(swinging.sim.reset_count, 0);
        swinging.rest_position(HAIR_B).x - swinging.position(HAIR_B).x
    };
    assert!((0.008..=0.0101).contains(&lag_after_move_m(0.25, 0.01)));
    assert!((0.015..=0.0201).contains(&lag_after_move_m(0.02, 0.12)));
    assert!(lag_after_move_m(1.0, 0.12) > 0.08);

    let mut turning = Swinging::new(&limp_hair());
    turning.tuning.substeps = 1;
    turning.tuning.inertia_clamp_turn_rate_deg_per_sec = 5.0 / TICK_SEC;
    turning.tick();
    turning.step.entity_rotation = Quat::from_axis_angle(Vec3::Y, 120_f32.to_radians());
    turning.tick();
    assert!((0.002..0.02).contains(&turning.deviation(HAIR_B)));
}

#[test]
fn a_fall_does_not_turn_a_hanging_strand_upside_down() {
    let mut swinging = Swinging::new(&only(vec![hair(&swing(0.5, 0.0, 0.05))]));
    let mut fall_mps = 0.0;
    for _ in 0..60 {
        fall_mps += 9.81 * TICK_SEC;
        swinging.move_by(Vec3::new(0.3, -fall_mps, 0.0) * TICK_SEC);
        swinging.tick();
        let direction = swinging.position(HAIR_D) - swinging.position(HAIR_A);
        assert!(direction.angle_between(Vec3::NEG_Y).to_degrees() < 45.0);
    }
}

#[test]
fn a_reset_puts_the_strands_back_on_the_pose() {
    let mut swinging = Swinging::new(&limp_hair());
    swinging.tick();
    for reset in 1..=2 {
        swinging.move_by(Vec3::new(0.05, 0.0, 0.0));
        swinging.tick();
        assert!(swinging.max_deviation() > 0.01);
        swinging.move_by(Vec3::new(500.0, 20.0, -300.0));
        swinging.sim.reset();
        swinging.tick();
        assert_eq!(swinging.sim.reset_count, reset);
        assert!(swinging.sim.initialized);
        assert!(swinging.max_deviation() < 1e-6);
    }
}

#[test]
fn a_character_that_is_posed_less_often_catches_up_with_a_bounded_number_of_substeps() {
    let mut swinging = Swinging::new(&limp_hair());
    let substeps_of = |swinging: &mut Swinging, ticks: f32| {
        swinging.step.delta_sec = ticks * TICK_SEC;
        swinging.tick();
        swinging.sim.last_substeps
    };
    assert_eq!(substeps_of(&mut swinging, 1.0), 2);
    assert_eq!(substeps_of(&mut swinging, 4.0), 8);
    assert_eq!(substeps_of(&mut swinging, 30.0), 8);
    swinging.move_by(Vec3::new(0.04, 0.0, 0.0));
    assert_eq!(substeps_of(&mut swinging, 1.0), 2);
    assert!(swinging.max_deviation() > 0.01);
    let swung = swinging.position(HAIR_D);
    assert_eq!(substeps_of(&mut swinging, 0.0), 0);
    assert!(distance(swinging.position(HAIR_D), swung) < 1e-6);
}

#[test]
fn a_step_without_time_never_changes_later_ticks() {
    let springs = only(vec![hair(&swing(0.2, 0.5, 0.1))]);
    let (mut plain, mut captured) = (Swinging::new(&springs), Swinging::new(&springs));
    captured.step.delta_sec = 0.0;
    captured.tick();
    assert!(!captured.sim.initialized);
    for frame in 0..30 {
        for swinging in [&mut plain, &mut captured] {
            swinging.move_by(Vec3::new(0.01, 0.0, 0.0));
        }
        if frame % 3 == 0 {
            captured.step.delta_sec = 0.0;
            captured.tick();
        }
        captured.step.delta_sec = TICK_SEC;
        plain.tick();
        captured.tick();
        assert_eq!(plain.model, captured.model, "frame {frame}");
    }
    assert!(plain.max_deviation() > 0.001);
    let model = plain.model.clone();
    plain.step.delta_sec = 0.0;
    plain.tick();
    assert_eq!(plain.model, model);
}

#[test]
fn the_tuning_is_patched_by_the_names_of_its_fields() {
    let mut world = World::new(1);
    world.register_tuning::<SpringBoneTuning>(TuningOwner::Engine);
    let patch = json_object! {
        "Substeps": 4,
        "Wind.Strength": 0.8,
        "Wind.Direction": vec![0.0, 0.0, -1.0],
    };
    world.patch_tuning("spring_bone", &patch).unwrap();
    let tuning = world.resource::<SpringBoneTuning>().unwrap();
    assert_eq!(tuning.substeps, 4);
    assert_eq!(tuning.wind.strength, 0.8);
    assert_eq!(tuning.wind.direction, Vec3::NEG_Z);
}

//! Ragdolls fall, lie still, get up and end. Those that need the animation are tested with it.

use std::f32::consts::PI;

use plana_core::json::Json;
use plana_core::math::{Quat, Vec2, Vec3, yaw_forward, yaw_rad_of};
use plana_physics::character::{
    CharacterMoveInput, CharacterMovementRuntime, CharacterMovementState,
};
use plana_physics::components::{Collider, RigidBody};
use plana_physics::physics_world::PhysicsWorld;
use plana_physics::ragdoll::{LIMB_COUNT, Ragdoll, RagdollRuntime, RagdollStart, RagdollState};
use plana_physics::requests::{
    BodyBuoyancyRequest, BodyImpulseRequest, CharacterLaunchRequest, RagdollRecoverRequest,
    TeleportRequest,
};
use plana_world::components::Transform;
use plana_world::entity::{EntityId, EntityRef};

use crate::{Stage, assert_near, ball_of, box_of, place};

const LOWER_LIMBS: [usize; 4] = [4, 6, 8, 10];

/// A character that can fall, on a wide floor.
struct Fall {
    stage: Stage,
    hero: EntityId,
}

impl Fall {
    fn new() -> Self {
        let mut stage = Stage::new();
        stage.spawn([0.0, -0.5, 0.0], box_of([100.0, 0.5, 100.0]));
        let hero = stage.spawn_character([0.0; 3]);
        stage.world.insert(hero, Ragdoll::default());
        stage.step(2);
        Self { stage, hero }
    }

    fn start(&mut self, impulse_ns: Vec3) {
        let transform = self.stage.world.expect::<Transform>(self.hero).clone();
        let ragdoll = self.stage.world.expect::<Ragdoll>(self.hero).clone();
        let start = RagdollStart {
            entity: self.hero,
            transform: &transform,
            ragdoll: &ragdoll,
            avatar: None,
            model_matrices: &[],
            velocity_mps: self.character().velocity_mps,
            impulse_ns,
        };
        let physics = self.stage.world.resource_mut::<PhysicsWorld>();
        physics.unwrap().start_ragdoll(&start);
    }

    fn edit(&mut self, edit: impl FnOnce(&mut Ragdoll)) {
        edit(self.stage.world.get_mut::<Ragdoll>(self.hero).unwrap());
    }
    fn target(&self) -> EntityRef {
        self.stage.world.entities().make_ref(self.hero)
    }
    fn run(&self) -> &RagdollRuntime {
        self.stage.world.expect(self.hero)
    }
    fn character(&self) -> &CharacterMovementRuntime {
        self.stage.world.expect(self.hero)
    }
    fn limb_count(&self) -> usize {
        let physics = self.stage.physics();
        physics.world().ragdoll_limb_poses(self.hero).len()
    }
    fn pelvis_height_m(&self) -> f64 {
        self.limb_height_m(0)
    }
    fn limb_height_m(&self, limb: usize) -> f64 {
        let physics = self.stage.physics();
        physics.world().ragdoll_limb_poses(self.hero)[limb]
            .position
            .y
    }
    /// How a limb is turned from the limb before it.
    fn turn_in_parent(&self, limb: usize) -> Quat {
        let physics = self.stage.physics();
        let poses = physics.world().ragdoll_limb_poses(self.hero);
        poses[limb - 1].rotation.inverse() * poses[limb].rotation
    }
    fn facing(&self) -> Vec3 {
        let transform = self.stage.world.expect::<Transform>(self.hero);
        transform.rotation * Vec3::NEG_Z
    }
    /// Until the ragdoll gets up, which it does with this state.
    fn wait_for_recovery(&mut self) -> RagdollState {
        for _ in 0..400 {
            self.stage.step(1);
            if self.run().is_recovering() {
                return self.run().state;
            }
        }
        panic!("the ragdoll never settled");
    }
}

fn angle_deg(from: Quat, to: Quat) -> f32 {
    let turned = from.inverse() * to;
    2.0 * turned.w.abs().min(1.0).acos().to_degrees()
}

#[test]
fn elbows_and_knees_bend_only_their_way_and_the_body_gets_up_from_the_side_it_lies_on() {
    let limits = Ragdoll::default();
    let bends = [
        (4, Vec3::NEG_Y, limits.elbow_max_bend_deg.0),
        (6, Vec3::Y, limits.elbow_max_bend_deg.0),
        (8, Vec3::NEG_X, limits.knee_max_bend_deg.0),
        (10, Vec3::NEG_X, limits.knee_max_bend_deg.0),
    ];
    let pushes = [
        (-1.0, RagdollState::GettingUpFaceDown),
        (1.0, RagdollState::GettingUpFaceUp),
    ];
    for (push, side) in pushes {
        let mut fall = Fall::new();
        fall.start(Vec3::new(0.0, 20.0, 260.0 * push));
        let mut off_hinge_deg = [0.0_f32; 4];
        let mut past_limit_deg = [0.0_f32; 4];
        while fall.limb_count() > 0 {
            for (index, (limb, hinge, max_bend_deg)) in bends.into_iter().enumerate() {
                let turn = fall.turn_in_parent(limb);
                let along = turn.x * hinge.x + turn.y * hinge.y + turn.z * hinge.z;
                let bend_deg = 2.0 * along.atan2(turn.w).to_degrees();
                let bend_deg = (bend_deg + 180.0).rem_euclid(360.0) - 180.0;
                let bent = Quat::from_axis_angle(hinge, bend_deg.to_radians());
                let past = (limits.hinge_min_angle_deg.0 - bend_deg).max(bend_deg - max_bend_deg);
                past_limit_deg[index] = past_limit_deg[index].max(past);
                off_hinge_deg[index] = off_hinge_deg[index].max(angle_deg(bent, turn));
            }
            fall.stage.step(1);
            assert!(fall.run().active_elapsed_sec < 10.0, "it never settled");
        }
        assert!(
            past_limit_deg.iter().all(|past| *past < 15.0),
            "{past_limit_deg:?}"
        );
        assert!(
            off_hinge_deg.iter().all(|off| *off < 12.0),
            "{off_hinge_deg:?}"
        );
        assert_eq!(fall.run().state, side);
        assert!(
            fall.facing().z < -0.7,
            "it gets up facing {:?}",
            fall.facing()
        );
    }
}

#[test]
fn joints_swing_loosely_and_a_new_friction_reaches_a_falling_ragdoll() {
    let largest_bend_deg = |stiffens: bool| {
        let mut fall = Fall::new();
        fall.start(Vec3::new(0.0, 0.0, 100.0));
        fall.stage.step(4);
        if stiffens {
            fall.edit(|ragdoll| ragdoll.joint_max_friction_torque_nm = 10_000.0);
        }
        fall.stage.step(2);
        let start = LOWER_LIMBS.map(|limb| fall.turn_in_parent(limb));
        let mut largest = 0.0_f32;
        for _ in 0..60 {
            fall.stage.step(1);
            for (start, limb) in start.into_iter().zip(LOWER_LIMBS) {
                largest = largest.max(angle_deg(start, fall.turn_in_parent(limb)));
            }
        }
        largest
    };
    let (loose, stiff) = (largest_bend_deg(false), largest_bend_deg(true));
    assert!(loose > 60.0, "{loose}");
    assert!(stiff < 25.0, "{stiff}");
}

#[test]
fn a_ragdoll_settles_and_its_character_stands_again() {
    let mut fall = Fall::new();
    fall.edit(|ragdoll| {
        ragdoll.min_active_duration_sec = 0.35;
        ragdoll.settle_required_duration_sec = 0.30;
        ragdoll.get_up_duration_sec = 0.45;
    });
    fall.start(Vec3::new(0.0, 200.0, -600.0));
    fall.stage.step(1);
    assert_eq!(fall.run().state, RagdollState::ActivePhysics);
    assert_eq!(fall.limb_count(), LIMB_COUNT);
    assert_eq!(fall.character().state, CharacterMovementState::Ragdoll);
    assert!(fall.run().current_bounds_radius_m >= 0.45);
    let physics = fall.stage.physics();
    assert_eq!(physics.world().body_bounds(fall.hero).count(), LIMB_COUNT);

    fall.wait_for_recovery();
    assert_eq!(fall.limb_count(), 0);
    let mut ticks = 0;
    while fall.run().is_recovering() {
        let state = fall.character().state;
        assert_eq!(state, CharacterMovementState::RecoveringFromRagdoll);
        fall.stage.step(1);
        ticks += 1;
    }
    assert_near(f64::from(ticks) / 60.0, 0.45, 1.5 / 60.0);
    assert_eq!(fall.run().state, RagdollState::Inactive);
    assert_eq!(fall.character().state, CharacterMovementState::Grounded);
    assert_near(fall.stage.position(fall.hero).y, 0.0, 0.01);
}

#[test]
fn a_ragdoll_gets_up_when_asked() {
    let mut fall = Fall::new();
    fall.start(Vec3::ZERO);
    fall.stage.step(4);
    let target = fall.target();
    (fall.stage.world).send_request(RagdollRecoverRequest { target });
    fall.stage.hold(1);
    assert!(fall.run().is_physics_active(), "it got up in a pause");
    fall.stage.step(1);
    assert!(fall.run().is_recovering());
    fall.stage.world.remove::<Ragdoll>(fall.hero);
    fall.stage.step(2);
    assert_eq!(fall.character().state, CharacterMovementState::Grounded);
}

#[test]
fn a_body_under_a_table_stays_on_the_floor_and_cannot_jump() {
    let mut fall = Fall::new();
    fall.edit(|ragdoll| ragdoll.auto_recover_when_settled = false);
    fall.start(Vec3::new(0.0, 0.0, 100.0));
    fall.stage.step(90);
    let lying_m = fall.pelvis_height_m();
    assert!(lying_m < 0.5);
    let settled_sec = fall.run().settled_elapsed_sec;
    fall.stage.hold(1);
    assert_eq!(fall.run().settled_elapsed_sec, settled_sec);

    let launch = CharacterLaunchRequest {
        target: fall.target(),
        velocity_mps: Vec3::new(0.0, 8.0, 0.0),
        keep_horizontal: false,
    };
    fall.stage.world.send_request(launch);
    fall.stage.step(5);
    assert!(fall.pelvis_height_m() < lying_m + 0.05);
    assert_eq!(fall.character().state, CharacterMovementState::Ragdoll);

    let at = fall.stage.position(fall.hero);
    fall.stage
        .spawn([at.x, 0.7, at.z], box_of([1.0, 0.02, 1.0]));
    fall.stage.step(2);
    assert!(fall.stage.position(fall.hero).y < 0.1);
}

#[test]
fn a_ragdoll_takes_changes_and_ends_with_its_component() {
    let mut fall = Fall::new();
    let body_count = fall.stage.physics().world().total_body_count();
    fall.start(Vec3::new(-120.0, 90.0, -180.0));
    fall.stage.step(3);
    fall.edit(|ragdoll| {
        ragdoll.linear_damping_per_sec = 0.65;
        ragdoll.total_mass_kg = 88.0;
    });
    fall.stage.step(1);
    assert!(fall.run().is_physics_active());
    fall.edit(|ragdoll| ragdoll.enabled = false);
    fall.stage.step(2);
    assert_eq!(fall.limb_count(), 0);
    assert_eq!(fall.run().state, RagdollState::Inactive);
    assert_ne!(fall.character().state, CharacterMovementState::Ragdoll);

    fall.edit(|ragdoll| ragdoll.enabled = true);
    fall.start(Vec3::ZERO);
    fall.stage.step(2);
    assert_eq!(fall.limb_count(), LIMB_COUNT);
    fall.stage.world.remove::<Ragdoll>(fall.hero);
    fall.stage.step(2);
    assert_eq!(fall.limb_count(), 0);
    assert_ne!(fall.character().state, CharacterMovementState::Ragdoll);
    let left = fall.stage.physics().world().total_body_count();
    assert_eq!(left, body_count);
}

#[test]
fn a_limb_that_tips_over_late_does_not_keep_a_lying_ragdoll_from_settling() {
    for shove in 0..12 {
        let mut fall = Fall::new();
        fall.edit(|ragdoll| ragdoll.auto_recover_when_settled = false);
        let direction = yaw_forward(shove as f32 * PI / 6.0);
        fall.start(direction * 600.0 + Vec3::Y * 200.0);
        fall.stage.step(60);
        for _ in 0..180 {
            fall.stage.step(1);
            if fall.run().max_limb_linear_speed_mps < 0.1 {
                assert!(fall.run().settled_elapsed_sec > 0.0, "shove {shove}");
            }
        }
        let settled_sec = fall.run().settled_elapsed_sec;
        assert!(
            settled_sec > Ragdoll::default().settle_required_duration_sec,
            "shove {shove}"
        );
    }
}

#[test]
fn a_push_moves_the_whole_body_and_does_not_spin_it() {
    let mut fall = Fall::new();
    fall.start(Vec3::ZERO);
    fall.stage.step(1);
    let push = BodyImpulseRequest {
        target: fall.target(),
        impulse_ns: Vec3::new(300.0, 0.0, 0.0),
    };
    fall.stage.world.send_request(push);
    fall.stage.step(1);
    assert_near(fall.character().velocity_mps.x.into(), 4.0, 0.2);
    let physics = fall.stage.physics();
    for limb in physics.world().body_bounds(fall.hero) {
        assert_near(limb.linear_velocity_mps.x.into(), 4.0, 1.5);
    }
}

#[test]
fn a_fast_ragdoll_does_not_fall_through_a_thin_floor() {
    let mut stage = Stage::new();
    stage.spawn([0.0, -0.01, 0.0], box_of([20.0, 0.01, 20.0]));
    let hero = stage.spawn_character([0.0, 20.0, 0.0]);
    stage.world.insert(hero, Ragdoll::default());
    let mut fall = Fall { stage, hero };
    fall.edit(|ragdoll| ragdoll.auto_recover_when_settled = false);
    fall.stage.step(1);
    fall.start(Vec3::new(0.0, -75.0 * 40.0, 0.0));
    fall.stage.step(180);
    for limb in 0..LIMB_COUNT {
        assert!(fall.limb_height_m(limb) > -0.01, "limb {limb} fell through");
    }
}

#[test]
fn a_ragdoll_replays_the_same_from_a_snapshot() {
    let mut fall = Fall::new();
    fall.start(Vec3::new(100.0, 0.0, 200.0));
    fall.stage.step(20);
    let saved = fall.stage.world.capture_snapshot().unwrap();
    let play_on = |fall: &mut Fall| {
        fall.stage.step(200);
        let transform = fall.stage.world.expect::<Transform>(fall.hero).clone();
        (transform, fall.run().state, fall.run().settled_elapsed_sec)
    };
    let first = play_on(&mut fall);
    fall.stage.world.restore_snapshot(&saved).unwrap();
    assert_eq!(play_on(&mut fall), first);
}

fn water_at(stage: &Stage, entity: EntityId, level_m: f64) -> BodyBuoyancyRequest {
    BodyBuoyancyRequest {
        target: stage.world.entities().make_ref(entity),
        water_surface: place([0.0, level_m, 0.0]),
        water_normal: Vec3::Y,
        water_velocity_mps: Vec3::ZERO,
        water_has_waves: false,
    }
}

/// Steps with water that reaches up to a level.
fn step_in_water(stage: &mut Stage, entity: EntityId, level_m: f64, ticks: usize) {
    for _ in 0..ticks {
        let water = water_at(stage, entity, level_m);
        stage.world.send_request(water);
        stage.step(1);
    }
}

#[test]
fn a_body_floats_as_deep_as_it_is_heavy_and_comes_to_rest() {
    for (mass_kg, bottom_m) in [(250.0, 9.75), (750.0, 9.25)] {
        let mut stage = Stage::new();
        let body = RigidBody {
            mass_kg,
            ..RigidBody::default()
        };
        let raft = stage.spawn_body([0.0, 11.0, 0.0], Collider::default(), body);
        step_in_water(&mut stage, raft, 10.0, 1200);
        assert_near(stage.position(raft).y - 0.5, bottom_m, 0.02);
        assert!(!stage.physics().world().is_body_active(raft));
    }
    let mut stage = Stage::new();
    stage.floor();
    let stone = RigidBody {
        mass_kg: 2600.0,
        ..RigidBody::default()
    };
    let stone = stage.spawn_body([0.0, 3.0, 0.0], Collider::default(), stone);
    step_in_water(&mut stage, stone, 10.0, 600);
    assert_near(stage.position(stone).y, 0.5, 0.01);
}

#[test]
fn a_body_drifts_with_the_current_and_falls_once_the_water_is_gone() {
    let mut stage = Stage::new();
    let body = RigidBody {
        mass_kg: 500.0,
        linear_damping_per_sec: 0.0,
        ..RigidBody::default()
    };
    let raft = stage.spawn_body([0.0, 10.0, 0.0], Collider::default(), body);
    for _ in 0..600 {
        let water = BodyBuoyancyRequest {
            water_velocity_mps: Vec3::new(1.5, 0.0, 0.0),
            ..water_at(&stage, raft, 10.0)
        };
        stage.world.send_request(water);
        stage.step(1);
    }
    let speed_mps = stage.physics().world().linear_velocity(raft).x;
    assert_near(speed_mps.into(), 1.5, 0.05);
    let height_m = stage.position(raft).y;
    stage.step(30);
    assert_near(height_m - stage.position(raft).y, 1.2, 0.1);
}

fn of_mass(mass_kg: f32) -> RigidBody {
    RigidBody {
        mass_kg,
        ..RigidBody::default()
    }
}

#[test]
fn sleeping_float_falls_when_the_water_is_gone() {
    let mut stage = Stage::new();
    let raft = stage.spawn_body([0.0, 10.0, 0.0], Collider::default(), of_mass(500.0));
    step_in_water(&mut stage, raft, 10.0, 1200);
    assert!(!stage.physics().world().is_body_active(raft));
    assert_near(stage.position(raft).y, 10.0, 0.05);
    stage.step(60);
    let y = stage.position(raft).y;
    assert!(y < 9.0, "it hangs in the air at {y}");
}

#[test]
fn beach_ball_let_go_under_water_does_not_fly_away() {
    let mut stage = Stage::new();
    let ball = of_mass(0.1);
    let ball = stage.spawn_body([0.0, 8.0, 0.0], ball_of(0.2), ball);
    let mut highest_m = f64::MIN;
    for _ in 0..1200 {
        step_in_water(&mut stage, ball, 10.0, 1);
        highest_m = highest_m.max(stage.position(ball).y - 10.0);
    }
    assert!(highest_m > 0.0, "it did not come up");
    assert!(highest_m < 5.0, "it flew {highest_m} m high");
}

#[test]
fn light_ball_comes_to_rest_on_still_water() {
    let mut stage = Stage::new();
    let ball = stage.spawn_body([0.0, 11.0, 0.0], ball_of(0.3), of_mass(1.0));
    step_in_water(&mut stage, ball, 10.0, 1200);
    let (mut lowest_m, mut highest_m) = (f64::MAX, f64::MIN);
    for _ in 0..300 {
        step_in_water(&mut stage, ball, 10.0, 1);
        lowest_m = lowest_m.min(stage.position(ball).y);
        highest_m = highest_m.max(stage.position(ball).y);
    }
    let bounce_m = highest_m - lowest_m;
    assert!(
        bounce_m < 0.05,
        "after 20 s it still bounces by {bounce_m} m"
    );
}

#[test]
fn a_ragdoll_floats() {
    let mut fall = Fall::new();
    let teleport = TeleportRequest {
        target: fall.target(),
        position: place([0.0, 9.0, 0.0]),
        rotation: Quat::IDENTITY,
    };
    fall.stage.world.send_request(teleport);
    fall.stage.step(1);
    fall.start(Vec3::ZERO);
    step_in_water(&mut fall.stage, fall.hero, 10.0, 600);
    assert_near(fall.pelvis_height_m(), 10.0, 0.4);
    assert!(yaw_rad_of(fall.facing()).is_finite());
}

#[test]
fn the_limbs_of_a_ragdoll_stop_a_walker_only_when_their_layer_says_so() {
    let walked_m = |collides_with: &[u8]| {
        let mut fall = Fall::new();
        fall.edit(|ragdoll| ragdoll.auto_recover_when_settled = false);
        fall.start(Vec3::ZERO);
        fall.stage.step(120);
        let layers = [
            br#"{"layers": {"ragdoll": {"collides_with": ["#,
            collides_with,
            b"]}}}",
        ];
        let layers = Json::parse(&layers.concat()).unwrap();
        let world = &mut fall.stage.world;
        world.patch_tuning("physics_layers", &layers).unwrap();
        let hip = fall.stage.physics().world().ragdoll_limb_poses(fall.hero)[0].position;
        let walker = fall.stage.spawn_character([hip.x, 0.0, hip.z + 2.0]);
        let input = fall.stage.world.get_mut::<CharacterMoveInput>(walker);
        let input = input.unwrap();
        input.move_input = Vec2::new(0.0, 1.0);
        input.move_speed_mps = 1.5;
        let start = fall.stage.position(walker);
        let mut highest_m = 0.0_f64;
        for _ in 0..160 {
            fall.stage.step(1);
            highest_m = highest_m.max(fall.stage.position(walker).y);
        }
        (start.z - fall.stage.position(walker).z, highest_m)
    };
    let (through_m, rise_m) = walked_m(br#""default", "ragdoll""#);
    assert!(
        through_m > 3.5 && rise_m < 0.02,
        "{through_m} m, up {rise_m} m"
    );
    let (blocked_m, rise_m) = walked_m(br#""default", "ragdoll", "character""#);
    assert!(
        blocked_m < 3.0 || rise_m > 0.05,
        "{blocked_m} m, up {rise_m} m"
    );
}

#[test]
fn layers_changed_again_after_a_restore_apply_to_the_limbs_it_put_back() {
    let mut fall = Fall::new();
    let collide_with = |fall: &mut Fall, layers: &str| {
        let layers = format!(r#"{{"layers": {{"ragdoll": {{"collides_with": [{layers}]}}}}}}"#);
        let layers = Json::parse(layers.as_bytes()).unwrap();
        let world = &mut fall.stage.world;
        world.patch_tuning("physics_layers", &layers).unwrap();
    };
    collide_with(&mut fall, "");
    fall.start(Vec3::ZERO);
    fall.stage.step(2);
    let saved = fall.stage.world.capture_snapshot().unwrap();
    collide_with(&mut fall, r#""default""#);
    fall.stage.step(1);
    fall.stage.world.restore_snapshot(&saved).unwrap();
    collide_with(&mut fall, r#""default""#);
    fall.stage.step(60);
    let height_m = fall.pelvis_height_m();
    assert!(height_m > -0.5, "it fell through the floor to {height_m} m");
}

#[test]
fn a_ragdoll_whose_arm_starts_in_a_wall_gets_up_in_the_end() {
    let mut stage = Stage::new();
    stage.floor();
    stage.spawn([-0.5, 1.5, 0.0], box_of([0.1, 1.5, 10.0]));
    let hero = stage.spawn_character([0.0; 3]);
    stage.world.insert(hero, Ragdoll::default());
    stage.edit(hero, |transform| {
        transform.rotation = Quat::from_axis_angle(Vec3::Y, 0.52);
    });
    stage.step(5);
    let transform = stage.world.expect::<Transform>(hero).clone();
    let physics = stage.world.resource_mut::<PhysicsWorld>().unwrap();
    physics.start_ragdoll(&RagdollStart {
        entity: hero,
        transform: &transform,
        ragdoll: &Ragdoll::default(),
        avatar: None,
        model_matrices: &[],
        velocity_mps: Vec3::ZERO,
        impulse_ns: Vec3::new(0.0, 30.0, 0.0),
    });
    stage.step(1800);
    let run = stage.world.expect::<RagdollRuntime>(hero);
    assert_eq!(run.state, RagdollState::Inactive, "after 30 s: {run:?}");
}

#[test]
fn a_body_that_falls_beside_a_wall_does_not_hang_in_it() {
    for (wall_m, turn) in [
        (0.42, 0.0),
        (0.42, 0.8),
        (0.45, 0.2),
        (0.5, 1.05),
        (0.5, 1.85),
    ] {
        let mut fall = Fall::new();
        let beside = [-wall_m, 1.5, 0.0];
        fall.stage.spawn(beside, box_of([0.1, 1.5, 10.0]));
        fall.stage.edit(fall.hero, |transform| {
            transform.rotation = Quat::from_axis_angle(Vec3::Y, turn * PI);
        });
        fall.stage.step(5);
        fall.start(Vec3::ZERO);
        fall.stage.step(480);
        let run = fall.run();
        assert_eq!(
            run.state,
            RagdollState::Inactive,
            "{wall_m} m, {turn}: {run:?}"
        );
    }
}

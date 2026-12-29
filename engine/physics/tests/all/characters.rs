//! What characters do with input, jumps, launches, turns and root motion.

use std::f32::consts::{FRAC_PI_2, PI};

use plana_core::angle::Radians;
use plana_core::json::Json;
use plana_core::math::{Vec2, Vec3, yaw_forward, yaw_rad_of};
use plana_physics::character::{
    CharacterExternalControl, CharacterMoveInput, CharacterMovement, CharacterMovementRuntime,
    CharacterMovementState,
};
use plana_physics::physics_world::PhysicsWorld;
use plana_physics::requests::{
    CharacterAnimationTurnRequest, CharacterJumpRequest, CharacterLaunchRequest,
    CharacterRootMotionRequest, TeleportRequest,
};
use plana_physics::teleports::transform_moved_by_physics;
use plana_world::components::Transform;
use plana_world::entity::{EntityId, EntityRef};

use crate::{Stage, assert_near, box_of, place};

/// A character that stands on a wide floor.
pub struct Walk {
    pub stage: Stage,
    pub walker: EntityId,
}

impl Walk {
    pub fn new() -> Self {
        let mut stage = Stage::new();
        stage.spawn([0.0, -0.5, 0.0], box_of([100.0, 0.5, 100.0]));
        let walker = stage.spawn_character([0.0; 3]);
        Self { stage, walker }
    }
    pub fn step(&mut self, ticks: usize) {
        self.stage.step(ticks);
    }
    pub fn movement(&mut self) -> &mut CharacterMovement {
        let movement = (self.stage.world).get_mut::<CharacterMovement>(self.walker);
        movement.unwrap()
    }
    pub fn input(&mut self) -> &mut CharacterMoveInput {
        let input = self.stage.world.get_mut::<CharacterMoveInput>(self.walker);
        input.unwrap()
    }
    pub fn walk(&mut self, x: f32, y: f32, speed_mps: f32) {
        let input = self.input();
        input.move_input = Vec2::new(x, y);
        input.move_speed_mps = speed_mps;
    }
    pub fn run(&self) -> &CharacterMovementRuntime {
        self.stage.world.expect(self.walker)
    }
    pub fn height_m(&self) -> f64 {
        self.stage.position(self.walker).y
    }
    fn target(&self) -> EntityRef {
        self.stage.world.entities().make_ref(self.walker)
    }
    fn yaw_rad(&self) -> f32 {
        yaw_rad_of(self.forward())
    }
    fn forward(&self) -> Vec3 {
        (self.stage.world)
            .expect::<Transform>(self.walker)
            .forward()
    }
    pub fn jump(&mut self) {
        let target = self.target();
        (self.stage.world).send_request(CharacterJumpRequest { target });
    }
    fn launch(&mut self, velocity: [f32; 3], keep_horizontal: bool) {
        let target = self.target();
        self.stage.world.send_request(CharacterLaunchRequest {
            target,
            velocity_mps: velocity.into(),
            keep_horizontal,
        });
    }
    pub fn send_root_motion(&mut self, velocity: [f32; 3]) {
        let target = self.target();
        self.stage.world.send_request(CharacterRootMotionRequest {
            target,
            world_delta_m: Vec3::from(velocity) * (1.0 / self.stage.ticks_per_sec),
            yaw_delta_rad: 0.0,
        });
    }
    fn animate_turn(&mut self, yaw_delta_rad: f32) {
        let target = self.target();
        (self.stage.world).send_request(CharacterAnimationTurnRequest {
            target,
            yaw_delta_rad,
        });
    }
}

fn wrap_signed_rad(angle: f32) -> f32 {
    yaw_rad_of(yaw_forward(angle))
}

#[test]
fn a_character_moves_only_while_an_input_asks_it_to() {
    let mut walk = Walk::new();
    walk.stage.world.remove::<CharacterMoveInput>(walk.walker);
    walk.step(60);
    assert!(walk.run().is_grounded && walk.run().speed_over_ground_mps < 0.01);
    let input = CharacterMoveInput {
        move_input: Vec2::new(0.0, 1.0),
        move_speed_mps: 2.0,
        ..CharacterMoveInput::default()
    };
    walk.stage.world.insert(walk.walker, input);
    walk.step(60);
    assert!(walk.run().speed_over_ground_mps > 1.9);
    assert!(walk.stage.position(walk.walker).z < -1.0);
    assert_near(walk.height_m(), 0.0, 1e-3);
    walk.stage.world.remove::<CharacterMoveInput>(walk.walker);
    walk.step(60);
    assert!(walk.run().speed_over_ground_mps < 0.01);
}

#[test]
fn a_jump_and_a_launch_rise_along_the_same_arc_at_every_tick_rate() {
    for ticks_per_sec in [30, 60, 120] {
        for is_launch in [false, true] {
            let mut walk = Walk::new();
            walk.stage.ticks_per_sec = ticks_per_sec as f32;
            walk.movement().jump_velocity_mps = 5.0;
            walk.movement().gravity_scale = 1.0;
            walk.step(ticks_per_sec);
            assert!(walk.run().is_grounded);
            let ground = walk.height_m();
            if is_launch {
                walk.launch([0.0, 5.0, 0.0], false);
            } else {
                walk.jump();
            }
            walk.step(1);
            assert!(!walk.run().is_grounded);
            assert_eq!(walk.run().state, CharacterMovementState::Jumping);
            walk.step(ticks_per_sec / 2 - 1);
            let arc = 5.0 * 0.5 - 0.5 * 9.81 * 0.5 * 0.5;
            assert_near(walk.height_m() - ground, arc, 0.005);
        }
    }
}

#[test]
fn input_and_external_control_need_a_character_movement() {
    let mut walk = Walk::new();
    for name in ["CharacterMoveInput", "CharacterExternalControl"] {
        let components = format!(r#"{{"Transform": {{}}, "{name}": {{}}}}"#);
        let components = Json::parse(components.as_bytes()).unwrap();
        let checked = (walk.stage.world).check_rules_after(None, &components, &[]);
        let error = checked.unwrap_err().message;
        assert!(
            error.contains(&format!("{name} needs CharacterMovement")),
            "{error}"
        );
    }
    let world = &mut walk.stage.world;
    assert!(transform_moved_by_physics(world, walk.walker));
    world.insert(walk.walker, CharacterExternalControl {});
    assert!(!transform_moved_by_physics(world, walk.walker));
    walk.walk(0.0, 1.0, 4.0);
    for _ in 0..10 {
        walk.stage.put(walk.walker, [3.0, 2.0, 1.0]);
        walk.step(1);
    }
    assert_eq!(walk.run().state, CharacterMovementState::ExternalControl);
    assert_eq!(walk.run().velocity_mps, Vec3::ZERO);
    assert_eq!(walk.stage.position(walk.walker), place([3.0, 2.0, 1.0]));
    (walk.stage.world).remove::<CharacterExternalControl>(walk.walker);
    assert!(transform_moved_by_physics(&walk.stage.world, walk.walker));
    walk.step(60);
    assert!(walk.run().is_grounded && walk.height_m() < 0.01);
}

#[test]
fn a_character_faces_where_it_goes_and_right_of_that_is_right() {
    let mut walk = Walk::new();
    let yaw = 60.0_f32.to_radians();
    walk.input().reference_yaw_rad = Radians(yaw);
    walk.walk(0.0, 1.0, 1.6);
    walk.step(120);
    let velocity = walk.run().velocity_mps;
    assert!(velocity.normalize().dot(yaw_forward(yaw)) > 0.99);
    assert!(walk.forward().dot(yaw_forward(yaw)) > 0.99);
    walk.walk(0.0, 0.0, 1.6);
    walk.step(90);
    walk.walk(1.0, 0.0, 1.6);
    walk.step(6);
    let velocity = walk.run().velocity_mps;
    assert!(velocity.normalize().dot(yaw_forward(yaw - FRAC_PI_2)) > 0.95);

    walk.walk(0.0, 1.0, 1.6);
    walk.step(120);
    walk.walk(0.0, -1.0, 1.6);
    let fastest = walk.movement().turn_speed_deg_per_sec.to_radians() / 60.0;
    for _ in 0..120 {
        let before = walk.forward();
        walk.step(1);
        assert!(before.dot(walk.forward()).min(1.0).acos() < fastest * 1.05);
    }
    assert!(walk.forward().dot(yaw_forward(yaw)) < -0.99);
}

#[test]
fn a_character_faces_the_asked_yaw_while_it_walks_another_way() {
    for (faces_first, blend) in [(false, 0.0), (true, 0.0), (false, 1.0), (true, 1.0)] {
        let mut walk = Walk::new();
        walk.movement().face_before_accelerating = faces_first;
        walk.movement().turn_follows_animation_blend = blend;
        walk.walk(0.0, 1.0, 2.0);
        for facing in [FRAC_PI_2, -FRAC_PI_2, PI] {
            walk.input().facing_yaw_rad = Some(Radians(facing));
            for _ in 0..120 {
                let turn = wrap_signed_rad(facing - walk.yaw_rad());
                walk.animate_turn(turn.clamp(-0.1, 0.1));
                walk.step(1);
            }
            assert!(wrap_signed_rad(walk.yaw_rad() - facing).abs() < 0.02);
            assert_near(walk.run().velocity_mps.z.into(), -2.0, 0.05);
            assert_near(walk.run().velocity_mps.x.into(), 0.0, 0.05);
        }
        walk.input().facing_yaw_rad = None;
        walk.movement().turn_follows_animation_blend = 0.0;
        walk.step(120);
        assert!(walk.yaw_rad().abs() < 0.02);
    }
}

#[test]
fn a_standing_character_turns_to_the_asked_yaw_at_its_turn_speed() {
    let mut walk = Walk::new();
    walk.movement().turn_speed_deg_per_sec = 180.0;
    walk.step(30);
    walk.input().facing_yaw_rad = Some(Radians(FRAC_PI_2));
    walk.step(10);
    assert_near(walk.yaw_rad().to_degrees().into(), 30.0, 0.5);
    walk.step(120);
    assert_near(walk.yaw_rad().into(), FRAC_PI_2.into(), 0.02);
    assert!(walk.run().speed_over_ground_mps < 0.01);
}

#[test]
fn the_facing_response_quickens_only_a_character_asked_to_face_somewhere() {
    let speed_after = |is_facing: bool, scale: f32| {
        let mut walk = Walk::new();
        walk.movement().ground_acceleration_mps2 = 4.0;
        walk.movement().facing_response_scale = scale;
        walk.step(30);
        walk.input().facing_yaw_rad = is_facing.then_some(Radians(0.0));
        walk.walk(0.0, 1.0, 3.0);
        walk.step(15);
        f64::from(walk.run().speed_over_ground_mps)
    };
    let normal = speed_after(false, 1.0);
    assert_near(speed_after(false, 2.0), normal, 1e-4);
    assert_near(speed_after(true, 1.0), normal, 1e-4);
    assert_near(speed_after(true, 2.0), normal * 2.0, normal * 0.1);
}

#[test]
fn turn_friction_swings_the_velocity_around_without_losing_speed() {
    let slowest_turn = |friction: f32| {
        let mut walk = Walk::new();
        let movement = walk.movement();
        movement.ground_acceleration_mps2 = 4.0;
        movement.ground_deceleration_mps2 = 4.0;
        movement.ground_turn_friction_per_sec = friction;
        walk.walk(0.0, 1.0, 1.5);
        walk.step(120);
        walk.walk(1.0, 0.0, 1.5);
        let speeds = (0..60).map(|_| {
            walk.step(1);
            walk.run().velocity_mps.length()
        });
        speeds.fold(f32::INFINITY, f32::min)
    };
    assert!(slowest_turn(0.0) < 1.5 * 0.8);
    assert!(slowest_turn(8.0) > 1.5 * 0.98);
}

#[test]
fn the_facing_follows_the_turn_of_the_animation_as_far_as_the_blend_says() {
    let turn_after_ten_ticks = |blend: f32, animation_deg: f32| {
        let mut walk = Walk::new();
        walk.movement().turn_follows_animation_blend = blend;
        walk.walk(0.0, 1.0, 1.6);
        for _ in 0..60 {
            walk.animate_turn(0.0);
            walk.step(1);
        }
        let before = walk.forward();
        walk.walk(1.0, 0.0, 1.6);
        for _ in 0..10 {
            walk.animate_turn(-animation_deg.to_radians());
            walk.step(1);
        }
        let cos = before.dot(walk.forward()).clamp(-1.0, 1.0);
        f64::from(cos.acos().to_degrees())
    };
    let own = turn_after_ten_ticks(0.0, 1.0);
    assert!(own > 45.0);
    assert_near(turn_after_ten_ticks(0.0, 0.0), own, 0.01);
    assert_near(turn_after_ten_ticks(1.0, 1.0), 10.0, 0.5);
    let half = turn_after_ten_ticks(0.5, 1.0);
    assert!(half > 12.0 && half < own - 2.0);
    assert_near(turn_after_ten_ticks(1.0, 20.0), 90.0, 1.0);
    let away = turn_after_ten_ticks(1.0, -5.0);
    assert!(away > 0.5 && away < own * 0.15);
    assert_near(turn_after_ten_ticks(1.0, 0.0), away, 0.01);
}

#[test]
fn a_jump_with_a_takeoff_delay_leaves_the_ground_after_the_push_off() {
    let mut walk = Walk::new();
    walk.movement().jump_takeoff_delay_sec = 0.13;
    walk.step(20);
    walk.jump();
    for tick in 1..=7 {
        if tick == 3 {
            walk.jump();
        }
        walk.step(1);
        assert!(walk.run().jump_takeoff_remaining_sec > 0.0);
        assert!(walk.run().velocity_mps.y < 0.5);
    }
    walk.step(1);
    assert_eq!(walk.run().jump_takeoff_remaining_sec, 0.0);
    assert!(walk.run().velocity_mps.y > 2.0);
}

#[test]
fn a_jump_asked_for_just_before_a_landing_pushes_off_from_the_ground() {
    let mut walk = Walk::new();
    walk.movement().jump_takeoff_delay_sec = 0.13;
    walk.step(20);
    walk.launch([0.0, 2.0, 0.0], false);
    walk.step(1);
    while !walk.run().is_grounded {
        walk.jump();
        walk.step(1);
    }
    for _ in 1..=7 {
        walk.step(1);
        assert!(walk.run().is_grounded);
        assert!(walk.run().jump_takeoff_remaining_sec > 0.0);
    }
    walk.step(1);
    assert!(walk.run().velocity_mps.y > 2.0);
}

#[test]
fn a_jump_asked_for_before_external_control_does_not_go_off_after_it() {
    let mut walk = Walk::new();
    walk.movement().jump_takeoff_delay_sec = 0.13;
    walk.step(20);
    walk.jump();
    walk.step(2);
    assert!(walk.run().jump_takeoff_remaining_sec > 0.0);
    (walk.stage.world).insert(walk.walker, CharacterExternalControl {});
    walk.step(1);
    assert_eq!(walk.run().jump_takeoff_remaining_sec, 0.0);
    (walk.stage.world).remove::<CharacterExternalControl>(walk.walker);
    for _ in 0..30 {
        walk.step(1);
        assert!(walk.run().velocity_mps.y < 0.5);
    }
}

#[test]
fn a_buffered_jump_goes_off_after_every_body_was_made_again() {
    let mut walk = Walk::new();
    walk.step(45);
    walk.input().crouch = true;
    walk.step(3);
    assert!(walk.run().using_crouch_shape);
    walk.jump();
    walk.step(1);
    assert!(walk.run().jump_buffer_remaining_sec > 0.0);
    assert!(walk.run().coyote_remaining_sec > 0.0);
    assert!(walk.run().velocity_mps.y < 1.0);

    let physics = walk.stage.world.resource_mut::<PhysicsWorld>();
    physics.unwrap().reset();
    walk.input().crouch = false;
    walk.step(1);
    assert!(!walk.run().using_crouch_shape);
    assert!(walk.run().velocity_mps.y > 2.0);
    assert_eq!(walk.run().jump_buffer_remaining_sec, 0.0);
}

#[test]
fn the_default_capsule_is_a_little_taller_than_the_standard_mannequin() {
    // A test of the cooker holds the mannequin to this height.
    const MANNEQUIN_M: f32 = 1.75;
    let character = CharacterMovement::default();
    let capsule_m = 2.0 * (character.capsule_radius_m + character.standing_cylinder_half_height_m);
    let taller_m = capsule_m - MANNEQUIN_M;
    assert!((0.02..=0.13).contains(&taller_m), "{taller_m}");
}

#[test]
fn a_launch_lower_than_the_step_down_height_still_leaves_the_ground() {
    let mut walk = Walk::new();
    walk.step(30);
    let ground = walk.height_m();
    walk.launch([0.0, 1.5, 0.0], false);
    let mut highest = 0.0_f64;
    for _ in 0..6 {
        walk.step(1);
        assert!(!walk.run().is_grounded);
        highest = highest.max(walk.height_m() - ground);
    }
    assert!(highest > 0.07);
    walk.step(60);
    assert!(walk.run().is_grounded);
}

#[test]
fn a_launch_replaces_the_velocity_or_keeps_the_horizontal_part() {
    for (keeps, z) in [(false, 0.0), (true, -4.0)] {
        let mut walk = Walk::new();
        walk.walk(0.0, 1.0, 4.0);
        walk.step(60);
        assert_near(walk.run().velocity_mps.z.into(), -4.0, 0.05);
        walk.launch([3.0, 6.0, 0.0], keeps);
        walk.step(1);
        let velocity = walk.run().velocity_mps;
        assert_near(velocity.x.into(), 3.0, 0.05);
        assert_near(velocity.z.into(), z, 0.05);
        assert!(velocity.y > 5.0);
    }
}

#[test]
fn a_falling_character_can_be_launched_back_up() {
    let mut walk = Walk::new();
    let target = walk.target();
    walk.stage.world.send_request(TeleportRequest {
        target,
        position: place([0.0, 20.0, 0.0]),
        ..TeleportRequest::default()
    });
    walk.step(40);
    assert!(walk.run().velocity_mps.y < -4.0);
    walk.launch([0.0, 5.0, 0.0], true);
    walk.step(1);
    assert_near(walk.run().velocity_mps.y.into(), 5.0, 0.2);
}

#[test]
fn no_jump_is_left_over_after_a_launch() {
    for delay in [0.0, 0.1] {
        let mut walk = Walk::new();
        walk.movement().jump_takeoff_delay_sec = delay;
        walk.movement().coyote_time_sec = 0.2;
        walk.step(30);
        walk.jump();
        if delay > 0.0 {
            walk.step(2);
            assert!(walk.run().jump_takeoff_remaining_sec > 0.0);
        }
        walk.launch([0.0, 2.0, 0.0], false);
        walk.step(1);
        let mut rise = walk.run().velocity_mps.y;
        assert!(rise < 2.0);
        for _ in 0..10 {
            walk.jump();
            walk.step(1);
            assert!(walk.run().velocity_mps.y < rise);
            rise = walk.run().velocity_mps.y;
        }
    }
}

#[test]
fn root_motion_moves_a_launched_character_again_only_after_it_lands() {
    let mut walk = Walk::new();
    walk.movement().air_control_acceleration_mps2 = 0.0;
    walk.step(30);
    let root_motion = [0.0, 0.0, -1.0];
    walk.launch([4.0, 3.0, 0.0], false);
    walk.send_root_motion(root_motion);
    walk.step(1);
    let mut ticks_in_air = 0;
    while !walk.run().is_grounded {
        ticks_in_air += 1;
        assert!(ticks_in_air < 120);
        assert_near(walk.run().velocity_mps.x.into(), 4.0, 0.01);
        assert_near(walk.run().velocity_mps.z.into(), 0.0, 0.01);
        walk.send_root_motion(root_motion);
        walk.step(1);
    }
    assert!(ticks_in_air > 10);
    walk.send_root_motion(root_motion);
    walk.step(1);
    assert_near(walk.run().velocity_mps.x.into(), 0.0, 0.01);
    assert_near(walk.run().velocity_mps.z.into(), -1.0, 0.01);
}

#[test]
fn the_last_of_several_launches_in_one_tick_wins() {
    let mut walk = Walk::new();
    walk.step(30);
    walk.launch([4.0, 9.0, 0.0], false);
    walk.launch([-2.0, 3.0, 0.0], false);
    walk.step(1);
    assert_near(walk.run().velocity_mps.x.into(), -2.0, 0.05);
    assert_near(walk.run().velocity_mps.y.into(), 3.0, 0.2);
}

#[test]
fn a_push_without_an_upward_part_leaves_the_character_on_the_ground() {
    let mut walk = Walk::new();
    walk.step(30);
    walk.launch([4.0, 0.0, 0.0], false);
    walk.step(1);
    assert_near(walk.run().velocity_mps.x.into(), 4.0, 0.05);
    assert!(walk.run().is_grounded);
    assert_eq!(walk.run().state, CharacterMovementState::Grounded);
    walk.step(60);
    assert!(walk.run().speed_over_ground_mps < 0.01);
}

#[test]
fn a_launch_is_lost_while_physics_does_not_move_the_character() {
    for is_disabled in [false, true] {
        let mut walk = Walk::new();
        walk.step(30);
        let ground = walk.height_m();
        if is_disabled {
            walk.movement().enabled = false;
        } else {
            (walk.stage.world).insert(walk.walker, CharacterExternalControl {});
        }
        walk.launch([3.0, 6.0, 0.0], false);
        walk.step(3);
        if is_disabled {
            walk.movement().enabled = true;
        } else {
            (walk.stage.world).remove::<CharacterExternalControl>(walk.walker);
        }
        for _ in 0..10 {
            walk.step(1);
            assert!(walk.height_m() - ground < 0.01);
            assert!(walk.run().speed_over_ground_mps < 0.01);
        }
    }
}

#[test]
fn the_scale_of_a_character_scales_its_capsule() {
    let mut stage = Stage::new();
    stage.floor();
    let giant = stage.spawn_character([0.0; 3]);
    stage.edit(giant, |transform| transform.scale = Vec3::splat(3.0));
    stage.step(5);
    let half_height_m = |stage: &Stage| {
        let bounds = stage.physics().world().body_bounds(giant).next().unwrap();
        bounds.half_extents_m.y.into()
    };
    assert_near(half_height_m(&stage), 2.7, 0.1);
    assert!(
        stage
            .world
            .expect::<CharacterMovementRuntime>(giant)
            .is_grounded
    );
    stage.edit(giant, |transform| transform.scale = Vec3::ONE);
    stage.step(5);
    assert_near(half_height_m(&stage), 0.9, 0.05);
}

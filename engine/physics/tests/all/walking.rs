//! How characters get along in the world: walls, steps, edges, slopes, lifts and each other.

use plana_core::angle::Degrees;
use plana_core::json::Json;
use plana_core::logging::capture;
use plana_core::math::{Quat, Vec2, Vec3};
use plana_core::string_id::StringId;
use plana_physics::character::{
    CharacterExternalControl, CharacterMoveInput, CharacterMovement, CharacterMovementRuntime,
};
use plana_physics::components::{
    BodyMotionKind, Collider, RigidBody, RigidBodyRuntime, Sensor, SensorEnteredMessage,
    SensorRuntime,
};
use plana_physics::layers::CHARACTER_LAYER;
use plana_physics::queries::{PhysicsQueryFilter, Raycast};
use plana_physics::requests::{CharacterJumpRequest, TeleportRequest};
use plana_world::components::Transform;
use plana_world::entity::EntityId;

use crate::characters::Walk;
use crate::{Stage, assert_near, ball_of, box_of, place};

/// Every kinematic body moves by itself with this.
fn drive(stage: &mut Stage, body: EntityId, velocity: [f64; 3], ticks: usize) {
    for _ in 0..ticks {
        let at = stage.position(body);
        let step = velocity.map(|speed| speed / 60.0);
        stage.put(body, [at.x + step[0], at.y + step[1], at.z + step[2]]);
        stage.step(1);
    }
}

fn kinematic() -> RigidBody {
    RigidBody {
        motion_kind: BodyMotionKind::Kinematic,
        ..RigidBody::default()
    }
}

#[test]
fn a_character_held_by_a_wall_reports_the_speed_it_moves_at() {
    let mut walk = Walk::new();
    walk.stage.spawn([0.0, 1.5, -2.1], box_of([5.0, 1.5, 0.1]));
    walk.walk(0.0, 1.0, 4.5);
    walk.step(120);
    let before = walk.stage.position(walk.walker);
    walk.step(30);
    assert!(walk.stage.position(walk.walker).distance_to(before) < 0.01);
    assert!(walk.run().speed_over_ground_mps < 0.1);
    let velocity = walk.run().velocity_mps;
    assert!(velocity.x.hypot(velocity.z) < 0.1);
}

#[test]
fn a_character_slides_along_a_wall_it_meets_at_an_angle() {
    let mut walk = Walk::new();
    walk.stage.spawn([0.0, 1.5, -2.1], box_of([50.0, 1.5, 0.1]));
    walk.walk(0.7, 0.7, 4.0);
    walk.step(180);
    let at = walk.stage.position(walk.walker);
    assert_near(at.z, -1.63, 0.03);
    assert!(at.x > 7.0, "it only got to {}", at.x);
}

#[test]
fn only_what_stands_straight_ahead_and_never_moves_closes_the_way() {
    let closes = |walk: &mut Walk, x: f32, y: f32| {
        walk.walk(x, y, 1.4);
        walk.step(180);
        walk.run().is_way_closed
    };
    let mut walk = Walk::new();
    assert!(!closes(&mut walk, 0.0, 1.0));
    walk.stage
        .spawn([0.0, 1.5, -10.1], box_of([50.0, 1.5, 0.1]));
    walk.stage.place_character(walk.walker, [0.0, 0.0, -9.0]);
    assert!(closes(&mut walk, 0.0, 1.0));
    assert!(!closes(&mut walk, 0.7, 0.7));
    assert!(!closes(&mut walk, 0.0, -1.0));

    let heavy = RigidBody {
        mass_kg: 5000.0,
        ..RigidBody::default()
    };
    (walk.stage).spawn_body([20.0, 0.5, 3.0], box_of([0.5; 3]), heavy);
    walk.stage.place_character(walk.walker, [20.0, 0.0, 5.0]);
    assert!(!closes(&mut walk, 0.0, 1.0));
}

#[test]
fn a_character_brakes_right_in_front_of_a_wall() {
    let run_at = |wall_stop_sec: f32| {
        let mut walk = Walk::new();
        (walk.stage).spawn([0.0, 1.5, -10.1], box_of([50.0, 1.5, 0.1]));
        walk.movement().wall_stop_sec = wall_stop_sec;
        walk.stage.place_character(walk.walker, [0.0, 0.0, -5.0]);
        walk.walk(0.0, 1.0, 4.0);
        let mut braked_from_m = 0.0_f64;
        let mut hits_at_mps = 0.0;
        for _ in 0..180 {
            // The capsule touches the wall 0.35 m before its middle does.
            let left_m = walk.stage.position(walk.walker).z + 9.65;
            if walk.run().wall_ahead_m.is_some() {
                braked_from_m = braked_from_m.max(left_m);
            }
            if left_m > 0.03 {
                hits_at_mps = walk.run().speed_over_ground_mps;
            }
            walk.step(1);
        }
        assert_near(walk.stage.position(walk.walker).z, -9.63, 0.03);
        (braked_from_m, hits_at_mps)
    };
    let (braked_from_m, hits_at_mps) = run_at(0.4);
    assert_near(braked_from_m, 0.8, 0.1);
    assert!(hits_at_mps < 1.0, "{hits_at_mps}");
    let (braked_from_m, hits_at_mps) = run_at(0.0);
    assert_eq!(braked_from_m, 0.0);
    assert!(hits_at_mps > 3.5, "{hits_at_mps}");
}

#[test]
fn a_character_held_by_a_wall_leaves_it_at_once() {
    let mut walk = Walk::new();
    (walk.stage).spawn([0.0, 1.5, -2.1], box_of([5.0, 1.5, 0.1]));
    walk.movement().ground_full_speed_sec = 0.5;
    walk.walk(0.0, 1.0, 4.0);
    walk.step(120);
    walk.walk(0.0, -1.0, 4.0);
    walk.step(2);
    let first_mps = walk.run().speed_over_ground_mps;
    assert!(first_mps < 0.5, "{first_mps}");
    walk.step(28);
    let away_m = walk.stage.position(walk.walker).z + 1.63;
    assert!(away_m > 0.7, "it only got {away_m} m away");
}

/// Steps down toward -Z, 0.2 m high and 0.45 m deep.
fn stairs(stage: &mut Stage) {
    stage.spawn([0.0, 0.6, 1.5], box_of([1.5, 0.6, 1.5]));
    for step in 0..6_u8 {
        let half_height = 0.1 * f32::from(6 - step);
        let z = -0.45 * (f64::from(step) + 0.5);
        stage.spawn(
            [0.0, half_height.into(), z],
            box_of([1.5, half_height, 0.225]),
        );
    }
}

#[test]
fn a_character_that_keeps_crouch_held_stays_crouched_down_stairs() {
    let mut walk = Walk::new();
    stairs(&mut walk.stage);
    walk.stage.place_character(walk.walker, [0.0, 1.25, 1.0]);
    walk.step(20);
    walk.input().crouch = true;
    walk.step(1);
    assert!(walk.run().using_crouch_shape);
    walk.walk(0.0, 1.0, 1.6);
    for _ in 0..240 {
        walk.step(1);
        assert!(walk.run().using_crouch_shape);
    }
    assert!(walk.height_m() < 0.05);
}

#[test]
fn a_character_climbs_stairs_and_not_a_wall_higher_than_its_step() {
    let mut walk = Walk::new();
    stairs(&mut walk.stage);
    walk.stage.place_character(walk.walker, [0.0, 0.0, -4.0]);
    walk.walk(0.0, -1.0, 2.0);
    walk.step(180);
    assert_near(walk.height_m(), 1.2, 0.01);

    for (height, climbs) in [(0.4_f32, true), (0.6, false)] {
        let mut walk = Walk::new();
        let half = height * 0.5;
        walk.stage
            .spawn([0.0, half.into(), -3.0], box_of([2.0, half, 2.0]));
        walk.walk(0.0, 1.0, 2.0);
        walk.step(90);
        assert_eq!(
            walk.height_m() > f64::from(half),
            climbs,
            "a step of {height} m"
        );
    }
}

#[test]
fn a_character_climbs_a_step_evenly_and_no_faster_than_it_walks() {
    for (x, y) in [(0.0, 1.0), (0.5, 0.87), (0.97, 0.26)] {
        for speed_mps in [0.4_f32, 1.6, 3.7] {
            let mut walk = Walk::new();
            walk.stage.spawn([0.0, 0.2, -2.0], box_of([20.0, 0.2, 1.0]));
            walk.stage.place_character(walk.walker, [0.0, 0.0, -0.6]);
            walk.walk(x, y, speed_mps);
            let mut before = walk.stage.position(walk.walker);
            while before.z > -1.3 {
                walk.step(1);
                let at = walk.stage.position(walk.walker);
                let moved_m = (at.x - before.x).hypot(at.z - before.z);
                assert!(moved_m < f64::from(speed_mps) / 60.0 + 1e-3, "{moved_m} m");
                assert!(at.y > before.y - 0.01, "{} m, then {} m", before.y, at.y);
                before = at;
            }
            assert_near(before.y, 0.4, 0.01);
        }
    }
}

#[test]
fn a_character_climbs_stairs_as_fast_as_it_walks() {
    for speed_mps in [1.5_f32, 3.7] {
        let mut walk = Walk::new();
        stairs(&mut walk.stage);
        walk.stage.place_character(walk.walker, [0.0, 0.0, -4.0]);
        walk.walk(0.0, -1.0, speed_mps);
        while walk.height_m() < 0.1 {
            walk.step(1);
        }
        let (start, mut ticks) = (walk.stage.position(walk.walker).z, 0.0);
        while walk.height_m() < 1.1 {
            walk.step(1);
            ticks += 1.0;
        }
        let climbed_m = walk.stage.position(walk.walker).z - start;
        assert_near(climbed_m * 60.0 / ticks, speed_mps.into(), 0.05);
    }
}

#[test]
fn a_clip_that_brakes_on_stairs_moves_the_character_only_ahead() {
    for walked_ticks in 90..110 {
        let mut walk = Walk::new();
        stairs(&mut walk.stage);
        walk.stage.place_character(walk.walker, [0.0, 0.0, -4.0]);
        walk.walk(0.0, -1.0, 1.5);
        walk.step(walked_ticks);
        walk.walk(0.0, 0.0, 1.5);
        let mut furthest = walk.stage.position(walk.walker).z;
        for tick in 0..30_u8 {
            walk.send_root_motion([0.0, 0.0, 1.5 - 0.05 * f32::from(tick)]);
            walk.step(1);
            let at = walk.stage.position(walk.walker).z;
            furthest = furthest.max(at);
            assert!(at > furthest - 0.02, "{} m back", furthest - at);
        }
    }
}

#[test]
fn a_standing_character_that_sways_against_a_step_does_not_climb_it() {
    let mut walk = Walk::new();
    walk.stage.spawn([0.0, 0.2, -2.4], box_of([2.0, 0.2, 2.0]));
    for _ in 0..60 {
        walk.send_root_motion([0.0, 0.0, -0.1]);
        walk.step(1);
        assert_near(walk.height_m(), 0.0, 0.01);
    }
}

#[test]
fn a_slope_carries_a_character_up_to_its_limit() {
    for (slope_deg, climbs) in [(35.0_f32, true), (55.0, false)] {
        let mut walk = Walk::new();
        walk.movement().max_slope_angle_deg = Degrees(45.0);
        let ramp = walk.stage.spawn([0.0, 0.0, -5.0], box_of([3.0, 0.5, 6.0]));
        let turn = Quat::from_axis_angle(Vec3::new(1.0, 0.0, 0.0), slope_deg.to_radians());
        walk.stage.edit(ramp, |transform| transform.rotation = turn);
        let start = f64::from(5.0 - 0.5 / slope_deg.to_radians().sin());
        walk.stage
            .place_character(walk.walker, [0.0, 0.0, 1.0 - start]);
        walk.walk(0.0, 1.0, 3.0);
        walk.step(90);
        assert_eq!(walk.height_m() > 1.0, climbs, "{slope_deg} degrees");
        if climbs {
            walk.walk(0.0, 0.0, 0.0);
            walk.step(20);
            let before = walk.stage.position(walk.walker);
            walk.step(60);
            let slid = walk.stage.position(walk.walker).distance_to(before);
            assert!(walk.run().is_grounded && slid < 0.01, "it slid {slid} m");
        } else {
            assert!(walk.height_m() < 0.7);
        }
    }
}

#[test]
fn a_character_steps_over_a_low_steep_bank_onto_flat_ground() {
    let bank_rad = 50.0_f32.to_radians();
    for (height_m, climbs) in [(0.35_f32, true), (0.7, false)] {
        let mut walk = Walk::new();
        walk.movement().max_slope_angle_deg = Degrees(45.0);
        let half = height_m * 0.5;
        walk.stage
            .spawn([0.0, half.into(), -4.0], box_of([3.0, half, 3.0]));
        // Its face goes from the floor up to just below the edge of the block.
        const BELOW_M: f32 = 0.01;
        let half = Vec3::new(3.0, 0.05, half / bank_rad.sin());
        let turn = Quat::from_axis_angle(Vec3::new(1.0, 0.0, 0.0), bank_rad);
        let edge = turn * Vec3::new(0.0, half.y, -half.z);
        let at = [
            0.0,
            f64::from(height_m - BELOW_M - edge.y),
            -1.0 - f64::from(edge.z),
        ];
        let bank = walk.stage.spawn(at, box_of([half.x, half.y, half.z]));
        walk.stage.edit(bank, |transform| transform.rotation = turn);
        walk.walk(0.0, 1.0, 2.0);
        walk.step(90);
        let is_up = walk.height_m() > f64::from(height_m) - 0.01;
        assert_eq!(is_up, climbs, "a bank of {height_m} m");
    }
}

#[test]
fn a_slope_too_steep_to_climb_holds_a_pushing_character_and_lets_it_slide_down() {
    let slope = 50.0_f64.to_radians().tan();
    for speed_mps in [1.6, 4.0, 7.0] {
        let mut walk = Walk::new();
        let ramp = walk.stage.spawn([0.0, 0.0, -5.0], box_of([3.0, 0.5, 6.0]));
        let turn = Quat::from_axis_angle(Vec3::new(1.0, 0.0, 0.0), 50.0_f32.to_radians());
        walk.stage.edit(ramp, |transform| transform.rotation = turn);
        // Where the slope comes out of the floor.
        let foot_z = -5.0 + 0.5 / 50.0_f64.to_radians().sin();
        (walk.stage).place_character(walk.walker, [0.0, 0.0, foot_z + 1.0]);
        walk.walk(0.0, 1.0, speed_mps);
        for tick in 0..360 {
            walk.step(1);
            let height_m = walk.height_m();
            assert!(
                height_m < 0.4,
                "{speed_mps} m/s, tick {tick}: {height_m} m, {:?}",
                walk.run()
            );
        }
        walk.walk(0.0, 0.0, 0.0);
        (walk.stage).place_character(walk.walker, [0.0, 1.05, foot_z - 1.0 / slope]);
        walk.step(90);
        assert!(walk.height_m() < 0.3, "{} m", walk.height_m());
    }
}

#[test]
fn a_character_rising_past_a_ledge_cannot_jump_again_in_the_air() {
    for take_off in 0..25_u8 {
        let mut walk = Walk::new();
        walk.stage.spawn([0.0, 0.3, -4.0], box_of([1.5, 0.3, 1.0]));
        walk.step(20);
        walk.walk(0.0, 1.0, 1.6);
        let take_off = -1.5 - 0.05 * f64::from(take_off);
        for _ in 0..120 {
            if walk.stage.position(walk.walker).z <= take_off {
                break;
            }
            walk.step(1);
        }
        walk.jump();
        walk.step(1);
        let mut rise = walk.run().velocity_mps.y;
        assert!(rise > 2.0);
        while rise > 0.3 {
            walk.jump();
            walk.step(1);
            let next = walk.run().velocity_mps.y;
            assert!(next < rise && !walk.run().is_grounded, "from {take_off}");
            rise = next;
        }
    }
}

#[test]
fn walking_off_a_step_is_a_step_down_and_off_a_drop_a_fall() {
    for (height, falls) in [(0.3_f32, false), (2.0, true)] {
        let mut walk = Walk::new();
        let half = height * 0.5;
        walk.stage
            .spawn([0.0, half.into(), 0.0], box_of([1.0, half, 1.0]));
        walk.stage
            .place_character(walk.walker, [0.0, height.into(), 0.0]);
        walk.step(20);
        assert!(walk.run().is_grounded);
        walk.walk(0.0, 1.0, 1.6);
        let mut fell = false;
        for _ in 0..90 {
            walk.step(1);
            fell |= !walk.run().is_grounded;
        }
        assert_eq!(fell, falls, "an edge of {height} m");
        assert_near(walk.height_m(), 0.0, 0.01);
    }
}

#[test]
fn a_character_that_stops_with_its_middle_past_an_edge_slips_off_it() {
    let mut walk = Walk::new();
    walk.stage.spawn([0.0, 1.0, 0.0], box_of([1.0, 1.0, 1.0]));
    walk.stage.place_character(walk.walker, [0.0, 2.0, -1.2]);
    walk.step(120);
    assert!(walk.run().is_grounded);
    assert_near(walk.height_m(), 0.0, 0.01);
}

#[test]
fn a_character_never_hangs_on_the_edge_of_a_low_ledge() {
    let mut walk = Walk::new();
    walk.stage
        .spawn([0.0, 0.225, -2.0], box_of([2.0, 0.225, 2.0]));
    let mut end_at = |past_edge_m: f64| {
        (walk.stage).place_character(walk.walker, [0.0, 0.5, past_edge_m]);
        walk.step(60);
        assert!(walk.run().is_grounded, "{past_edge_m} m");
        walk.height_m()
    };
    assert_near(end_at(0.05), 0.45, 0.05);
    for past_edge_m in [0.12, 0.15, 0.2, 0.25, 0.3, 0.34] {
        assert_near(end_at(past_edge_m), 0.0, 0.05);
    }

    // Off the edge at a walk, and the stick let go over the drop.
    for walked_ticks in 14..30 {
        (walk.stage).place_character(walk.walker, [0.0, 0.45, -0.3]);
        walk.walk(0.0, 0.0, 1.6);
        walk.step(20);
        walk.walk(0.0, -1.0, 1.6);
        walk.step(walked_ticks);
        walk.walk(0.0, 0.0, 1.6);
        walk.step(60);
        let (height, past_edge_m) = (walk.height_m(), walk.stage.position(walk.walker).z);
        assert!(
            height < 0.05 || (height > 0.4 && past_edge_m < 0.12),
            "{height} m high, {past_edge_m} m past the edge"
        );
    }
}

#[test]
fn a_jump_that_is_too_low_does_not_end_on_top() {
    for start_z in [0.4, 0.8, 1.2, 1.6, 2.0] {
        let mut walk = Walk::new();
        (walk.stage).spawn([0.0, 0.75, -3.0], box_of([3.0, 0.75, 3.0]));
        (walk.stage).place_character(walk.walker, [0.0, 0.0, start_z]);
        walk.step(10);
        walk.walk(0.0, 1.0, 4.0);
        walk.jump();
        walk.step(90);
        assert_near(walk.height_m(), 0.0, 0.05);
    }
}

#[test]
fn a_jump_under_a_low_ceiling_falls_at_once() {
    let mut walk = Walk::new();
    walk.stage.spawn([0.0, 2.9, 0.0], box_of([50.0, 0.5, 50.0]));
    // Without grace periods a jump asked for on the ground still jumps.
    walk.movement().coyote_time_sec = 0.0;
    walk.movement().jump_buffer_time_sec = 0.0;
    walk.step(20);
    walk.jump();
    walk.step(1);
    assert!(walk.run().velocity_mps.y > 2.0);
    let (mut air_ticks, mut ticks_at_ceiling, mut before) = (0, 0, walk.height_m());
    while !walk.run().is_grounded {
        walk.step(1);
        let height = walk.height_m();
        ticks_at_ceiling += usize::from(height > 0.3 && (height - before).abs() < 1e-3);
        before = height;
        air_ticks += 1;
        assert!(air_ticks < 40);
    }
    assert!(ticks_at_ceiling <= 2);
}

#[test]
fn a_character_rides_what_moves_under_it() {
    for velocity in [[0.0, 1.5, 0.0], [0.0, -1.5, 0.0], [2.0, 0.0, 1.0]] {
        let mut walk = Walk::new();
        let lift = (walk.stage).spawn_body([0.0, 9.9, 0.0], box_of([2.0, 0.1, 2.0]), kinematic());
        walk.stage.place_character(walk.walker, [0.5, 10.0, 0.0]);
        walk.step(10);
        assert!(walk.run().is_grounded);
        let offset = |walk: &Walk| {
            let (rider, lift) = (walk.stage.position(walk.walker), walk.stage.position(lift));
            rider.offset_from(lift)
        };
        drive(&mut walk.stage, lift, velocity, 1);
        let before = offset(&walk);
        drive(&mut walk.stage, lift, velocity, 120);
        let slipped = (offset(&walk) - before).length();
        assert!(slipped < 0.005, "it slipped {slipped} m at {velocity:?}");
        assert!(walk.run().is_grounded);
        assert!(walk.run().speed_over_ground_mps < 0.05);
        let carried = walk.run().ground_velocity_mps;
        assert_near(carried.x.into(), velocity[0], 0.01);
        assert_near(carried.y.into(), velocity[1], 0.01);
    }
}

#[test]
fn a_character_turns_with_a_platform_and_keeps_its_place_on_it() {
    let mut walk = Walk::new();
    let platform = (walk.stage).spawn_body([0.0, 0.9, 0.0], box_of([4.0, 0.1, 4.0]), kinematic());
    walk.stage.place_character(walk.walker, [3.0, 1.0, 0.0]);
    walk.step(10);
    let mut places = Vec::new();
    for tick in 1..=240_u8 {
        let yaw = f32::from(tick) / 60.0;
        walk.stage.edit(platform, |transform| {
            transform.rotation = Quat::from_axis_angle(Vec3::Y, yaw);
        });
        walk.step(1);
        let at = walk.stage.position(walk.walker);
        let angle = (-at.z).atan2(at.x).rem_euclid(std::f64::consts::TAU);
        places.push((at.x.hypot(at.z), angle));
    }
    let [start, end] = [places[20], places[239]];
    assert_near(end.0, start.0, 0.002);
    assert_near(end.1 - start.1, 219.0 / 60.0, 0.005);
}

#[test]
fn a_teleported_platform_leaves_the_character_behind() {
    let mut walk = Walk::new();
    let platform = (walk.stage).spawn_body([0.0, 0.9, 0.0], box_of([2.0, 0.1, 2.0]), kinematic());
    walk.stage.place_character(walk.walker, [0.0, 1.0, 0.0]);
    walk.step(10);
    walk.stage.edit(platform, |transform| {
        transform.position = place([50.0, 0.9, 0.0]);
        transform.mark_teleported();
    });
    walk.step(60);
    assert_near(walk.stage.position(walk.walker).x, 0.0, 1e-3);
    assert_near(walk.height_m(), 0.0, 0.01);
}

#[test]
fn a_character_pushes_a_light_box_and_not_a_heavy_one() {
    let pushed = |mass_kg: f32| {
        let mut walk = Walk::new();
        let body = RigidBody {
            mass_kg,
            ..RigidBody::default()
        };
        let pushed = (walk.stage).spawn_body([0.0, 0.5, -2.0], box_of([0.5; 3]), body);
        walk.walk(0.0, 1.0, 2.0);
        walk.step(180);
        -2.0 - walk.stage.position(pushed).z
    };
    let (light, heavy) = (pushed(20.0), pushed(5000.0));
    assert!(light > 1.0, "the light one moved {light} m");
    assert!(heavy < 0.05, "the heavy one moved {heavy} m");
}

#[test]
fn a_box_sleeps_under_a_character_and_a_plank_tips_under_its_weight() {
    let mut walk = Walk::new();
    let crate_body =
        (walk.stage).spawn_body([0.0, 0.5, 0.0], box_of([0.5; 3]), RigidBody::default());
    walk.stage.place_character(walk.walker, [0.0, 1.0, 0.0]);
    walk.step(300);
    assert_near(walk.height_m(), 1.0, 0.02);
    assert!(!walk.stage.physics().world().is_body_active(crate_body));

    walk.stage
        .spawn([20.0, 0.25, 0.0], box_of([0.1, 0.25, 1.0]));
    let plank = box_of([2.0, 0.05, 0.5]);
    let plank = walk
        .stage
        .spawn_body([20.0, 0.55, 0.0], plank, RigidBody::default());
    walk.step(120);
    walk.stage.place_character(walk.walker, [21.5, 0.65, 0.0]);
    walk.step(120);
    let slope = walk.stage.world.expect::<Transform>(plank).right().y;
    assert!(slope < -0.1, "the plank leans by {slope}");
}

#[test]
fn a_character_pushes_another_ahead_and_walks_through_one_that_collides_with_none() {
    let ahead_m = |blocks: bool| {
        let mut walk = Walk::new();
        let standing = walk.stage.spawn_character([0.0, 0.0, -1.5]);
        let movement = walk.stage.world.get_mut::<CharacterMovement>(standing);
        movement.unwrap().collides_with_characters = blocks;
        walk.walk(0.0, 1.0, 1.6);
        walk.step(150);
        let walked = walk.stage.position(walk.walker).z;
        (walked, walked - walk.stage.position(standing).z)
    };
    let (walked, ahead) = ahead_m(true);
    assert!(ahead > 0.5 && walked < -1.5, "{ahead} m ahead at {walked}");
    assert!(ahead_m(false).1 < -1.0);
}

#[test]
fn a_character_is_stopped_only_by_layers_that_list_characters() {
    let mut stage = Stage::new();
    let layers = br#"{"layers": {"blocks_characters": {"collides_with": ["character"]},
        "ignores_characters": {"collides_with": ["default"]}}}"#;
    let layers = Json::parse(layers).unwrap();
    stage.world.patch_tuning("physics_layers", &layers).unwrap();
    stage.floor();
    let [stopped, passed] =
        [(-5.0, "blocks_characters"), (5.0, "ignores_characters")].map(|(x, layer)| {
            let wall = Collider {
                layer: StringId::new(layer),
                ..box_of([1.0, 1.0, 0.25])
            };
            stage.spawn([x, 1.0, -2.0], wall);
            let walker = stage.spawn_character([x, 0.0, 0.0]);
            let input = stage.world.get_mut::<CharacterMoveInput>(walker).unwrap();
            input.move_input = Vec2::new(0.0, 1.0);
            input.move_speed_mps = 4.0;
            walker
        });
    stage.step(120);
    assert!(stage.position(stopped).z > -2.0);
    assert!(stage.position(passed).z < -3.0);
}

#[test]
fn a_changed_character_field_reaches_that_character_only() {
    let mut stage = Stage::new();
    stage.floor();
    let changed = stage.spawn_character([-3.0, 0.0, 0.0]);
    let other = stage.spawn_character([3.0, 0.0, 0.0]);
    let top = |stage: &Stage, x: f64| {
        let ray = Raycast {
            origin: place([x, 5.0, 0.0]),
            ..Raycast::default()
        };
        stage.physics().raycast_closest(&ray).unwrap().position.y
    };
    stage.step(20);
    let before = top(&stage, -3.0);
    assert_near(before, 1.8, 0.05);
    let movement = stage.world.get_mut::<CharacterMovement>(changed).unwrap();
    movement.standing_cylinder_half_height_m -= 0.2;
    movement.jump_velocity_mps = 3.0;
    stage.step(2);
    assert_near(top(&stage, -3.0), before - 0.4, 0.02);
    assert_near(top(&stage, 3.0), before, 0.02);
    for entity in [changed, other] {
        let target = stage.world.entities().make_ref(entity);
        stage.world.send_request(CharacterJumpRequest { target });
    }
    stage.step(1);
    let rise = |entity| {
        let runtime = stage.world.expect::<CharacterMovementRuntime>(entity);
        f64::from(runtime.velocity_mps.y)
    };
    assert_near(rise(changed), 3.0, 0.3);
    assert_near(rise(other), 5.4, 0.3);
}

#[test]
fn a_character_has_one_body_and_none_while_something_else_moves_it() {
    let mut walk = Walk::new();
    (walk.stage.world).insert(walk.walker, ball_of(0.5));
    walk.step(30);
    assert_eq!(walk.stage.physics().world().total_body_count(), 2);
    assert!(
        walk.stage
            .world
            .get::<RigidBodyRuntime>(walk.walker)
            .is_none()
    );
    let sees_character = |walk: &Walk| {
        let physics = walk.stage.physics();
        let layers = physics.world().layer_mask([StringId::new(CHARACTER_LAYER)]);
        let ray = Raycast {
            origin: place([0.0, 0.9, -2.0]),
            direction: Vec3::new(0.0, 0.0, 1.0),
            max_distance_m: 5.0,
            filter: PhysicsQueryFilter {
                layers,
                ..PhysicsQueryFilter::default()
            },
        };
        physics.raycast_closest(&ray).map(|hit| hit.entity)
    };
    assert_eq!(sees_character(&walk), Some(walk.walker));

    let sensor = walk.stage.spawn([0.0, 0.9, 0.0], box_of([1.0; 3]));
    walk.stage.world.insert(sensor, Sensor::default());
    walk.step(1);
    let entered = walk.stage.world.messages::<SensorEnteredMessage>();
    assert_eq!(entered.len(), 1);
    assert_eq!(
        (entered[0].sensor.entity, entered[0].other.entity),
        (Some(sensor), Some(walk.walker))
    );
    walk.stage.world.despawn(sensor);

    (walk.stage.world).insert(walk.walker, CharacterExternalControl {});
    walk.step(1);
    assert_eq!(sees_character(&walk), None);
    walk.stage.world.despawn(walk.walker);
    walk.step(1);
    assert_eq!(walk.stage.physics().world().total_body_count(), 1);
}

#[test]
fn a_moving_wall_takes_the_character_along() {
    for speed in [0.5, 1.5, 4.0] {
        let mut walk = Walk::new();
        let wall = (walk.stage).spawn_body([0.0, 1.0, 2.0], box_of([2.0, 1.0, 0.1]), kinematic());
        walk.step(10);
        for tick in 0..120 {
            drive(&mut walk.stage, wall, [0.0, 0.0, -speed], 1);
            let gap = walk.stage.position(wall).z - 0.1 - walk.stage.position(walk.walker).z;
            assert!(gap > 0.3, "{speed} m/s, tick {tick}: {gap} m");
        }
        assert_near(walk.height_m(), 0.0, 0.05);
    }
}

fn turned_box(stage: &mut Stage, at: [f64; 3], half_extents_m: [f32; 3], turn: Quat) {
    let body = stage.spawn(at, box_of(half_extents_m));
    stage.edit(body, |transform| transform.rotation = turn);
}

#[test]
fn a_character_slides_along_a_wall_on_ground_that_leans() {
    // Down to the wall and up along it, then the other way around.
    for lean_deg in [10.0_f32, -10.0] {
        let mut walk = Walk::new();
        let lean = Quat::from_axis_angle(Vec3::new(-0.83, 0.0, 0.56), lean_deg.to_radians());
        turned_box(&mut walk.stage, [0.0, 4.0, 0.0], [20.0, 0.5, 20.0], lean);
        (walk.stage).spawn([0.0, 5.0, -2.1], box_of([20.0, 5.0, 0.1]));
        (walk.stage).place_character(walk.walker, [-4.0, 5.2, -1.0]);
        walk.step(30);
        let start = walk.stage.position(walk.walker);
        walk.walk(0.35, 0.94, 7.0);
        walk.step(120);
        let gone = walk.stage.position(walk.walker).x - start.x;
        assert!(
            gone > 3.0 && walk.run().is_grounded,
            "{lean_deg} degrees: {gone} m"
        );
    }
}

#[test]
fn a_character_that_runs_into_a_corner_stands_still_there() {
    let mut walk = Walk::new();
    for side in [-1.0_f32, 1.0] {
        let turn = Quat::from_axis_angle(Vec3::Y, side * 40.0_f32.to_radians());
        let at = [f64::from(side) * 1.5, 1.5, -3.0];
        turned_box(&mut walk.stage, at, [3.0, 1.5, 0.1], turn);
    }
    walk.walk(0.1, 1.0, 7.0);
    walk.step(120);
    for tick in 0..60 {
        let before = walk.stage.position(walk.walker);
        walk.step(1);
        let moved = walk.stage.position(walk.walker).distance_to(before);
        assert!(moved < 1e-3, "tick {tick}: it moved {moved} m");
    }
}

#[test]
fn a_ditch_of_two_steep_slopes_holds_a_character_up_and_lets_it_jump_out() {
    let mut walk = Walk::new();
    for side in [-1.0_f32, 1.0] {
        let turn = Quat::from_axis_angle(Vec3::NEG_Z, side * -60.0_f32.to_radians());
        let at = [f64::from(side), 2.0, 0.0];
        turned_box(&mut walk.stage, at, [2.0, 0.1, 5.0], turn);
    }
    (walk.stage).place_character(walk.walker, [0.1, 3.0, 0.0]);
    walk.step(90);
    let height_m = walk.height_m();
    assert!(height_m > 0.1, "it stands on the floor below");
    assert!(walk.run().is_grounded && walk.run().velocity_mps.length() < 0.1);
    walk.jump();
    walk.step(15);
    assert!(walk.height_m() > height_m + 0.5);
}

#[test]
fn a_character_that_touches_a_wall_gets_along_it_from_every_distance() {
    // The wall and the floor are both touched at once at a different place in the gap each time.
    for thousandth in 0..40_u8 {
        let mut walk = Walk::new();
        (walk.stage).spawn([0.0, 1.5, -2.1], box_of([50.0, 1.5, 0.1]));
        let z = -1.65 + 0.001 * f64::from(thousandth);
        walk.stage.place_character(walk.walker, [7.148, 0.0, z]);
        walk.step(10);
        walk.walk(-0.74, 0.67, 4.0);
        walk.step(60);
        let gone = 7.148 - walk.stage.position(walk.walker).x;
        assert!(gone > 2.0, "from {z}: {gone} m");
    }
}

#[test]
fn a_sensor_on_a_character_goes_with_it_and_finds_what_is_near() {
    let mut stage = Stage::new();
    stage.floor();
    let hero = stage.spawn_character([0.0; 3]);
    stage.world.insert(hero, ball_of(3.0));
    stage.world.insert(hero, Sensor::default());
    let crate_near = stage.spawn_body([1.5, 0.5, 0.0], Collider::default(), kinematic());
    let found = |stage: &Stage| -> Vec<_> {
        let inside = &stage.world.expect::<SensorRuntime>(hero).inside;
        inside.iter().filter_map(|found| found.entity).collect()
    };
    stage.step(5);
    assert_eq!(found(&stage), [crate_near]);
    // It still stands on the floor, with its own capsule.
    let bounds = stage.physics().world().body_bounds(hero).next().unwrap();
    assert!(bounds.half_extents_m.y < 1.5);
    assert_near(stage.position(hero).y, 0.0, 0.05);

    stage.world.send_request(TeleportRequest {
        target: stage.world.entities().make_ref(hero),
        position: place([20.0, 0.0, 0.0]),
        rotation: Quat::IDENTITY,
    });
    stage.step(2);
    assert_eq!(found(&stage), []);
}

#[test]
fn a_collider_on_a_character_is_told_once() {
    let mut walk = Walk::new();
    (walk.stage.world).insert(walk.walker, ball_of(0.5));
    let ((), logs) = capture(|| walk.step(30));
    let told = logs.iter().filter(|(_, text)| text.contains("own capsule"));
    assert_eq!(told.count(), 1);
}

#[test]
fn a_character_never_sinks_into_a_flat_floor() {
    let mut stage = Stage::new();
    stage.spawn([0.0, -0.5, 0.0], box_of([4.2, 0.5, 4.2]));
    // On the diagonal of the box, where the edges of the shapes line up.
    let walkers: Vec<EntityId> = (0..40)
        .map(|index| {
            let along = f64::from(index) * 0.17 - 3.4;
            let walker = stage.spawn_character([along, 0.0, -along]);
            let movement = stage.world.get_mut::<CharacterMovement>(walker).unwrap();
            movement.collides_with_characters = false;
            walker
        })
        .collect();
    for tick in 0..3200 {
        let forth = if tick % 200 < 100 { 1.0 } else { -1.0 };
        if tick % 100 == 0 {
            for &walker in &walkers {
                let target = stage.world.entities().make_ref(walker);
                stage.world.send_request(CharacterJumpRequest { target });
            }
        }
        for (index, &walker) in walkers.iter().enumerate() {
            let at = stage.position(walker);
            let input = stage.world.get_mut::<CharacterMoveInput>(walker).unwrap();
            let to_middle = Vec2::new(-at.x as f32, at.z as f32);
            input.move_input = to_middle.clamp_length_max(1.0) * forth;
            input.move_speed_mps = 0.5 + index as f32 * 0.02;
        }
        stage.step(1);
        for &walker in &walkers {
            let at = stage.position(walker);
            assert!(at.y > -0.0005, "tick {tick}: at {at:?}");
        }
    }
}

#[test]
fn a_crate_does_not_hold_a_character_in_a_wall() {
    let mut stage = Stage::new();
    stage.floor();
    stage.spawn([-0.1, 1.5, 0.0], box_of([0.1, 1.5, 5.0]));
    let heavy = RigidBody {
        mass_kg: 300.0,
        ..RigidBody::default()
    };
    stage.spawn_body([1.05, 0.5, 0.0], box_of([0.5, 0.5, 0.5]), heavy);
    // As a body that has just got up between them.
    let walker = stage.spawn_character([0.15, 0.0, 0.0]);
    stage.step(60);
    let radius_m = CharacterMovement::default().capsule_radius_m;
    let at = stage.position(walker);
    assert!(at.x > f64::from(radius_m), "in the wall at {at:?}");
}

#[test]
fn a_crowd_walks_the_same_on_one_and_on_four_threads() {
    let places_on = |threads| {
        let pool = rayon::ThreadPoolBuilder::new().num_threads(threads);
        pool.build().unwrap().install(|| {
            let mut stage = Stage::new();
            stage.spawn([0.0, -0.5, 0.0], box_of([100.0, 0.5, 100.0]));
            stage.spawn([0.0, 1.0, -12.0], box_of([30.0, 1.0, 0.5]));
            stage.spawn_body([3.0, 0.5, 4.0], box_of([0.5; 3]), RigidBody::default());
            // Pairs that run into each other, and between the pairs plenty of room.
            let crowd: Vec<EntityId> = (0_u8..48)
                .map(|index| {
                    let (column, side) = (f64::from(index / 2 % 12), f64::from(index % 2));
                    let row = f64::from(index / 24);
                    let at = [column * 5.0 - 27.0 + side * 1.6, 0.0, row * 12.0];
                    let walker = stage.spawn_character(at);
                    let input = stage.world.get_mut::<CharacterMoveInput>(walker);
                    let input = input.unwrap();
                    input.move_input = Vec2::new(0.4 - 0.8 * side as f32, 0.9);
                    input.move_speed_mps = 2.0 + f32::from(index) * 0.05;
                    walker
                })
                .collect();
            stage.step(300);
            let places = crowd.iter().map(|&walker| stage.position(walker));
            places.collect::<Vec<_>>()
        })
    };
    assert_eq!(places_on(1), places_on(4));
}

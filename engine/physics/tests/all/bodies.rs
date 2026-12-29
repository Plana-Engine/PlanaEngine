//! How bodies move, sleep, wake and follow what is written over them.

use log::Level;
use plana_core::NamedEnum;
use plana_core::asset_path::MeshPath;
use plana_core::json::Json;
use plana_core::logging::capture;
use plana_core::math::{Quat, Vec3};
use plana_core::string_id::StringId;
use plana_physics::components::{
    BodyMotionKind, Collider, ColliderShapeKind, LockedAxes, RigidBody, RigidBodyRuntime, Sensor,
};
use plana_physics::layers::{DEBRIS_LAYER, HITBOX_LAYER};
use plana_physics::physics_world::PhysicsWorld;
use plana_physics::queries::Raycast;
use plana_physics::requests::{SetBodyVelocityRequest, TeleportRequest};
use plana_physics::surface::SurfaceType;
use plana_world::components::Transform;
use plana_world::debug_draw::{DebugDraw, DebugDrawParams, DebugLine};
use plana_world::entity::EntityId;
use plana_world::system::SystemStage;

use crate::{Stage, assert_near, ball_of, box_of, place};

/// A body that nothing pulls or slows down.
fn floating() -> RigidBody {
    RigidBody {
        gravity_scale: 0.0,
        linear_damping_per_sec: 0.0,
        angular_damping_per_sec: 0.0,
        ..RigidBody::default()
    }
}

fn crate_at(stage: &mut Stage, at: [f64; 3]) -> EntityId {
    stage.spawn_body(at, Collider::default(), RigidBody::default())
}

fn moving(motion_kind: BodyMotionKind) -> RigidBody {
    RigidBody {
        motion_kind,
        ..RigidBody::default()
    }
}

fn velocity(stage: &Stage, entity: EntityId) -> Vec3 {
    let runtime = stage.world.expect::<RigidBodyRuntime>(entity);
    runtime.linear_velocity_mps
}

fn spin(stage: &Stage, entity: EntityId) -> Vec3 {
    let runtime = stage.world.expect::<RigidBodyRuntime>(entity);
    runtime.angular_velocity_rad_per_sec
}

fn height_at(stage: &Stage, x: f64, z: f64) -> Option<f64> {
    let ray = Raycast {
        origin: place([x, 10.0, z]),
        max_distance_m: 20.0,
        ..Raycast::default()
    };
    let hit = stage.physics().raycast_closest(&ray)?;
    Some(hit.position.y)
}

fn teleport(stage: &mut Stage, entity: EntityId, at: [f64; 3]) {
    let request = TeleportRequest {
        target: stage.world.entities().make_ref(entity),
        position: place(at),
        rotation: Quat::IDENTITY,
    };
    stage.world.send_request(request);
}

fn set_velocity(stage: &mut Stage, entity: EntityId, linear: Option<Vec3>, angular: Option<Vec3>) {
    let request = SetBodyVelocityRequest {
        target: stage.world.entities().make_ref(entity),
        linear_velocity_mps: linear,
        angular_velocity_rad_per_sec: angular,
    };
    stage.world.send_request(request);
}

fn is_active(stage: &Stage, entity: EntityId) -> bool {
    stage.physics().world().is_body_active(entity)
}

#[test]
fn locked_axes_keep_a_body_from_moving_or_turning_along_them() {
    let mut stage = Stage::new();
    let body = RigidBody {
        gravity_scale: 1.0,
        initial_linear_velocity_mps: Vec3::new(0.0, 0.0, 2.0),
        initial_angular_velocity_rad_per_sec: Vec3::new(0.0, 3.0, 0.0),
        ..floating()
    };
    let free = stage.spawn_body([0.0, 10.0, 0.0], ball_of(0.25), body.clone());
    let locked = stage.spawn_body([5.0, 10.0, 0.0], ball_of(0.25), body);
    let height = LockedAxes {
        lock_translation_y: true,
        ..LockedAxes::default()
    };
    let height_and_turn = LockedAxes {
        lock_rotation_y: true,
        ..height
    };
    stage.world.insert(locked, height_and_turn);
    stage.step(30);
    assert!(stage.position(free).y < 9.0);
    assert!(spin(&stage, free).y > 1.0);
    assert_near(stage.position(locked).y, 10.0, 1e-3);
    assert_near(spin(&stage, locked).y.into(), 0.0, 1e-6);
    assert_near(stage.position(locked).z, 1.0, 0.05);

    stage.world.insert(free, height);
    stage.step(1);
    let held = stage.position(free).y;
    stage.step(10);
    assert_near(stage.position(free).y, held, 1e-3);
}

#[test]
fn a_body_with_every_axis_locked_stays_put_until_one_is_free() {
    let mut stage = Stage::new();
    let crate_body = crate_at(&mut stage, [0.0; 3]);
    let all = LockedAxes {
        lock_translation_x: true,
        lock_translation_y: true,
        lock_translation_z: true,
        lock_rotation_x: true,
        lock_rotation_y: true,
        lock_rotation_z: true,
    };
    stage.world.insert(crate_body, all);
    stage.step(30);
    assert_eq!(stage.position(crate_body).y, 0.0);
    let axes = stage.world.get_mut::<LockedAxes>(crate_body);
    axes.unwrap().lock_translation_y = false;
    stage.step(30);
    assert!(stage.position(crate_body).y < -0.5);
}

#[test]
fn a_body_made_again_for_a_new_layer_keeps_its_velocity_and_matches_a_new_one() {
    let mut stage = Stage::new();
    let axes = LockedAxes {
        lock_translation_y: true,
        lock_rotation_x: true,
        ..LockedAxes::default()
    };
    let body = RigidBody {
        linear_damping_per_sec: 0.4,
        angular_damping_per_sec: 0.3,
        allow_sleeping: false,
        initial_linear_velocity_mps: Vec3::new(0.0, 0.0, 2.0),
        ..RigidBody::default()
    };
    let rebuilt = stage.spawn_body([0.0, 10.0, 0.0], ball_of(0.25), body.clone());
    stage.world.insert(rebuilt, axes.clone());
    stage.step(1);
    assert!(velocity(&stage, rebuilt).z > 1.9);
    let linear = Vec3::new(1.0, 0.0, -3.0);
    let angular = Vec3::new(0.5, 2.0, 0.0);
    set_velocity(&mut stage, rebuilt, Some(linear), Some(angular));
    stage.step(1);
    assert!(velocity(&stage, rebuilt).z < -2.5);

    let debris = StringId::new(DEBRIS_LAYER);
    let collider = stage.world.get_mut::<Collider>(rebuilt);
    collider.unwrap().layer = debris;
    let start = stage.position(rebuilt);
    let as_fast = RigidBody {
        initial_linear_velocity_mps: velocity(&stage, rebuilt),
        initial_angular_velocity_rad_per_sec: spin(&stage, rebuilt),
        ..body
    };
    let collider = Collider {
        layer: debris,
        ..ball_of(0.25)
    };
    let fresh = stage.spawn_body([start.x + 5.0, start.y, start.z], collider, as_fast);
    stage.world.insert(fresh, axes);
    stage.step(20);

    let [linear, angular] =
        [velocity, spin].map(|of| (of(&stage, rebuilt) - of(&stage, fresh)).length());
    assert_near(linear.into(), 0.0, 1e-4);
    assert_near(angular.into(), 0.0, 1e-4);
    assert_near(spin(&stage, rebuilt).x.into(), 0.0, 1e-6);
    let (end, other) = (stage.position(rebuilt), stage.position(fresh));
    assert_near(end.x + 5.0, other.x, 1e-4);
    assert_near(end.y, start.y, 1e-3);
    assert_near(end.z, other.z, 1e-4);
    let hit = stage.physics().raycast_closest(&Raycast {
        origin: place([end.x, 15.0, end.z]),
        ..Raycast::default()
    });
    assert_eq!(hit.unwrap().layer, debris);
}

#[test]
fn a_standing_body_follows_edits_scaling_and_removal_of_its_collider() {
    let mut stage = Stage::new();
    let block = stage.spawn([0.0; 3], Collider::default());
    let height = |stage: &mut Stage| {
        stage.hold(1);
        height_at(stage, 0.0, 0.0)
    };
    let edit = |stage: &mut Stage, change: fn(&mut Collider)| {
        change(stage.world.get_mut::<Collider>(block).unwrap());
    };
    assert_near(height(&mut stage).unwrap(), 0.5, 1e-6);
    edit(&mut stage, |collider| collider.half_extents_m.y = 1.0);
    assert_near(height(&mut stage).unwrap(), 1.0, 1e-6);
    stage.edit(block, |transform| transform.scale.y = 2.0);
    assert_near(height(&mut stage).unwrap(), 2.0, 1e-6);
    edit(&mut stage, |collider| collider.surface = SurfaceType::Metal);
    stage.hold(1);
    let ray = Raycast {
        origin: place([0.0, 10.0, 0.0]),
        ..Raycast::default()
    };
    let hit = stage.physics().raycast_closest(&ray).unwrap();
    assert_eq!(hit.surface, SurfaceType::Metal);
    edit(&mut stage, |collider| collider.enabled = false);
    assert_eq!(height(&mut stage), None);
    edit(&mut stage, |collider| collider.enabled = true);
    assert!(height(&mut stage).is_some());
    stage.world.remove::<Collider>(block);
    assert_eq!(height(&mut stage), None);
}

#[test]
fn a_standing_body_follows_a_turn_of_a_third_of_a_degree() {
    let mut stage = Stage::new();
    let floor = stage.spawn([0.0; 3], box_of([20.0, 0.5, 20.0]));
    let turn_rad = 0.3_f32.to_radians();
    let small_turn = Quat::from_axis_angle(Vec3::new(0.0, 0.0, 1.0), turn_rad);
    let turned = 0.5 + 19.0 * f64::from(turn_rad).tan();
    stage.step(1);
    assert_near(height_at(&stage, 19.0, 0.0).unwrap(), 0.5, 1e-3);
    stage.edit(floor, |transform| transform.rotation = small_turn);
    stage.step(1);
    assert_near(height_at(&stage, 19.0, 0.0).unwrap(), turned, 1e-3);
    stage.edit(floor, |transform| transform.rotation = Quat::IDENTITY);
    let collider = stage.world.get_mut::<Collider>(floor);
    collider.unwrap().local_rotation = small_turn;
    stage.step(1);
    assert_near(height_at(&stage, 19.0, 0.0).unwrap(), turned, 1e-3);
}

#[test]
fn settings_change_a_moving_body_without_its_initial_velocity() {
    let mut stage = Stage::new();
    let mut body = RigidBody {
        allow_sleeping: false,
        initial_linear_velocity_mps: Vec3::new(1.0, 0.0, 0.0),
        ..floating()
    };
    let ball = stage.spawn_body([0.0; 3], Collider::default(), body.clone());
    let mut step_with = |body: &RigidBody| {
        *stage.world.get_mut::<RigidBody>(ball).unwrap() = body.clone();
        stage.step(1);
        velocity(&stage, ball)
    };
    assert_eq!(step_with(&body), Vec3::new(1.0, 0.0, 0.0));
    body.initial_linear_velocity_mps.x = 9.0;
    body.gravity_scale = 1.0;
    let falling = step_with(&body);
    assert_near(falling.x.into(), 1.0, 1e-6);
    assert!(falling.y < 0.0);
    body.gravity_scale = 0.0;
    assert_near(step_with(&body).y.into(), falling.y.into(), 1e-6);
    body.linear_damping_per_sec = 1.0;
    assert!(step_with(&body).x < falling.x);
}

#[test]
fn the_first_step_uses_the_initial_velocity_set_last() {
    for was_kinematic in [false, true] {
        let mut stage = Stage::new();
        let mut body = RigidBody {
            initial_linear_velocity_mps: Vec3::new(1.0, 0.0, 0.0),
            ..floating()
        };
        let ball = stage.spawn_body([0.0; 3], Collider::default(), body.clone());
        stage.hold(1);
        if was_kinematic {
            stage.world.insert(ball, moving(BodyMotionKind::Kinematic));
            stage.hold(1);
        }
        body.initial_linear_velocity_mps.x = 9.0;
        stage.world.insert(ball, body);
        stage.step(1);
        assert_near(velocity(&stage, ball).x.into(), 9.0, 1e-6);
    }
}

#[test]
fn a_velocity_request_changes_only_the_velocity_it_names() {
    let mut stage = Stage::new();
    let ball = stage.spawn_body([0.0; 3], Collider::default(), floating());
    stage.step(1);
    set_velocity(&mut stage, ball, None, Some(Vec3::new(0.0, 8.0, 0.0)));
    stage.step(1);
    assert!(spin(&stage, ball).y > 7.0);
    set_velocity(&mut stage, ball, Some(Vec3::new(3.0, 0.0, 0.0)), None);
    stage.step(1);
    assert!(velocity(&stage, ball).x > 2.5);
    assert!(spin(&stage, ball).y > 7.0);
    set_velocity(&mut stage, ball, Some(Vec3::new(0.0, 0.0, 5.0)), None);
    set_velocity(&mut stage, ball, None, Some(Vec3::ZERO));
    stage.step(1);
    assert!(velocity(&stage, ball).z > 4.5);
    assert_eq!(spin(&stage, ball).y, 0.0);
}

#[test]
fn a_transform_written_over_a_moving_body_is_named_once_and_a_teleport_is_not() {
    let mut stage = Stage::new();
    stage.spawn([0.0, -0.5, 0.0], box_of([50.0, 0.5, 50.0]));
    let crate_body = crate_at(&mut stage, [0.0, 0.6, 0.0]);
    let hero = stage.spawn_character([10.0, 0.0, 0.0]);
    let warnings = |log: &[(Level, String)]| {
        let named = log
            .iter()
            .filter(|(_, text)| text.contains("TeleportRequest"));
        named.count()
    };
    let ((), log) = capture(|| {
        stage.step(30);
        for entity in [crate_body, hero] {
            teleport(&mut stage, entity, [0.0, 5.0, 20.0]);
            stage.step(5);
        }
    });
    assert_eq!(warnings(&log), 0, "{log:?}");
    for entity in [crate_body, hero] {
        let ((), log) = capture(|| {
            for _ in 0..3 {
                stage.edit(entity, |transform| transform.position.x = 5.0);
                stage.step(1);
            }
        });
        assert!(stage.position(entity).x < 1.0);
        assert_eq!(warnings(&log), 1, "{log:?}");
    }
}

#[test]
fn a_new_shape_or_gravity_wakes_a_sleeping_body_and_a_new_friction_does_not() {
    let mut stage = Stage::new();
    let body = RigidBody {
        gravity_scale: 0.0,
        ..RigidBody::default()
    };
    let block = stage.spawn_body([0.0; 3], Collider::default(), body);
    stage.step(150);
    assert!(!is_active(&stage, block));
    let collider = stage.world.get_mut::<Collider>(block).unwrap();
    collider.override_friction = 0.23;
    collider.override_restitution = 0.48;
    stage.step(1);
    assert!(!is_active(&stage, block));
    let collider = stage.world.get_mut::<Collider>(block);
    collider.unwrap().half_extents_m.y = 1.0;
    stage.step(1);
    assert!(is_active(&stage, block));
    stage.step(150);
    assert!(!is_active(&stage, block));
    let body = stage.world.get_mut::<RigidBody>(block);
    body.unwrap().gravity_scale = 1.0;
    stage.step(30);
    assert!(stage.position(block).y < -0.5);
}

#[test]
fn a_sleeping_body_falls_once_an_axis_that_held_it_is_free() {
    let mut stage = Stage::new();
    let block = crate_at(&mut stage, [0.0; 3]);
    let height = LockedAxes {
        lock_translation_y: true,
        ..LockedAxes::default()
    };
    stage.world.insert(block, height);
    stage.step(150);
    assert!(!is_active(&stage, block));
    let axes = stage.world.get_mut::<LockedAxes>(block);
    axes.unwrap().lock_translation_y = false;
    stage.step(30);
    assert!(stage.position(block).y < -0.5);
}

#[test]
fn a_sleeping_body_falls_once_the_one_under_it_is_teleported_away() {
    let mut stage = Stage::new();
    stage.spawn([0.0; 3], Collider::default());
    let lower = crate_at(&mut stage, [0.0, 1.0, 0.0]);
    let upper = crate_at(&mut stage, [0.0, 2.0, 0.0]);
    stage.step(240);
    assert_eq!(stage.physics().world().active_body_count(), 0);
    teleport(&mut stage, lower, [10.0, 1.0, 0.0]);
    stage.step(60);
    assert_near(stage.position(upper).y, 1.0, 0.05);
}

#[test]
fn a_sleeping_body_falls_once_what_it_rests_on_is_gone_or_moved() {
    let mut stage = Stage::new();
    let removed = stage.spawn([0.0; 3], Collider::default());
    let moved = stage.spawn([10.0, 0.0, 0.0], Collider::default());
    let on_removed = crate_at(&mut stage, [0.0, 1.0, 0.0]);
    let on_moved = crate_at(&mut stage, [10.0, 1.0, 0.0]);
    stage.step(150);
    assert_eq!(stage.physics().world().active_body_count(), 0);
    stage.world.despawn(removed);
    stage.put(moved, [20.0, 0.0, 0.0]);
    stage.step(30);
    assert!(stage.position(on_removed).y < 0.5);
    assert!(stage.position(on_moved).y < 0.5);
}

#[test]
fn a_kinematic_body_stops_where_its_transform_stops() {
    let mut stage = Stage::new();
    let kinematic = moving(BodyMotionKind::Kinematic);
    let platform = stage.spawn_body([0.0, 5.0, 0.0], ball_of(0.25), kinematic);
    stage.step(1);
    for tick in 1..=10 {
        stage.put(platform, [0.1 * f64::from(tick), 5.0, 0.0]);
        stage.step(1);
    }
    stage.step(30);
    let speed_mps = stage.physics().world().linear_velocity(platform).length();
    assert_near(speed_mps.into(), 0.0, 1e-4);
    assert_near(height_at(&stage, 1.0, 0.0).unwrap(), 5.25, 1e-3);
    assert_near(stage.position(platform).x, 1.0, 1e-6);
}

#[test]
fn a_kinematic_body_marked_as_teleported_pushes_nothing() {
    for jump_m in [2.0, 50.0] {
        let mut stage = Stage::new();
        let kinematic = moving(BodyMotionKind::Kinematic);
        let platform = stage.spawn_body([0.0, 5.0, 0.0], box_of([1.0, 0.25, 1.0]), kinematic);
        let load = box_of([0.25; 3]);
        let load = stage.spawn_body([0.0, 5.5, 0.0], load, RigidBody::default());
        stage.step(30);
        stage.edit(platform, |transform: &mut Transform| {
            transform.position.x = jump_m;
            transform.mark_teleported();
        });
        stage.step(1);
        let speed_mps = stage.physics().world().linear_velocity(platform).length();
        assert_near(speed_mps.into(), 0.0, 1e-4);
        assert_near(velocity(&stage, load).x.into(), 0.0, 1e-3);
        assert_near(height_at(&stage, jump_m, 0.0).unwrap(), 5.25, 1e-3);
        stage.step(30);
        assert!(stage.position(load).y < 5.0);
    }
}

#[test]
fn a_flat_mesh_moves_as_a_kinematic_or_dynamic_body() {
    let shapes = [
        ColliderShapeKind::ConvexHull,
        ColliderShapeKind::StaticTriangleMesh,
    ];
    for motion_kind in [BodyMotionKind::Kinematic, BodyMotionKind::Dynamic] {
        for shape in shapes {
            let mut stage = Stage::new();
            let plane = Collider {
                shape,
                mesh_asset_path: Some(MeshPath::from_text("engine://primitives/plane")),
                ..Collider::default()
            };
            let plane = stage.spawn_body([0.0; 3], plane, moving(motion_kind));
            for mass_kg in [25.0, 3.0] {
                stage.world.get_mut::<RigidBody>(plane).unwrap().mass_kg = mass_kg;
                stage.step(30);
                assert!(stage.world.expect::<RigidBodyRuntime>(plane).had_body);
                assert!(stage.position(plane).y.is_finite());
            }
            let falls = motion_kind == BodyMotionKind::Dynamic;
            assert_eq!(stage.position(plane).y < -1.0, falls);
        }
    }
}

#[test]
fn an_enormous_body_is_still_made_and_pushed() {
    let shapes = [
        ColliderShapeKind::Box,
        ColliderShapeKind::Sphere,
        ColliderShapeKind::Capsule,
        ColliderShapeKind::ConvexHull,
    ];
    for shape in shapes {
        for scale in [1.0e7, 1.0e8, 1.0e12] {
            for local_offset_m in [Vec3::ZERO, Vec3::new(0.3, 0.2, 0.1)] {
                for grows_later in [false, true] {
                    let mut stage = Stage::new();
                    let collider = Collider {
                        shape,
                        mesh_asset_path: Some(MeshPath::from_text("engine://primitives/box")),
                        local_offset_m,
                        ..Collider::default()
                    };
                    let body = stage.spawn_body([0.0; 3], collider, floating());
                    if grows_later {
                        stage.step(1);
                    }
                    stage.edit(body, |transform| transform.scale = Vec3::splat(scale));
                    stage.step(1);
                    let push = Vec3::new(2.0, 0.0, 0.0);
                    set_velocity(&mut stage, body, Some(push), None);
                    stage.step(1);
                    assert_eq!(velocity(&stage, body), push, "{shape:?} {scale}");
                }
            }
        }
    }
}

pub fn draw(stage: &mut Stage) -> Vec<DebugLine> {
    let params = DebugDrawParams {
        physics_colliders: true,
        ..DebugDrawParams::default()
    };
    stage.world.set_resource(params);
    (stage.scheduler)
        .run_stage(SystemStage::Extract, &mut stage.world)
        .unwrap();
    let lines = stage.world.service::<DebugDraw>().unwrap();
    lines.lines().to_vec()
}

#[test]
fn every_kind_of_shape_is_drawn_and_inspected() {
    let mut stage = Stage::new();
    let mesh = MeshPath::from_text("engine://primitives/ramp");
    for (x, (_, shape)) in ColliderShapeKind::ALL.iter().enumerate() {
        let mut one = Stage::new();
        let collider = Collider {
            shape: *shape,
            mesh_asset_path: Some(mesh.clone()),
            ..Collider::default()
        };
        one.spawn([x as f64, 0.0, 0.0], collider);
        one.step(1);
        assert!(draw(&mut one).len() >= 9, "{shape:?}");
    }
    let body = crate_at(&mut stage, [0.0, 5.0, 0.0]);
    let hero = stage.spawn_character([5.0, 0.0, 0.0]);
    stage.step(1);
    let physics = stage.world.resource::<PhysicsWorld>().unwrap();
    let shown = physics.inspect(&stage.world);
    assert_eq!(shown["total_bodies"], Json::from(2));
    assert_eq!(shown["characters"][0]["state"], Json::from("Falling"));
    let shown = physics.inspect_entity(&stage.world, body);
    assert_eq!(shown["RigidBody"]["layer"], Json::from("default"));
    let shown = physics.inspect_entity(&stage.world, hero);
    assert_eq!(shown["character"]["grounded"], Json::from(false));
}

#[test]
fn two_edits_in_a_pause_keep_the_velocity() {
    let mut stage = Stage::new();
    let ball = stage.spawn_body([0.0; 3], Collider::default(), floating());
    stage.step(5);
    let linear = Vec3::new(0.0, 0.0, -6.0);
    let request = SetBodyVelocityRequest {
        target: stage.world.entities().make_ref(ball),
        linear_velocity_mps: Some(linear),
        angular_velocity_rad_per_sec: None,
    };
    stage.world.send_request(request);
    stage.step(5);
    assert_near(velocity(&stage, ball).z.into(), -6.0, 1e-3);
    // An edit and its undo.
    for layer in [DEBRIS_LAYER, "default"] {
        stage.world.get_mut::<Collider>(ball).unwrap().layer = StringId::new(layer);
        stage.hold(1);
    }
    stage.step(1);
    assert_near(velocity(&stage, ball).z.into(), -6.0, 1e-3);
}

#[test]
fn body_switched_off_and_on_does_not_go_on_with_its_old_velocity() {
    let mut stage = Stage::new();
    let body = RigidBody {
        initial_linear_velocity_mps: Vec3::new(5.0, 0.0, 0.0),
        ..floating()
    };
    let ball = stage.spawn_body([0.0; 3], Collider::default(), body);
    stage.step(5);
    // Picked up, carried for two seconds and put down.
    stage.world.get_mut::<RigidBody>(ball).unwrap().enabled = false;
    stage.step(1);
    stage.put(ball, [0.0, 0.0, 10.0]);
    stage.step(120);
    let shown = velocity(&stage, ball).length();
    assert_near(shown.into(), 0.0, 1e-3);
    stage.world.get_mut::<RigidBody>(ball).unwrap().enabled = true;
    stage.step(1);
    assert_near(velocity(&stage, ball).x.into(), 0.0, 1e-3);
}

#[test]
fn what_rests_on_a_body_falls_when_its_layer_no_longer_holds_it() {
    let become_sensor = |stage: &mut Stage, shelf: EntityId| {
        stage.world.insert(shelf, Sensor::default());
    };
    let become_hitbox = |stage: &mut Stage, shelf: EntityId| {
        let collider = stage.world.get_mut::<Collider>(shelf);
        collider.unwrap().layer = StringId::new(HITBOX_LAYER);
    };
    for change in [become_sensor, become_hitbox] {
        let mut stage = Stage::new();
        let shelf = moving(BodyMotionKind::Kinematic);
        let shelf = stage.spawn_body([0.0, 5.0, 0.0], box_of([1.0, 0.25, 1.0]), shelf);
        let load = stage.spawn_body([0.0, 5.5, 0.0], box_of([0.25; 3]), RigidBody::default());
        stage.step(240);
        assert_near(stage.position(load).y, 5.5, 0.02);
        change(&mut stage, shelf);
        stage.step(60);
        assert!(stage.position(load).y < 4.0);
    }
}

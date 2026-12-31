//! Ticks after a snapshot is restored run as they did the first time.

use plana_core::math::{Vec2, Vec3};
use plana_physics::character::{CharacterMoveInput, CharacterMovementRuntime};
use plana_physics::components::{Collider, RigidBody};
use plana_physics::physics_world::PhysicsWorld;
use plana_physics::requests::CharacterLaunchRequest;
use plana_world::components::Transform;
use plana_world::entity::EntityId;

use crate::{Stage, box_of};

fn spawn_box(stage: &mut Stage, at: [f64; 3]) -> EntityId {
    let body = RigidBody {
        mass_kg: 20.0,
        ..RigidBody::default()
    };
    stage.spawn_body(at, box_of([0.4; 3]), body)
}

fn spawn_walker(stage: &mut Stage, at: [f64; 3], move_input: Vec2) -> EntityId {
    let walker = stage.spawn_character(at);
    let input = CharacterMoveInput {
        move_input,
        ..CharacterMoveInput::default()
    };
    stage.world.insert(walker, input);
    walker
}

/// Every place and character velocity after each tick, so two runs match only if every tick did.
type Trace = Vec<(Transform, Option<Vec3>)>;

/// One tick, after which `trace` has the state of everything.
fn tick(stage: &mut Stage, trace: &mut Trace) {
    stage.step(1);
    for entity in stage.world.entities().all() {
        if let Some(transform) = stage.world.get::<Transform>(entity) {
            let runtime = stage.world.get::<CharacterMovementRuntime>(entity);
            let velocity = runtime.map(|runtime| runtime.velocity_mps);
            trace.push((transform.clone(), velocity));
        }
    }
}

/// Runs from the same snapshot again and again, the last time in physics that starts empty.
fn assert_repeats(stage: &mut Stage, play_on: impl Fn(&mut Stage) -> Trace) {
    let saved = stage.world.capture_snapshot().unwrap();
    let first_time = play_on(stage);
    for is_empty in [false, false, true] {
        if is_empty {
            stage.world.resource_mut::<PhysicsWorld>().unwrap().reset();
        }
        stage.world.restore_snapshot(&saved).unwrap();
        assert!(play_on(stage) == first_time, "a run went another way");
    }
}

#[test]
fn bodies_and_a_character_move_as_they_did() {
    let mut stage = Stage::new();
    stage.spawn([0.0, -0.5, 0.0], box_of([30.0, 0.5, 30.0]));
    let boxes: Vec<_> = (0..5)
        .map(f64::from)
        .map(|index| spawn_box(&mut stage, [0.3 * index, 0.5 + 0.9 * index, -3.0]))
        .collect();
    let walker = spawn_walker(&mut stage, [0.0; 3], Vec2::new(0.0, 1.0));
    stage.step(45);
    assert_repeats(&mut stage, |stage| {
        let mut trace = Trace::new();
        for index in 0..150 {
            match index {
                10 => {
                    spawn_box(stage, [0.0, 3.0, -2.0]);
                }
                30 => stage.world.despawn(boxes[1]),
                50 => {
                    let collider = stage.world.get_mut::<Collider>(boxes[3]);
                    collider.unwrap().half_extents_m = Vec3::new(0.6, 0.3, 0.6);
                }
                70 => {
                    let input = stage.world.get_mut::<CharacterMoveInput>(walker);
                    input.unwrap().move_input = Vec2::new(1.0, 0.0);
                }
                90 => {
                    let launch = CharacterLaunchRequest {
                        target: stage.world.entities().make_ref(walker),
                        velocity_mps: Vec3::new(0.0, 5.0, 0.0),
                        keep_horizontal: true,
                    };
                    stage.world.send_request(launch);
                }
                _ => {}
            }
            tick(stage, &mut trace);
        }
        trace
    });
}

#[test]
fn bodies_made_after_it_move_as_they_did() {
    let mut stage = Stage::new();
    stage.spawn([0.0, -0.5, 0.0], box_of([30.0, 0.5, 30.0]));
    let spawn_pile = |stage: &mut Stage, x: f64| -> Vec<EntityId> {
        (0..6)
            .map(|index| {
                let (column, height) = (f64::from(index % 3), f64::from(index));
                spawn_box(stage, [x + 0.2 * column, 0.5 + 0.7 * height, 0.0])
            })
            .collect()
    };
    // Bodies that are gone before the snapshot leave ids behind for the next ones to take.
    let gone = spawn_pile(&mut stage, 0.0);
    stage.step(1);
    for index in [2, 0, 3] {
        stage.world.despawn(gone[index]);
        stage.step(1);
    }
    assert_repeats(&mut stage, |stage| {
        let mut trace = Trace::new();
        let pile = spawn_pile(stage, 0.1);
        for index in 0..120 {
            if index == 40 {
                stage.world.despawn(pile[1]);
                stage.world.despawn(pile[4]);
            }
            if index == 60 {
                spawn_pile(stage, -0.2);
            }
            tick(stage, &mut trace);
        }
        trace
    });
}

#[test]
fn characters_made_or_gone_after_it_come_back_as_they_were() {
    let mut stage = Stage::new();
    stage.spawn([0.0, -0.5, 0.0], box_of([30.0, 0.5, 30.0]));
    let first = spawn_walker(&mut stage, [-1.5, 0.0, 0.0], Vec2::new(1.0, 0.0));
    spawn_walker(&mut stage, [1.5, 0.0, 0.1], Vec2::new(-1.0, 0.0));
    spawn_walker(&mut stage, [0.0, 0.0, 1.5], Vec2::new(0.0, 1.0));
    spawn_box(&mut stage, [0.0, 0.5, -1.5]);
    stage.step(30);
    assert_repeats(&mut stage, |stage| {
        let mut trace = Trace::new();
        for index in 0..120 {
            if index == 40 {
                stage.world.despawn(first);
                spawn_box(stage, [0.5, 2.0, 0.0]);
            }
            if index == 60 {
                spawn_walker(stage, [-2.0, 0.0, 0.0], Vec2::new(1.0, 0.0));
            }
            tick(stage, &mut trace);
        }
        trace
    });
}

#[test]
fn a_snapshot_stays_as_it_was_while_the_world_goes_on_at_once() {
    let mut stage = Stage::new();
    stage.spawn([0.0, -0.5, 0.0], box_of([30.0, 0.5, 30.0]));
    for index in 0..40 {
        let across = 0.3 * f64::from(index % 7);
        spawn_box(&mut stage, [across, 0.5 + 0.5 * f64::from(index), 0.0]);
    }
    let play_on = |stage: &mut Stage| {
        let mut trace = Trace::new();
        (0..5).for_each(|_| tick(stage, &mut trace));
        trace
    };
    let mut moments = Vec::new();
    for _ in 0..20 {
        let saved = stage.world.capture_snapshot().unwrap();
        let same = stage.world.capture_snapshot().unwrap();
        moments.push((saved, same, play_on(&mut stage)));
    }
    for (saved, same, first_time) in moments.iter().rev() {
        for saved in [saved, same, saved] {
            stage.world.restore_snapshot(saved).unwrap();
            // Of a world that was just restored, and that nothing has changed yet.
            let again = stage.world.capture_snapshot().unwrap();
            assert!(play_on(&mut stage) == *first_time, "it went another way");
            stage.world.restore_snapshot(&again).unwrap();
            assert!(play_on(&mut stage) == *first_time, "it went another way");
        }
    }
}

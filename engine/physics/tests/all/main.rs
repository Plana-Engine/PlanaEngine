//! Tests of the bodies, characters and ragdolls of a small world, stepped by hand.

mod bodies;
mod breaking;
mod characters;
mod colliders;
mod components;
mod contacts;
mod hit_characters;
mod queries;
mod ragdolls;
mod random_rooms;
mod sensors;
mod snapshots;
mod terrain;
mod walking;

use plana_core::math::{Vec3, WorldPosition};
use plana_physics::character::{CharacterMoveInput, CharacterMovement};
use plana_physics::components::{Collider, ColliderShapeKind, RigidBody};
use plana_physics::physics_world::PhysicsWorld;
use plana_physics::queries::Physics;
use plana_physics::teleports::teleport_to_edited_transform;
use plana_world::components::Transform;
use plana_world::entity::EntityId;
use plana_world::scheduler::Scheduler;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::World;

/// A world with physics, stepped by hand.
struct Stage {
    world: World,
    scheduler: Scheduler,
    ticks_per_sec: f32,
}

impl Stage {
    fn new() -> Self {
        Self::with(PhysicsWorld::new(None))
    }

    fn with(physics: PhysicsWorld) -> Self {
        let mut world = World::new(1);
        let mut scheduler = Scheduler::default();
        physics.add_to(&mut world, &mut scheduler);
        Self {
            world,
            scheduler,
            ticks_per_sec: 60.0,
        }
    }

    fn step(&mut self, ticks: usize) {
        self.world.set_resource(FixedTime {
            delta_sec: 1.0 / self.ticks_per_sec,
            ..FixedTime::default()
        });
        self.run(ticks);
    }

    /// Ticks in a pause, in which no time passes.
    fn hold(&mut self, ticks: usize) {
        self.world.set_resource(FixedTime {
            delta_sec: 0.0,
            ..FixedTime::default()
        });
        self.run(ticks);
    }

    fn run(&mut self, ticks: usize) {
        for _ in 0..ticks {
            self.world.clear_messages();
            self.scheduler
                .run_stage(SystemStage::Physics, &mut self.world)
                .unwrap();
        }
    }

    fn physics(&self) -> Physics<'_> {
        Physics::of(&self.world).unwrap()
    }

    fn spawn(&mut self, at: [f64; 3], collider: Collider) -> EntityId {
        let entity = self.world.spawn("body");
        let transform = Transform {
            position: place(at),
            ..Transform::default()
        };
        self.world.insert(entity, transform);
        self.world.insert(entity, collider);
        entity
    }

    fn spawn_body(&mut self, at: [f64; 3], collider: Collider, body: RigidBody) -> EntityId {
        let entity = self.spawn(at, collider);
        self.world.insert(entity, body);
        entity
    }

    fn spawn_character(&mut self, at: [f64; 3]) -> EntityId {
        let entity = self.world.spawn("character");
        let transform = Transform {
            position: place(at),
            ..Transform::default()
        };
        self.world.insert(entity, transform);
        self.world.insert(entity, CharacterMovement::default());
        self.world.insert(entity, CharacterMoveInput::default());
        entity
    }

    fn edit(&mut self, entity: EntityId, edit: impl FnOnce(&mut Transform)) {
        self.world.get_mut::<Transform>(entity).unwrap().edit(edit);
    }

    fn put(&mut self, entity: EntityId, at: [f64; 3]) {
        self.edit(entity, |transform| transform.position = place(at));
    }

    fn place_character(&mut self, entity: EntityId, at: [f64; 3]) {
        self.put(entity, at);
        teleport_to_edited_transform(&mut self.world, entity);
    }

    fn floor(&mut self) -> EntityId {
        self.spawn([0.0, -0.5, 0.0], box_of([20.0, 0.5, 20.0]))
    }

    fn position(&self, entity: EntityId) -> WorldPosition {
        self.world.expect::<Transform>(entity).position
    }
}

fn place([x, y, z]: [f64; 3]) -> WorldPosition {
    WorldPosition::new(x, y, z)
}

fn box_of([x, y, z]: [f32; 3]) -> Collider {
    Collider {
        half_extents_m: Vec3::new(x, y, z),
        ..Collider::default()
    }
}

fn ball_of(radius_m: f32) -> Collider {
    Collider {
        shape: ColliderShapeKind::Sphere,
        radius_m,
        ..Collider::default()
    }
}

#[track_caller]
fn assert_near(value: f64, expected: f64, margin: f64) {
    let off = (value - expected).abs();
    assert!(off <= margin, "{value} is not {expected} within {margin}");
}

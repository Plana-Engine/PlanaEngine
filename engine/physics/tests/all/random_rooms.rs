//! Characters and loose things in a closed room, where random things happen to them.

use plana_core::math::{Vec2, Vec3};
use plana_core::random::RandomStream;
use plana_core::random_plays::check_random_plays;
use plana_physics::character::{
    CharacterMoveInput, CharacterMovement, CharacterMovementRuntime, CharacterMovementState,
};
use plana_physics::components::{BodyMotionKind, Collider, RigidBody};
use plana_physics::physics_world::PhysicsWorld;
use plana_physics::ragdoll::{Ragdoll, RagdollRuntime, RagdollStart};
use plana_physics::requests::{BodyImpulseRequest, CharacterJumpRequest, CharacterLaunchRequest};
use plana_world::components::Transform;
use plana_world::entity::EntityId;

use crate::{Stage, ball_of, box_of};

const HALF_ROOM_M: f32 = 4.0;
const ROOM_HEIGHT_M: f32 = 4.0;
const HALF_WALL_M: f32 = 0.1;
/// How far a character may stand in a wall or in the floor.
const MARGIN_M: f64 = 0.05;
const CHARACTERS: [[f64; 3]; 3] = [[0.0; 3], [2.0, 0.0, 1.0], [-2.0, 0.0, -1.0]];

#[derive(Clone, Debug)]
enum Step {
    Wait {
        ticks: usize,
    },
    Walk {
        character: usize,
        direction: Vec2,
        speed_mps: f32,
        crouch: bool,
    },
    Jump {
        character: usize,
    },
    Launch {
        character: usize,
        velocity_mps: Vec3,
    },
    Throw {
        from: Vec3,
        radius_m: f32,
        mass_kg: f32,
        velocity_mps: Vec3,
    },
    Crate {
        at: Vec3,
        half_extents_m: Vec3,
        mass_kg: f32,
    },
    /// A sliding door or a lift.
    Slab {
        at: Vec3,
        half_extents_m: Vec3,
        velocity_mps: Vec3,
    },
    Push {
        thing: usize,
        impulse_ns: Vec3,
    },
    Remove {
        thing: usize,
    },
    Fall {
        character: usize,
        impulse_ns: Vec3,
    },
}

struct Picker<'a>(&'a mut RandomStream);

impl Picker<'_> {
    fn index(&mut self, count: usize) -> usize {
        self.0.next_i32_in(0, count as i32 - 1) as usize
    }
    fn within(&mut self, low: f32, high: f32) -> f32 {
        self.0.next_f32_in(low, high)
    }
    fn vector(&mut self, limit: f32) -> Vec3 {
        Vec3::new(
            self.within(-limit, limit),
            self.within(-limit, limit),
            self.within(-limit, limit),
        )
    }
    fn place(&mut self) -> Vec3 {
        Vec3::new(
            self.within(-3.2, 3.2),
            self.within(0.8, 3.2),
            self.within(-3.2, 3.2),
        )
    }
    fn size(&mut self) -> Vec3 {
        Vec3::new(
            self.within(0.15, 0.7),
            self.within(0.15, 0.7),
            self.within(0.15, 0.7),
        )
    }

    fn step(&mut self) -> Step {
        let character = self.index(CHARACTERS.len());
        match self.index(13) {
            0..3 => Step::Wait {
                ticks: 1 + self.index(60),
            },
            3 | 4 => Step::Walk {
                character,
                direction: Vec2::new(self.within(-1.0, 1.0), self.within(-1.0, 1.0)),
                speed_mps: self.within(0.0, 6.0),
                crouch: self.index(4) == 0,
            },
            5 => Step::Jump { character },
            6 => Step::Launch {
                character,
                velocity_mps: self.vector(8.0),
            },
            7 => Step::Throw {
                from: self.place(),
                radius_m: self.within(0.1, 0.4),
                mass_kg: self.within(0.05, 60.0),
                velocity_mps: self.vector(12.0),
            },
            8 => Step::Crate {
                at: self.place(),
                half_extents_m: self.size(),
                mass_kg: self.within(1.0, 300.0),
            },
            9 => {
                let mut velocity_mps = Vec3::ZERO;
                velocity_mps[self.index(3)] = self.within(-2.0, 2.0);
                Step::Slab {
                    at: self.place(),
                    half_extents_m: self.size(),
                    velocity_mps,
                }
            }
            10 => Step::Push {
                thing: self.index(8),
                impulse_ns: self.vector(150.0),
            },
            11 => Step::Remove {
                thing: self.index(8),
            },
            _ => Step::Fall {
                character,
                impulse_ns: self.vector(150.0),
            },
        }
    }
}

struct Room {
    stage: Stage,
    characters: Vec<EntityId>,
    /// What was thrown, put or slides here; gone things stay in the list.
    things: Vec<EntityId>,
    slabs: Vec<(EntityId, Vec3)>,
}

impl Room {
    fn new() -> Self {
        let mut stage = Stage::new();
        let (side, up) = (HALF_ROOM_M + HALF_WALL_M, ROOM_HEIGHT_M * 0.5);
        let wide = HALF_ROOM_M + 2.0 * HALF_WALL_M;
        for (at, half) in [
            ([0.0, -0.5, 0.0], [wide, 0.5, wide]),
            ([0.0, ROOM_HEIGHT_M + 0.5, 0.0], [wide, 0.5, wide]),
            ([side, up, 0.0], [HALF_WALL_M, up, wide]),
            ([-side, up, 0.0], [HALF_WALL_M, up, wide]),
            ([0.0, up, side], [wide, up, HALF_WALL_M]),
            ([0.0, up, -side], [wide, up, HALF_WALL_M]),
        ] {
            stage.spawn(at.map(f64::from), box_of(half));
        }
        let characters = CHARACTERS.map(|at| stage.spawn_character(at)).to_vec();
        for &character in &characters {
            stage.world.insert(character, Ragdoll::default());
        }
        stage.step(2);
        Self {
            stage,
            characters,
            things: Vec::new(),
            slabs: Vec::new(),
        }
    }

    fn put(&mut self, at: Vec3, collider: Collider, body: RigidBody) -> EntityId {
        let at = at.to_array().map(f64::from);
        let thing = self.stage.spawn_body(at, collider, body);
        self.things.push(thing);
        thing
    }

    fn living(&self, thing: usize) -> Option<EntityId> {
        let thing = *self.things.get(thing)?;
        self.stage.world.has::<Transform>(thing).then_some(thing)
    }

    fn play(&mut self, step: &Step) {
        let make_ref = |room: &Self, entity: EntityId| room.stage.world.entities().make_ref(entity);
        match *step {
            Step::Wait { ticks } => (0..ticks).for_each(|_| self.tick()),
            Step::Walk {
                character,
                direction,
                speed_mps,
                crouch,
            } => {
                let character = self.characters[character];
                let input = self.stage.world.get_mut::<CharacterMoveInput>(character);
                let input = input.unwrap();
                input.move_input = direction;
                input.move_speed_mps = speed_mps;
                input.crouch = crouch;
            }
            Step::Jump { character } => {
                let target = make_ref(self, self.characters[character]);
                (self.stage.world).send_request(CharacterJumpRequest { target });
            }
            Step::Launch {
                character,
                velocity_mps,
            } => {
                let target = make_ref(self, self.characters[character]);
                self.stage.world.send_request(CharacterLaunchRequest {
                    target,
                    velocity_mps,
                    keep_horizontal: false,
                });
            }
            Step::Throw {
                from,
                radius_m,
                mass_kg,
                velocity_mps,
            } => {
                let body = RigidBody {
                    mass_kg,
                    initial_linear_velocity_mps: velocity_mps,
                    ..RigidBody::default()
                };
                self.put(from, ball_of(radius_m), body);
            }
            Step::Crate {
                at,
                half_extents_m,
                mass_kg,
            } => {
                let body = RigidBody {
                    mass_kg,
                    ..RigidBody::default()
                };
                self.put(at, box_of(half_extents_m.to_array()), body);
            }
            Step::Slab {
                at,
                half_extents_m,
                velocity_mps,
            } => {
                let body = RigidBody {
                    motion_kind: BodyMotionKind::Kinematic,
                    ..RigidBody::default()
                };
                let slab = self.put(at, box_of(half_extents_m.to_array()), body);
                self.slabs.push((slab, velocity_mps));
            }
            Step::Push { thing, impulse_ns } => {
                if let Some(thing) = self.living(thing) {
                    let target = make_ref(self, thing);
                    (self.stage.world).send_request(BodyImpulseRequest { target, impulse_ns });
                }
            }
            Step::Fall {
                character,
                impulse_ns,
            } => self.fall(self.characters[character], impulse_ns),
            Step::Remove { thing } => {
                if let Some(thing) = self.living(thing) {
                    self.slabs.retain(|(slab, _)| *slab != thing);
                    self.stage.world.despawn(thing);
                }
            }
        }
    }

    fn fall(&mut self, character: EntityId, impulse_ns: Vec3) {
        let world = &mut self.stage.world;
        let runtime = world.expect::<CharacterMovementRuntime>(character);
        if runtime.state == CharacterMovementState::Ragdoll {
            return;
        }
        let velocity_mps = runtime.velocity_mps;
        let transform = world.expect::<Transform>(character).clone();
        let ragdoll = world.expect::<Ragdoll>(character).clone();
        let start = RagdollStart {
            entity: character,
            transform: &transform,
            ragdoll: &ragdoll,
            avatar: None,
            model_matrices: &[],
            velocity_mps,
            impulse_ns,
        };
        let physics = world.resource_mut::<PhysicsWorld>().unwrap();
        physics.start_ragdoll(&start);
    }

    fn tick(&mut self) {
        for (slab, velocity_mps) in &mut self.slabs {
            // Back and forth inside the room.
            let at = self.stage.position(*slab);
            let next = [at.x, at.y, at.z];
            let low = [-3.0, 0.8, -3.0];
            let mut next: [f64; 3] = next;
            for axis in 0..3 {
                let speed = &mut velocity_mps[axis];
                if next[axis] > 3.2 && *speed > 0.0 || next[axis] < low[axis] && *speed < 0.0 {
                    *speed = -*speed;
                }
                next[axis] += f64::from(*speed) / 60.0;
            }
            self.stage.put(*slab, next);
        }
        self.stage.step(1);
        self.check();
    }

    fn check(&self) {
        for (index, &character) in self.characters.iter().enumerate() {
            let at = self.stage.position(character);
            let limit = f64::from(HALF_ROOM_M) + MARGIN_M;
            let runtime = self
                .stage
                .world
                .expect::<CharacterMovementRuntime>(character);
            assert!(runtime.velocity_mps.is_finite(), "of character {index}");
            // Its limbs are thinner than the capsule.
            use CharacterMovementState::{Ragdoll, RecoveringFromRagdoll};
            let lies = matches!(runtime.state, Ragdoll | RecoveringFromRagdoll);
            let movement = self.stage.world.expect::<CharacterMovement>(character);
            let radius_m = if lies { 0.0 } else { movement.capsule_radius_m };
            let to_wall = limit - f64::from(radius_m);
            assert!(
                at.x.abs() < to_wall && at.z.abs() < to_wall,
                "character {index} is in a wall or behind it, at {at:?}"
            );
            let highest_m = f64::from(if lies {
                ROOM_HEIGHT_M
            } else {
                ROOM_HEIGHT_M - 1.1
            });
            assert!(
                at.y > -MARGIN_M && at.y < highest_m,
                "character {index} is in the floor or the ceiling, at {at:?}"
            );
        }
        for &thing in &self.things {
            if self.stage.world.has::<Transform>(thing) {
                let at = self.stage.position(thing);
                assert!(at.x.is_finite() && at.y.is_finite() && at.z.is_finite());
            }
        }
    }
}

fn make_steps(random: &mut RandomStream) -> Vec<Step> {
    let mut picker = Picker(random);
    (0..60).map(|_| picker.step()).collect()
}

/// Everything goes away, and each character walks to the middle through the others.
fn check_nobody_is_stuck(room: &mut Room) {
    for thing in 0..room.things.len() {
        room.play(&Step::Remove { thing });
    }
    for character in 0..CHARACTERS.len() {
        room.play(&Step::Walk {
            character,
            direction: Vec2::ZERO,
            speed_mps: 0.0,
            crouch: false,
        });
        let movement = (room.stage.world).get_mut::<CharacterMovement>(room.characters[character]);
        movement.unwrap().collides_with_characters = false;
    }
    // A fall that was just asked for begins.
    room.tick();
    let is_up = |room: &Room, character: EntityId| {
        let runtime = (room.stage.world).expect::<CharacterMovementRuntime>(character);
        runtime.state == CharacterMovementState::Grounded
    };
    for character in room.characters.clone() {
        let mut ticks = 0;
        while !is_up(room, character) {
            room.tick();
            ticks += 1;
            let ragdoll = room.stage.world.expect::<RagdollRuntime>(character);
            assert!(ticks < 60 * 20, "a character does not get up: {ragdoll:?}");
        }
        for _ in 0..180 {
            let at = room.stage.position(character);
            let to_middle = Vec2::new(-at.x as f32, at.z as f32);
            let input = room.stage.world.get_mut::<CharacterMoveInput>(character);
            let input = input.unwrap();
            input.move_input = to_middle.clamp_length_max(1.0);
            input.move_speed_mps = 4.0;
            room.tick();
        }
        let at = room.stage.position(character);
        let away_m = at.x.hypot(at.z);
        assert!(away_m < 1.0, "a character is stuck at {at:?}");
    }
}

#[test]
fn a_character_stays_in_a_closed_room_and_is_never_stuck() {
    check_random_plays(12, make_steps, |steps| {
        let mut room = Room::new();
        steps.iter().for_each(|step| room.play(step));
        check_nobody_is_stuck(&mut room);
    });
}

type Places = Vec<(EntityId, Transform)>;

/// Where everything is after each step.
fn trace(room: &mut Room, steps: &[Step]) -> Vec<Places> {
    let play = |step| {
        room.play(step);
        let world = &room.stage.world;
        let all = world.entities().all().into_iter();
        all.filter_map(|entity| Some((entity, world.get::<Transform>(entity)?.clone())))
            .collect()
    };
    steps.iter().map(play).collect()
}

#[test]
fn a_room_plays_on_from_a_snapshot_as_it_did() {
    check_random_plays(8, make_steps, |steps| {
        let (before, after) = steps.split_at(steps.len() / 2);
        let mut room = Room::new();
        before.iter().for_each(|step| room.play(step));
        let saved = room.stage.world.capture_snapshot().unwrap();
        let (things, slabs) = (room.things.clone(), room.slabs.clone());
        let first_time = trace(&mut room, after);
        room.stage
            .world
            .resource_mut::<PhysicsWorld>()
            .unwrap()
            .reset();
        room.stage.world.restore_snapshot(&saved).unwrap();
        (room.things, room.slabs) = (things, slabs);
        let second_time = trace(&mut room, after);
        let differs = (first_time.iter().zip(&second_time)).position(|(a, b)| a != b);
        assert_eq!(differs, None, "the step that went another way");
    });
}

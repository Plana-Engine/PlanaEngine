//! A crowded world for speed and equal replays: a pile of boxes, balls and capsules, and falling ragdolls.

use crate::ragdoll::{Ragdoll, RagdollHooks, RagdollSettings, WorldSettings, add_ragdoll, new_world};
use crate::rapier::prelude::*;
use crate::starts::falls;

pub struct Crowd {
    pub world: PhysicsWorld,
    pub ragdolls: Vec<Ragdoll>,
}

pub fn crowd(bodies: u32, ragdolls: u32, internal_iterations: usize) -> Crowd {
    let settings = WorldSettings { internal_iterations, ..WorldSettings::default() };
    let mut world = new_world(settings);
    world.insert_collider(ColliderBuilder::cuboid(200.0, 0.5, 200.0).translation(Vector::Y * -0.5), None);
    for index in 0..bodies {
        let (x, y, z) = (index % 16, index / 256, index / 16 % 16);
        let shift = (index * 7 % 11) as Real * 0.02;
        let at = Vector::new(x as Real * 1.1 + shift, 0.6 + y as Real * 1.1, z as Real * 1.1 - shift);
        let collider = match index % 3 {
            0 => ColliderBuilder::cuboid(0.4, 0.3, 0.5),
            1 => ColliderBuilder::ball(0.4),
            _ => ColliderBuilder::capsule_y(0.25, 0.25),
        };
        world.insert(RigidBodyBuilder::dynamic().translation(at).can_sleep(false), collider.density(400.0));
    }
    let falls = falls(ragdolls);
    let ragdolls = falls
        .iter()
        .enumerate()
        .map(|(id, fall)| {
            let height = fall.limbs[0].translation.y - 0.96;
            let offset = Vector::new((id % 10) as Real * 2.0, -height, 25.0 + (id / 10) as Real * 2.0);
            add_ragdoll(&mut world, id as u32, fall, offset, RagdollSettings::recommended())
        })
        .collect();
    Crowd { world, ragdolls }
}

impl Crowd {
    pub fn step(&mut self) {
        for ragdoll in &self.ragdolls {
            ragdoll.follow_swing(&mut self.world);
        }
        self.world.step_with_events(&RagdollHooks, &());
    }

    /// FNV-1a over the bits of every pose and velocity.
    pub fn fingerprint(&self) -> u64 {
        let mut hash: u64 = 0xCBF2_9CE4_8422_2325;
        for (_, body) in self.world.bodies.iter() {
            let (at, turn, speed) = (body.translation(), body.rotation(), body.linvel());
            for number in [at.x, at.y, at.z, turn.x, turn.y, turn.z, turn.w, speed.x, speed.y, speed.z] {
                for byte in number.to_le_bytes() {
                    hash = (hash ^ u64::from(byte)).wrapping_mul(0x0100_0000_01B3);
                }
            }
        }
        hash
    }
}

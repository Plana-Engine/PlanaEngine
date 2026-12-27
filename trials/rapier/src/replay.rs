//! A crowded world for speed and equal replays: a pile of boxes, balls and capsules, and falling ragdolls.

use crate::ragdoll::{add_ragdoll, new_world};
use crate::rapier::prelude::*;
use crate::starts::falls;

pub fn crowd(bodies: u32, ragdolls: u32) -> PhysicsWorld {
    let mut world = new_world();
    world.insert_collider(ColliderBuilder::cuboid(200.0, 0.5, 200.0).translation(Vector::Y * -0.5), None);
    for index in 0..bodies {
        let (x, y, z) = (index % 16, index / 256, index / 16 % 16);
        let shift = Real::from(index * 7 % 11) * 0.02;
        let at = Vector::new(Real::from(x) * 1.1 + shift, 0.6 + Real::from(y) * 1.1, Real::from(z) * 1.1 - shift);
        let collider = match index % 3 {
            0 => ColliderBuilder::cuboid(0.4, 0.3, 0.5),
            1 => ColliderBuilder::ball(0.4),
            _ => ColliderBuilder::capsule_y(0.25, 0.25),
        };
        world.insert(RigidBodyBuilder::dynamic().translation(at).can_sleep(false), collider.density(400.0));
    }
    for (id, fall) in falls(ragdolls).iter().enumerate() {
        let height = fall.limbs[0].translation.y - 0.96;
        let offset = Vector::new((id % 10) as Real * 2.0, -height, 25.0 + (id / 10) as Real * 2.0);
        for limb in add_ragdoll(&mut world, fall, offset) {
            *world.bodies[limb].activation_mut() = RigidBodyActivation::cannot_sleep();
        }
    }
    world
}

/// FNV-1a over the bits of every pose and velocity.
pub fn fingerprint(world: &PhysicsWorld) -> u64 {
    let mut hash: u64 = 0xCBF2_9CE4_8422_2325;
    for (_, body) in world.bodies.iter() {
        let (at, turn, speed) = (body.translation(), body.rotation(), body.linvel());
        for number in [at.x, at.y, at.z, turn.x, turn.y, turn.z, turn.w, speed.x, speed.y, speed.z] {
            for byte in number.to_le_bytes() {
                hash = (hash ^ u64::from(byte)).wrapping_mul(0x0100_0000_01B3);
            }
        }
    }
    hash
}

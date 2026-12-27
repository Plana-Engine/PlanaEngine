//! The falls both engines get: the same standing poses, pushes and surroundings.

use std::fmt::Write as _;

use crate::humanoid::{
    CHEST, HEAD, HIPS, LEFT_LOWER_ARM, LEFT_LOWER_LEG, LEFT_UPPER_ARM, LEFT_UPPER_LEG, LIMB_COUNT, LIMBS,
    RIGHT_LOWER_ARM, RIGHT_LOWER_LEG, RIGHT_UPPER_ARM, RIGHT_UPPER_LEG, TOTAL_MASS_KG, vector,
};
use crate::rapier::prelude::*;

pub const TICKS_PER_SEC: usize = 60;
pub const FALL_TICKS: usize = 600;

#[derive(Clone, Copy, Debug)]
pub struct StaticBox {
    pub half_extents: Vector,
    pub center: Vector,
}

#[derive(Clone, Debug)]
pub struct Fall {
    pub name: String,
    pub boxes: Vec<StaticBox>,
    pub limbs: [Pose; LIMB_COUNT],
    pub velocities: [Vector; LIMB_COUNT],
}

fn ground() -> StaticBox {
    StaticBox { half_extents: Vector::new(20.0, 0.5, 20.0), center: Vector::new(0.0, -0.5, 0.0) }
}

/// Eight steps down towards -Z. The body stands on the top step.
fn stairs() -> Vec<StaticBox> {
    let mut boxes = vec![ground()];
    for step in 0..8_u32 {
        let top = 0.18 * Real::from(8 - step);
        let (near, depth) = if step == 0 { (2.0, 1.7) } else { (0.3 - 0.3 * Real::from(step), 0.3) };
        boxes.push(StaticBox {
            half_extents: Vector::new(2.0, top * 0.5, depth * 0.5),
            center: Vector::new(0.0, top * 0.5, near - depth * 0.5),
        });
    }
    boxes
}

fn ledge() -> Vec<StaticBox> {
    let block = StaticBox { half_extents: Vector::new(2.0, 1.1, 1.0), center: Vector::new(0.0, 1.1, 0.7) };
    vec![ground(), block]
}

/// SplitMix64, so that every run makes the same poses.
struct Random(u64);

impl Random {
    fn next(&mut self) -> Real {
        self.0 = self.0.wrapping_add(0x9E37_79B9_7F4A_7C15);
        let mut z = self.0;
        z = (z ^ (z >> 30)).wrapping_mul(0xBF58_476D_1CE4_E5B9);
        z = (z ^ (z >> 27)).wrapping_mul(0x94D0_49BB_1331_11EB);
        ((z ^ (z >> 31)) >> 40) as Real / (1_u64 << 24) as Real
    }

    fn between(&mut self, low: Real, high: Real) -> Real {
        low + (high - low) * self.next()
    }
}

fn turn(axis: Vector, degrees: Real) -> Rotation {
    Rotation::from_axis_angle(axis, degrees.to_radians())
}

/// Someone standing or in the middle of a step, arms down.
fn standing_pose(random: &mut Random, feet: Vector, yaw_deg: Real) -> [Pose; LIMB_COUNT] {
    let mut turns = [Rotation::IDENTITY; LIMB_COUNT];
    turns[CHEST] = turn(Vector::X, random.between(-8.0, 4.0)) * turn(Vector::Y, random.between(-8.0, 8.0));
    turns[HEAD] = turn(Vector::Y, random.between(-15.0, 15.0));
    let stride = random.between(-22.0, 22.0);
    turns[LEFT_UPPER_ARM] = turn(Vector::X, -stride) * turn(Vector::Z, random.between(62.0, 72.0));
    turns[RIGHT_UPPER_ARM] = turn(Vector::X, stride) * turn(Vector::Z, -random.between(62.0, 72.0));
    turns[LEFT_LOWER_ARM] = turn(-Vector::Y, random.between(8.0, 40.0));
    turns[RIGHT_LOWER_ARM] = turn(Vector::Y, random.between(8.0, 40.0));
    turns[LEFT_UPPER_LEG] = turn(Vector::X, stride + 6.0);
    turns[RIGHT_UPPER_LEG] = turn(Vector::X, 6.0 - stride);
    turns[LEFT_LOWER_LEG] = turn(-Vector::X, random.between(8.0, 24.0));
    turns[RIGHT_LOWER_LEG] = turn(-Vector::X, random.between(8.0, 24.0));

    let hips_turn = turn(Vector::Y, yaw_deg);
    let mut limbs = [Pose::from_parts(feet + vector(LIMBS[HIPS].start), hips_turn); LIMB_COUNT];
    for (index, limb) in LIMBS.iter().enumerate() {
        if let Some(joint) = &limb.joint {
            let parent = limbs[joint.parent];
            let start = parent.transform_point(limb.anchor_in_parent(joint));
            limbs[index] = Pose::from_parts(start, (parent.rotation * turns[index]).normalize());
        }
    }
    limbs
}

/// 40 % of the push goes to the torso, the rest to the whole body, both as one speed.
fn pushed_velocities(push: Vector) -> [Vector; LIMB_COUNT] {
    let torso_kg = LIMBS[HIPS].mass_kg() + LIMBS[CHEST].mass_kg();
    let body = push * (0.6 / TOTAL_MASS_KG);
    let torso = body + push * (0.4 / torso_kg);
    std::array::from_fn(|limb| if limb == HIPS || limb == CHEST { torso } else { body })
}

/// Pushes in all directions between 0 and 270 Ns, from flat ground, down stairs and off a ledge.
pub fn falls(count: u32) -> Vec<Fall> {
    let golden_angle: Real = 2.399_963_2;
    (0..count)
        .map(|index| {
            let mut random = Random(u64::from(index));
            let strength = 270.0 * Real::from(index % 48) / 47.0;
            let (sin, cos) = (golden_angle * Real::from(index)).sin_cos();
            let sideways = Vector::new(cos, 0.0, sin) * strength;
            let (name, boxes, feet, push) = match index % 4 {
                0 | 1 => ("flat", vec![ground()], Vector::ZERO, sideways),
                2 => {
                    let push = Vector::new(sideways.x * 0.3, 0.0, -80.0 - strength * 0.5);
                    ("stairs", stairs(), Vector::new(0.0, 1.44, 0.45), push)
                }
                _ => {
                    let push = Vector::new(sideways.x * 0.3, 0.0, -80.0 - strength * 0.5);
                    ("ledge", ledge(), Vector::new(0.0, 2.2, 0.0), push)
                }
            };
            let yaw_deg = random.between(0.0, 360.0);
            Fall {
                name: format!("{name} {index}"),
                boxes,
                limbs: standing_pose(&mut random, feet + Vector::Y * 0.02, yaw_deg),
                velocities: pushed_velocities(push + Vector::Y * strength * 0.12),
            }
        })
        .collect()
}

/// Plain numbers, one fall after the other, for the Jolt program (README.md).
pub fn write_falls(falls: &[Fall]) -> String {
    let mut text = format!("{}\n", falls.len());
    for fall in falls {
        writeln!(text, "{}", fall.boxes.len()).unwrap();
        for StaticBox { half_extents: h, center: c } in &fall.boxes {
            writeln!(text, "{} {} {} {} {} {}", h.x, h.y, h.z, c.x, c.y, c.z).unwrap();
        }
        for (pose, v) in fall.limbs.iter().zip(&fall.velocities) {
            let (p, r) = (pose.translation, pose.rotation);
            writeln!(text, "{} {} {} {} {} {} {} {} {} {}", p.x, p.y, p.z, r.x, r.y, r.z, r.w, v.x, v.y, v.z).unwrap();
        }
    }
    text
}

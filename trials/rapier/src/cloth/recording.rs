//! An avatar's cloth and a walk of the avatar, written by the engine's own animation (README.md).

use super::{Mat4, Quat, Vec3};

pub const TICK_SEC: f32 = 1.0 / 60.0;

#[derive(Clone, Debug)]
pub struct Skin {
    pub joints: [usize; 4],
    pub weights: [f32; 4],
}

impl Skin {
    pub fn blend(&self, matrices: &[Mat4]) -> Mat4 {
        (0..4).fold(Mat4::ZERO, |sum, slot| sum + matrices[self.joints[slot]] * self.weights[slot])
    }
}

#[derive(Clone, Debug)]
pub struct ClothVertex {
    pub position: Vec3,
    /// The way along the cloth to where it is sewn on. 0 for a vertex that only follows the bones.
    pub hanging_length: f32,
    pub skin: Skin,
}

/// A point of the clothes or the skin under the cloth.
#[derive(Clone, Debug)]
pub struct Underlay {
    pub position: Vec3,
    pub gap: f32,
    pub normal: Vec3,
    pub skin: Skin,
}

#[derive(Clone, Copy, Debug)]
pub struct Capsule {
    pub joint: usize,
    pub start: Vec3,
    pub end: Vec3,
    pub start_radius: f32,
    pub end_radius: f32,
}

#[derive(Clone, Debug)]
pub struct Cloth {
    pub vertices: Vec<ClothVertex>,
    pub triangles: Vec<[usize; 3]>,
    pub underlay: Vec<Underlay>,
    pub capsules: Vec<Capsule>,
}

/// One tick of the walk. Positions are around the entity, along the world's axes.
#[derive(Clone, Debug)]
pub struct Tick {
    pub turn: Quat,
    /// The entity's move since the tick before.
    pub moved: Vec3,
    pub wind: Vec3,
    pub model: Vec<Mat4>,
    pub skinning: Vec<Mat4>,
    pub jolt_positions: Vec<Vec3>,
    pub jolt_matrices: Vec<Mat4>,
}

#[derive(Clone, Debug)]
pub struct Recording {
    pub cloth: Cloth,
    pub ticks: Vec<Tick>,
}

struct Reader<'a>(std::slice::Iter<'a, [u8; 4]>);

impl Reader<'_> {
    fn word(&mut self) -> usize {
        u32::from_le_bytes(*self.0.next().expect("the recording ends early")) as usize
    }

    fn number(&mut self) -> f32 {
        f32::from_le_bytes(*self.0.next().expect("the recording ends early"))
    }

    fn vector(&mut self) -> Vec3 {
        Vec3::new(self.number(), self.number(), self.number())
    }

    fn turn(&mut self) -> Quat {
        Quat::from_xyzw(self.number(), self.number(), self.number(), self.number())
    }

    fn matrix(&mut self) -> Mat4 {
        Mat4::from_cols_array(&std::array::from_fn(|_| self.number()))
    }

    fn skin(&mut self) -> Skin {
        Skin { joints: std::array::from_fn(|_| self.word()), weights: std::array::from_fn(|_| self.number()) }
    }

    fn many<T>(&mut self, count: usize, mut read: impl FnMut(&mut Self) -> T) -> Vec<T> {
        (0..count).map(|_| read(self)).collect()
    }
}

pub fn read(bytes: &[u8]) -> Recording {
    let mut r = Reader(bytes.as_chunks::<4>().0.iter());
    let (joints, vertices, indices, underlay, capsules) = (r.word(), r.word(), r.word(), r.word(), r.word());
    let cloth = Cloth {
        vertices: r.many(vertices, |r| ClothVertex {
            position: r.vector(),
            hanging_length: r.number(),
            skin: r.skin(),
        }),
        triangles: r.many(indices / 3, |r| [r.word(), r.word(), r.word()]),
        underlay: r.many(underlay, |r| Underlay {
            position: r.vector(),
            gap: r.number(),
            normal: r.vector(),
            skin: r.skin(),
        }),
        capsules: r.many(capsules, |r| Capsule {
            joint: r.word(),
            start: r.vector(),
            end: r.vector(),
            start_radius: r.number(),
            end_radius: r.number(),
        }),
    };
    let count = r.word();
    let ticks = r.many(count, |r| Tick {
        turn: r.turn(),
        moved: r.vector(),
        wind: r.vector(),
        model: r.many(joints, Reader::matrix),
        skinning: r.many(joints, Reader::matrix),
        jolt_positions: r.many(vertices, Reader::vector),
        jolt_matrices: r.many(vertices, Reader::matrix),
    });
    Recording { cloth, ticks }
}

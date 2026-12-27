//! Splits the triangles that follow the cloth into smaller flat ones, so that they bend with its folds.

use std::collections::HashMap;

use plana_asset::skeleton::Cloth;
use plana_core::math::{Vec3, safe_normalize};

use crate::cloth::bind_to_cloth;
use crate::format::{ExtraVertex, MorphDelta, StaticVertex, vertex_flag};
use crate::mesh::{RawMesh, compute_smoothed_outline_normals};

const LONGEST_SIDE_M: f32 = 0.016;
const MOST_ROUNDS: usize = 3;

fn halfway<const COUNT: usize>(a: [f32; COUNT], b: [f32; COUNT]) -> [f32; COUNT] {
    std::array::from_fn(|axis| f32::midpoint(a[axis], b[axis]))
}

fn halfway_direction(a: Vec3, b: Vec3) -> Vec3 {
    safe_normalize(a + b, a)
}

fn halfway_color(a: u32, b: u32) -> u32 {
    (a & b) + (((a ^ b) & 0xFEFE_FEFE) >> 1)
}

struct ClothSplitter<'a> {
    cloth: &'a Cloth,
    first_cloth_joint: u32,
    mesh: &'a mut RawMesh,
    /// Per target.
    morphs: Vec<Vec<MorphDelta>>,
    /// The vertex halfway between two others, the lower one first.
    middles: HashMap<(u32, u32), u32>,
}

impl ClothSplitter<'_> {
    fn follows_cloth(&self, vertex: u32) -> bool {
        self.mesh.skin_vertices[vertex as usize]
            .joints
            .iter()
            .any(|&joint| u32::from(joint) >= self.first_cloth_joint)
    }

    /// Both triangles of a side decide the same, so no gap opens between them.
    fn is_split(&self, a: u32, b: u32) -> bool {
        let position = |vertex: u32| Vec3::from(self.mesh.vertices[vertex as usize].position);
        (position(b) - position(a)).length() > LONGEST_SIDE_M
            && (self.follows_cloth(a) || self.follows_cloth(b))
    }

    fn middle_of(&mut self, a: u32, b: u32) -> u32 {
        let side = (a.min(b), a.max(b));
        if let Some(&made) = self.middles.get(&side) {
            return made;
        }
        let mesh = &mut *self.mesh;
        let made = mesh.vertices.len() as u32;
        self.middles.insert(side, made);
        let (a, b) = (a as usize, b as usize);
        let (from, to) = (mesh.vertices[a], mesh.vertices[b]);
        let position = halfway(from.position, to.position);
        let [from_x, from_y, from_z, sign] = from.tangent;
        let [to_x, to_y, to_z, _] = to.tangent;
        let along = halfway_direction(
            Vec3::new(from_x, from_y, from_z),
            Vec3::new(to_x, to_y, to_z),
        );
        mesh.vertices.push(StaticVertex {
            position,
            normal: halfway_direction(from.normal.into(), to.normal.into()).to_array(),
            tangent: [along.x, along.y, along.z, sign],
            uv0: halfway(from.uv0, to.uv0),
        });
        let (_, skin) = bind_to_cloth(self.cloth, position.into(), self.first_cloth_joint);
        mesh.skin_vertices.push(skin);
        if !mesh.extra_vertices.is_empty() {
            let (from, to) = (mesh.extra_vertices[a], mesh.extra_vertices[b]);
            mesh.extra_vertices.push(ExtraVertex {
                color0_rgba8: halfway_color(from.color0_rgba8, to.color0_rgba8),
                uv1: halfway(from.uv1, to.uv1),
                ..ExtraVertex::default()
            });
        }
        for deltas in &mut self.morphs {
            let (from, to) = (deltas[a], deltas[b]);
            deltas.push(MorphDelta {
                position: halfway(from.position, to.position),
                normal: halfway(from.normal, to.normal),
                ..MorphDelta::default()
            });
        }
        made
    }

    fn split_triangle(&mut self, mut corners: [u32; 3], out: &mut Vec<u32>) {
        let [a, b, c] = corners;
        let mut splits = [
            self.is_split(a, b),
            self.is_split(b, c),
            self.is_split(c, a),
        ];
        let count = splits.iter().filter(|&&split| split).count();
        // Turned until the first side is split and, of two, the third side is not.
        while (1..3).contains(&count) && (!splits[0] || splits[2]) {
            corners.rotate_left(1);
            splits.rotate_left(1);
        }
        let [a, b, c] = corners;
        if count == 0 {
            out.extend(corners);
            return;
        }
        let ab = self.middle_of(a, b);
        if count == 1 {
            out.extend([a, ab, c, ab, b, c]);
            return;
        }
        let bc = self.middle_of(b, c);
        if count == 2 {
            out.extend([ab, b, bc, a, ab, bc, a, bc, c]);
            return;
        }
        let ca = self.middle_of(c, a);
        out.extend([a, ab, ca, ab, b, bc, ca, bc, c, ab, bc, ca]);
    }

    fn split_once(&mut self) {
        self.middles.clear();
        let source = std::mem::take(&mut self.mesh.indices);
        let mut indices = Vec::with_capacity(source.len());
        for submesh in 0..self.mesh.submeshes.len() {
            let submesh_before = self.mesh.submeshes[submesh];
            let from = submesh_before.first_index as usize;
            let first = indices.len();
            let corners = &source[from..from + submesh_before.index_count as usize];
            for &triangle in corners.as_chunks::<3>().0 {
                self.split_triangle(triangle, &mut indices);
            }
            let split = &mut self.mesh.submeshes[submesh];
            split.first_index = first as u32;
            split.index_count = (indices.len() - first) as u32;
        }
        self.mesh.indices = indices;
    }
}

pub fn split_along_cloth(cloth: &Cloth, first_cloth_joint: u32, mesh: &mut RawMesh) {
    if cloth.is_empty() {
        return;
    }
    let mut morphs = Vec::new();
    if !mesh.morph_names.is_empty() {
        let deltas = std::mem::take(&mut mesh.morph_deltas);
        morphs.extend(deltas.chunks(mesh.vertices.len()).map(<[_]>::to_vec));
    }
    let mut splitter = ClothSplitter {
        cloth,
        first_cloth_joint,
        mesh,
        morphs,
        middles: HashMap::new(),
    };
    for _ in 0..MOST_ROUNDS {
        splitter.split_once();
    }
    splitter.mesh.morph_deltas = splitter.morphs.concat();
    if mesh.vertex_flags & vertex_flag::HAS_OUTLINE_NORMAL != 0 {
        compute_smoothed_outline_normals(mesh);
    }
}

//! Splits the triangles that follow the cloth into smaller flat ones, so that they bend with its folds.

use std::collections::BTreeMap;

use plana_asset::cloth::Cloth;
use plana_core::math::{Vec3, safe_normalize};

use crate::cloth::bind_to_cloth;
use crate::format::{ExtraVertex, MorphDelta, SkinnedVertex, StaticVertex, vertex_flag};
use crate::mesh::{RawMesh, compute_smoothed_outline_normals};

const LONGEST_SIDE_M: f32 = 0.016;
const MOST_ROUNDS: usize = 3;

pub fn split_along_cloth(cloth: &Cloth, first_joint: u32, mesh: &mut RawMesh) {
    let vertex_count = mesh.vertices.len();
    let mut splitter = Splitter {
        cloth,
        first_joint,
        morphs: if mesh.morph_deltas.is_empty() {
            Vec::new()
        } else {
            mesh.morph_deltas
                .chunks(vertex_count)
                .map(<[MorphDelta]>::to_vec)
                .collect()
        },
        mesh,
        middles: BTreeMap::new(),
    };
    for _ in 0..MOST_ROUNDS {
        splitter.split_once();
    }
    let morphs = splitter.morphs;
    if mesh.vertices.len() == vertex_count {
        return;
    }
    mesh.morph_deltas = morphs.concat();
    if mesh.vertex_flags & vertex_flag::HAS_OUTLINE_NORMAL != 0 {
        compute_smoothed_outline_normals(mesh);
    }
}

struct Splitter<'a> {
    cloth: &'a Cloth,
    first_joint: u32,
    mesh: &'a mut RawMesh,
    morphs: Vec<Vec<MorphDelta>>,
    /// The vertex made in the middle of each side in this round.
    middles: BTreeMap<(u32, u32), u32>,
}

impl Splitter<'_> {
    fn split_once(&mut self) {
        self.middles.clear();
        let before = std::mem::take(&mut self.mesh.indices);
        let mut indices = Vec::with_capacity(before.len());
        for number in 0..self.mesh.submeshes.len() {
            let submesh = self.mesh.submeshes[number];
            let first = indices.len() as u32;
            let old =
                submesh.first_index as usize..(submesh.first_index + submesh.index_count) as usize;
            for &corners in before[old].as_chunks::<3>().0 {
                self.split_triangle(corners, &mut indices);
            }
            let submesh = &mut self.mesh.submeshes[number];
            submesh.first_index = first;
            submesh.index_count = indices.len() as u32 - first;
        }
        self.mesh.indices = indices;
    }

    /// Both triangles of a side decide the same, so no gap opens between them.
    fn is_split(&self, a: u32, b: u32) -> bool {
        let place = |vertex: u32| Vec3::from(self.mesh.vertices[vertex as usize].position);
        let follows_cloth = |vertex: u32| {
            let SkinnedVertex { joints, .. } = self.mesh.skin_vertices[vertex as usize];
            joints
                .iter()
                .any(|&joint| u32::from(joint) >= self.first_joint)
        };
        (follows_cloth(a) || follows_cloth(b)) && place(a).distance(place(b)) > LONGEST_SIDE_M
    }

    fn split_triangle(&mut self, mut corners: [u32; 3], out: &mut Vec<u32>) {
        let mut splits =
            [0, 1, 2].map(|side| self.is_split(corners[side], corners[(side + 1) % 3]));
        let count = splits.iter().filter(|&&is_split| is_split).count();
        // Turned until the first side is split and, of two, the third side is not.
        while matches!(count, 1 | 2) && (!splits[0] || splits[2]) {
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

    fn middle_of(&mut self, a: u32, b: u32) -> u32 {
        let side = (a.min(b), a.max(b));
        if let Some(&made) = self.middles.get(&side) {
            return made;
        }
        let mesh = &mut *self.mesh;
        let made = mesh.vertices.len() as u32;
        self.middles.insert(side, made);
        let (a, b) = (a as usize, b as usize);
        let middle = halfway_vertex(&mesh.vertices[a], &mesh.vertices[b]);
        let on_cloth = bind_to_cloth(self.cloth, middle.position.into(), self.first_joint);
        mesh.skin_vertices
            .push(on_cloth.map_or(mesh.skin_vertices[a], |(_, skin)| skin));
        mesh.vertices.push(middle);
        if !mesh.extra_vertices.is_empty() {
            let (from, to) = (mesh.extra_vertices[a], mesh.extra_vertices[b]);
            mesh.extra_vertices.push(ExtraVertex {
                color0_rgba8: halfway_color(from.color0_rgba8, to.color0_rgba8),
                uv1: halfway(from.uv1, to.uv1),
                ..from
            });
        }
        for deltas in &mut self.morphs {
            deltas.push(MorphDelta {
                position: halfway(deltas[a].position, deltas[b].position),
                normal: halfway(deltas[a].normal, deltas[b].normal),
                ..MorphDelta::default()
            });
        }
        made
    }
}

fn halfway<const COUNT: usize>(a: [f32; COUNT], b: [f32; COUNT]) -> [f32; COUNT] {
    std::array::from_fn(|axis| f32::midpoint(a[axis], b[axis]))
}

fn halfway_direction(a: Vec3, b: Vec3) -> [f32; 3] {
    safe_normalize(a + b, a).to_array()
}

fn halfway_color(a: u32, b: u32) -> u32 {
    (a & b) + (((a ^ b) & 0xFEFE_FEFE) >> 1)
}

fn halfway_vertex(from: &StaticVertex, to: &StaticVertex) -> StaticVertex {
    let along = |vertex: &StaticVertex| {
        let [x, y, z, _] = vertex.tangent;
        Vec3::new(x, y, z)
    };
    let [x, y, z] = halfway_direction(along(from), along(to));
    StaticVertex {
        position: halfway(from.position, to.position),
        normal: halfway_direction(from.normal.into(), to.normal.into()),
        tangent: [x, y, z, from.tangent[3]],
        uv0: halfway(from.uv0, to.uv0),
    }
}

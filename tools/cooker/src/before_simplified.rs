//! Keeps the texture in its place on a mesh that gets fewer triangles.

use std::collections::HashMap;

use parry3d_f64::partitioning::{Bvh, BvhBuildStrategy};
use parry3d_f64::query::PointQuery;
use parry3d_f64::shape::Triangle;
use plana_core::math::{Vec2, Vec3};

use crate::mesh::RawVertex;

pub(crate) fn face_of(corners: [Vec3; 3]) -> Vec3 {
    let [a, b, c] = corners;
    (b - a).cross(c - a).normalize_or_zero()
}

fn shape_of(corners: [Vec3; 3]) -> Triangle {
    let [a, b, c] = corners.map(Vec3::as_dvec3);
    Triangle::new(a, b, c)
}

/// The surface as it was.
pub(crate) struct BeforeSimplified<'a> {
    vertices: &'a [RawVertex],
    triangles: &'a [[u32; 3]],
    faces: Vec<Vec3>,
    tree: Bvh,
    uv_size_m: f32,
    at_place: HashMap<[u32; 3], Vec<u32>>,
    /// What was found for three corners, by the first vertex at each place. Most triangles outlast several passes.
    found: HashMap<[u32; 3], Option<u32>>,
}

impl<'a> BeforeSimplified<'a> {
    pub(crate) fn new(indices: &'a [u32], vertices: &'a [RawVertex], uv_size_m: f32) -> Self {
        let mut at_place: HashMap<_, Vec<u32>> = HashMap::new();
        for (index, vertex) in vertices.iter().enumerate() {
            let place = vertex.position.map(f32::to_bits);
            at_place.entry(place).or_default().push(index as u32);
        }
        let triangles: &[[u32; 3]] = indices.as_chunks().0;
        let corners_of = |triangle: &[u32; 3]| -> [Vec3; 3] {
            triangle.map(|index| vertices[index as usize].position.into())
        };
        let faces = triangles.iter().map(|it| face_of(corners_of(it))).collect();
        let boxes = triangles
            .iter()
            .map(|triangle| shape_of(corners_of(triangle)).local_aabb());
        let tree = Bvh::from_iter(BvhBuildStrategy::Binned, boxes.enumerate());
        Self {
            vertices,
            triangles,
            faces,
            tree,
            uv_size_m,
            at_place,
            found: HashMap::new(),
        }
    }

    fn corners(&self, triangle: [u32; 3]) -> [Vec3; 3] {
        triangle.map(|index| self.vertices[index as usize].position.into())
    }
    fn uv(&self, index: u32) -> Vec2 {
        self.vertices[index as usize].uv0.into()
    }

    /// Where several vertices are at one place, like at the corner of a house, each triangle takes the ones that go on
    /// with the picture that was there.
    pub(crate) fn continue_picture(&mut self, simplified: &mut [u32]) {
        for triangle in simplified.as_chunks_mut::<3>().0 {
            let choices = triangle.map(|index| {
                let place = self.vertices[index as usize].position;
                self.at_place[&place.map(f32::to_bits)].as_slice()
            });
            let corners = self.corners(*triangle);
            let face = face_of(corners);
            let is_open = |choices: &[u32]| {
                let first = self.uv(choices[0]);
                choices.iter().any(|&other| self.uv(other) != first)
            };
            let uvs = if choices.into_iter().any(is_open) {
                let places = choices.map(|choices| choices[0]);
                let known = self.found.get(&places).copied();
                let there = known.unwrap_or_else(|| self.find_there(corners, face, choices));
                self.found.insert(places, there);
                let Some(there) = there else {
                    continue;
                };
                let there = self.triangles[there as usize];
                corners.map(|corner| self.uv_at(there, corner))
            } else {
                triangle.map(|index| self.uv(index))
            };
            for ((index, uv), choices) in triangle.iter_mut().zip(uvs).zip(choices) {
                let misfit = |choice: u32| {
                    let normal = Vec3::from(self.vertices[choice as usize].normal);
                    // The normal decides between vertices with about the same place in the picture.
                    uv.distance(self.uv(choice)) + 0.01 * (1.0 - face.dot(normal))
                };
                for &other in choices {
                    if misfit(other) < misfit(*index) {
                        *index = other;
                    }
                }
            }
        }
    }

    /// The triangle that was in the middle of the corners and faces about the same way. Where two lie on each other, the
    /// one whose picture goes on at the corners.
    fn find_there(&self, corners: [Vec3; 3], face: Vec3, choices: [&[u32]; 3]) -> Option<u32> {
        const COS_60_DEG: f32 = 0.5;
        let middle = (corners.iter().sum::<Vec3>() / 3.0).as_dvec3();
        let misfit_m = |triangle: [u32; 3]| {
            let off = corners.iter().zip(choices).map(|(&corner, choices)| {
                let uv = self.uv_at(triangle, corner);
                let off = choices.iter().map(|&choice| uv.distance(self.uv(choice)));
                off.fold(f32::MAX, f32::min)
            });
            f64::from(self.uv_size_m * off.sum::<f32>())
        };
        let best = self.tree.find_best(
            f64::MAX,
            |node, _| node.aabb().distance_to_local_point(middle, true),
            |index, least| {
                if self.faces[index as usize].dot(face) <= COS_60_DEG {
                    return None;
                }
                let triangle = self.triangles[index as usize];
                let there = shape_of(self.corners(triangle));
                let away_m = there.distance_to_local_point(middle, true);
                (away_m < least).then(|| away_m + misfit_m(triangle))
            },
        );
        best.map(|(index, _)| index)
    }

    /// As if the triangle went on to there.
    fn uv_at(&self, triangle: [u32; 3], point: Vec3) -> Vec2 {
        let [a, b, c] = self.corners(triangle);
        let normal = (b - a).cross(c - a);
        let part = |from: Vec3, to: Vec3| {
            normal.dot((to - from).cross(point - from)) / normal.length_squared()
        };
        let [uv_a, uv_b, uv_c] = triangle.map(|index| self.uv(index));
        uv_a * part(b, c) + uv_b * part(c, a) + uv_c * part(a, b)
    }
}

//! What holds the cloth of one character together: its threads, its seams and the body under it.

use std::cmp::Reverse;

use plana_asset::cloth::Cloth;
use plana_asset::humanoid::{Avatar, BodyShape, BoneId};
use plana_asset::skeleton::Skeleton;
use plana_core::math::{Mat3, Quat, Vec3};

const MASS_KG: f32 = 0.6;
const MAX_STRETCH: f32 = 1.03;
/// How far a vertex may leave its place on the bones, as a share of the cloth it hangs by.
const FREEDOM_SHARE: f32 = 0.5;
const MAX_FREEDOM_M: f32 = 0.25;
const UNDERLAY_REACH_M: f32 = 0.12;

#[derive(Clone, Debug)]
pub struct ClothRig {
    pub vertices: Vec<RigVertex>,
    pub edges: Vec<Edge>,
    pub hinges: Vec<Hinge>,
    pub tethers: Vec<Tether>,
    pub triangles: Vec<RigTriangle>,
    /// Each in the space of its joint.
    pub capsules: Vec<BodyCapsule>,
    /// For each point of the underlay the triangles that may come to lie over it.
    pub triangles_over_underlay: Vec<Vec<u32>>,
}

#[derive(Clone, Copy, Debug)]
pub struct RigVertex {
    pub bind_m: Vec3,
    /// 0 for a vertex that is sewn on.
    pub inverse_mass: f32,
    pub freedom_m: f32,
}

#[derive(Clone, Copy, Debug)]
pub struct Edge {
    pub ends: [u32; 2],
    pub length_m: f32,
}

/// Two triangles with a side in common: the ends of the side, then the other corners.
#[derive(Clone, Copy, Debug)]
pub struct Hinge {
    pub corners: [u32; 4],
    pub rest_angle_rad: f32,
}

/// A vertex gets no further from where the cloth is sewn on than the way along the cloth.
#[derive(Clone, Copy, Debug)]
pub struct Tether {
    pub vertex: u32,
    pub seam: u32,
    pub length_m: f32,
}

#[derive(Clone, Copy, Debug)]
pub struct RigTriangle {
    pub corners: [u32; 3],
    /// From its axes in the bind pose to those of the model.
    pub from_bind: Mat3,
}

/// A part of the body that the cloth stays out of. Its radius changes evenly from end to end.
#[derive(Clone, Copy, Debug)]
pub struct BodyCapsule {
    pub joint: u32,
    pub start_m: Vec3,
    pub end_m: Vec3,
    pub start_radius_m: f32,
    pub end_radius_m: f32,
}

impl ClothRig {
    /// None for a model without cloth.
    pub fn new(skeleton: &Skeleton, avatar: Option<&Avatar>) -> Option<Self> {
        let cloth = &skeleton.cloth;
        if cloth.is_empty() {
            return None;
        }
        let inverse_mass = cloth.vertices.len() as f32 / MASS_KG;
        let vertices: Vec<RigVertex> = (cloth.vertices.iter())
            .map(|vertex| RigVertex {
                bind_m: vertex.position_m.into(),
                inverse_mass: if vertex.hanging_length_m > 0.0 {
                    inverse_mass
                } else {
                    0.0
                },
                freedom_m: (vertex.hanging_length_m * FREEDOM_SHARE).min(MAX_FREEDOM_M),
            })
            .collect();
        let bind = |vertex: u32| vertices[vertex as usize].bind_m;
        let (edges, hinges) = link_triangles(&cloth.triangles, bind);
        let triangles = cloth.triangles.iter().map(|&corners| RigTriangle {
            corners,
            from_bind: triangle_axes(corners.map(bind)).transpose(),
        });
        Some(Self {
            tethers: find_tethers(cloth, &edges),
            triangles: triangles.collect(),
            capsules: avatar.map_or_else(Vec::new, list_body_capsules),
            triangles_over_underlay: list_triangles_over_underlay(cloth, bind),
            edges,
            hinges,
            vertices,
        })
    }
}

fn link_triangles(triangles: &[[u32; 3]], bind: impl Fn(u32) -> Vec3) -> (Vec<Edge>, Vec<Hinge>) {
    let mut sides: Vec<([u32; 2], u32)> = Vec::with_capacity(triangles.len() * 3);
    for &[a, b, c] in triangles {
        for (one, other, across) in [(a, b, c), (b, c, a), (c, a, b)] {
            sides.push(([one.min(other), one.max(other)], across));
        }
    }
    sides.sort_unstable();
    let shared = sides.windows(2).filter(|pair| pair[0].0 == pair[1].0);
    let hinges = shared.map(|pair| {
        let [first, second] = pair[0].0;
        let corners = [first, second, pair[0].1, pair[1].1];
        let rest = Bend::of(corners.map(&bind));
        Hinge {
            corners,
            rest_angle_rad: rest.map_or(0.0, |bend| bend.angle_rad),
        }
    });
    let hinges = hinges.collect();
    sides.dedup_by_key(|side| side.0);
    let edges = sides.into_iter().map(|(ends, _)| Edge {
        ends,
        length_m: bind(ends[0]).distance(bind(ends[1])),
    });
    (edges.collect(), hinges)
}

/// The capsules of the body itself. A shape with flat ends stands for the cloth.
fn list_body_capsules(avatar: &Avatar) -> Vec<BodyCapsule> {
    let is_near_cloth = |shape: &&BodyShape| {
        !shape.flat_ends
            && matches!(
                shape.bone,
                BoneId::Hips
                    | BoneId::LeftUpperLeg
                    | BoneId::RightUpperLeg
                    | BoneId::LeftLowerLeg
                    | BoneId::RightLowerLeg
            )
    };
    let shapes = avatar.body_shapes.iter().filter(is_near_cloth);
    let capsules = shapes.filter_map(|shape| {
        Some(BodyCapsule {
            joint: avatar.joint_index(shape.bone)?,
            start_m: shape.start_m,
            end_m: shape.end_m,
            start_radius_m: shape.start_radius_m,
            end_radius_m: shape.end_radius_m,
        })
    });
    capsules.collect()
}

fn list_triangles_over_underlay(cloth: &Cloth, bind: impl Fn(u32) -> Vec3) -> Vec<Vec<u32>> {
    let middles: Vec<Vec3> = (cloth.triangles.iter())
        .map(|corners| corners.map(&bind).into_iter().sum::<Vec3>() / 3.0)
        .collect();
    let near = |place_m: Vec3| {
        let near = (0_u32..).zip(&middles);
        let near = near.filter(|(_, middle)| middle.distance(place_m) < UNDERLAY_REACH_M);
        near.map(|(triangle, _)| triangle).collect()
    };
    let underlay = cloth.underlay.iter();
    underlay
        .map(|under| near(under.position_m.into()))
        .collect()
}

/// The nearest seam of every hanging vertex, along the edges.
fn find_tethers(cloth: &Cloth, edges: &[Edge]) -> Vec<Tether> {
    let count = cloth.vertices.len();
    let mut neighbors = vec![Vec::new(); count];
    for &Edge {
        ends: [a, b],
        length_m,
    } in edges
    {
        neighbors[a as usize].push((b, length_m));
        neighbors[b as usize].push((a, length_m));
    }
    let hanging_length_m = |vertex: usize| cloth.vertices[vertex].hanging_length_m;
    let mut nearest_first: Vec<usize> = (0..count).collect();
    nearest_first.sort_by(|&a, &b| hanging_length_m(a).total_cmp(&hanging_length_m(b)));
    // The hanging lengths are the shortest ways, so the neighbor on the way to the seam comes before.
    let mut seam_of: Vec<Option<u32>> = vec![None; count];
    let mut tethers = Vec::new();
    for vertex in nearest_first {
        if hanging_length_m(vertex) <= 0.0 {
            seam_of[vertex] = Some(vertex as u32);
            continue;
        }
        let known = neighbors[vertex]
            .iter()
            .filter_map(|&(neighbor, length_m)| {
                let through_m = hanging_length_m(neighbor as usize) + length_m;
                Some((through_m, Reverse(neighbor), seam_of[neighbor as usize]?))
            });
        let nearest = known.min_by(|a, b| a.0.total_cmp(&b.0).then(a.1.cmp(&b.1)));
        seam_of[vertex] = nearest.map(|(_, _, seam)| seam);
        tethers.extend(nearest.map(|(_, _, seam)| Tether {
            vertex: vertex as u32,
            seam,
            length_m: hanging_length_m(vertex) * MAX_STRETCH,
        }));
    }
    tethers
}

/// Along the first side of a triangle, across it and out of it.
pub(crate) fn triangle_axes([a, b, c]: [Vec3; 3]) -> Mat3 {
    let along = (b - a).normalize_or(Vec3::X);
    let out = (b - a).cross(c - a).normalize_or(Vec3::Y);
    Mat3::from_cols(along, out.cross(along), out)
}

/// The turn that brings a triangle of the bind pose to where it is now, as heavy as the triangle is large.
pub(crate) fn weighted_turn(triangle: &RigTriangle, corners: [Vec3; 3]) -> Quat {
    let [a, b, c] = corners;
    let turn = Quat::from_mat3(&(triangle_axes(corners) * triangle.from_bind));
    turn * (b - a).cross(c - a).length()
}

/// The angle between two triangles on both sides of an edge, and how each corner changes it.
pub(crate) struct Bend {
    pub angle_rad: f32,
    pub gradients: [Vec3; 4],
}

impl Bend {
    /// None for a triangle without area.
    pub fn of([a, b, left, right]: [Vec3; 4]) -> Option<Self> {
        let edge = b - a;
        let length = edge.length();
        let normal_left = (left - a).cross(left - b);
        let normal_right = (right - b).cross(right - a);
        let square_left = normal_left.length_squared();
        let square_right = normal_right.length_squared();
        if length < 1e-6 || square_left < 1e-16 || square_right < 1e-16 {
            return None;
        }
        let by_left = normal_left / square_left;
        let by_right = normal_right / square_right;
        let sin = normal_left.cross(normal_right).dot(edge) / length;
        let along = |point: Vec3, end: Vec3| (point - end).dot(edge) / length;
        Some(Self {
            angle_rad: -sin.atan2(normal_left.dot(normal_right)),
            gradients: [
                by_left * along(left, b) + by_right * along(right, b),
                by_left * -along(left, a) + by_right * -along(right, a),
                by_left * length,
                by_right * length,
            ],
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn bend_gradients_match_small_moves() {
        let points = [
            Vec3::new(0.0, 0.0, 0.0),
            Vec3::new(0.1, 0.9, 0.05),
            Vec3::new(-0.8, 0.4, 0.3),
            Vec3::new(0.7, 0.5, -0.2),
        ];
        let bend = Bend::of(points).unwrap();
        for corner in 0..4 {
            for axis in 0..3 {
                let angle_moved_by = |by: f32| {
                    let mut points = points;
                    points[corner][axis] += by;
                    Bend::of(points).unwrap().angle_rad
                };
                let measured = (angle_moved_by(1e-2) - angle_moved_by(-1e-2)) / 2e-2;
                let given = bend.gradients[corner][axis];
                assert!((measured - given).abs() < 0.01, "{measured} is not {given}");
            }
        }
    }
}

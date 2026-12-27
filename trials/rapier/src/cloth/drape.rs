//! What every solver of the trial shares: where the bones hold the cloth, and what the cloth may not do.

use super::recording::{Cloth, Tick};
use super::{Mat3, Quat, Vec3};

pub const THICKNESS_M: f32 = 0.006;
pub const MASS_KG: f32 = 0.6;
pub const MAX_STRETCH: f32 = 1.03;
pub const GRAVITY: Vec3 = Vec3::new(0.0, -9.81, 0.0);
const AIR_DRAG_PER_SEC: f32 = 3.0;
const FREEDOM_SHARE: f32 = 0.5;
const MAX_FREEDOM_M: f32 = 0.25;
const MAX_SINK_M: f32 = 0.01;
const SINK_STOP_RADIUS_M: f32 = 0.4;
const UNDERLAY_GAP_M: f32 = 0.012;
const UNDERLAY_REACH_M: f32 = 0.12;
const DEEPEST_UNDERLAY_M: f32 = 0.06;
const FACES_UNDERLAY: f32 = 0.7;

/// A vertex may not get further from where it is sewn on than the way along the cloth.
#[derive(Clone, Copy, Debug)]
pub struct Tether {
    pub vertex: usize,
    pub anchor: usize,
    pub length: f32,
}

#[derive(Clone, Copy, Debug)]
pub struct Edge {
    pub ends: [usize; 2],
    pub length: f32,
}

#[derive(Clone, Copy, Debug)]
pub struct PlacedCapsule {
    pub start: Vec3,
    pub end: Vec3,
    pub start_radius: f32,
    pub end_radius: f32,
}

/// Where the bones hold the cloth at one moment.
#[derive(Clone, Debug)]
pub struct Held {
    pub places: Vec<Vec3>,
    pub normals: Vec<Vec3>,
    pub capsules: Vec<PlacedCapsule>,
}

pub struct Drape<'a> {
    pub cloth: &'a Cloth,
    pub edges: Vec<Edge>,
    /// Two triangles with a side in common: the side's ends, then the two other corners.
    pub hinges: Vec<[usize; 4]>,
    pub tethers: Vec<Tether>,
    faces_over_underlay: Vec<Vec<usize>>,
}

impl<'a> Drape<'a> {
    pub fn new(cloth: &'a Cloth) -> Self {
        let position = |vertex: usize| cloth.vertices[vertex].position;
        let mut sides: Vec<([usize; 2], usize)> = cloth
            .triangles
            .iter()
            .flat_map(|t| {
                (0..3).map(|corner| {
                    let (a, b) = (t[corner], t[(corner + 1) % 3]);
                    ([a.min(b), a.max(b)], t[(corner + 2) % 3])
                })
            })
            .collect();
        sides.sort_unstable();
        let hinges = sides
            .windows(2)
            .filter(|pair| pair[0].0 == pair[1].0)
            .map(|pair| [pair[0].0[0], pair[0].0[1], pair[0].1, pair[1].1])
            .collect();
        sides.dedup_by_key(|side| side.0);
        let edges: Vec<Edge> = sides
            .iter()
            .map(|(ends, _)| Edge { ends: *ends, length: position(ends[0]).distance(position(ends[1])) })
            .collect();
        let faces_over_underlay = cloth
            .underlay
            .iter()
            .map(|under| {
                let near = |t: &[usize; 3]| {
                    let middle = (position(t[0]) + position(t[1]) + position(t[2])) / 3.0;
                    middle.distance(under.position) < UNDERLAY_REACH_M
                };
                (0..cloth.triangles.len()).filter(|face| near(&cloth.triangles[*face])).collect()
            })
            .collect();
        Self { cloth, tethers: tethers(cloth, &edges), edges, hinges, faces_over_underlay }
    }

    pub fn is_sewn(&self, vertex: usize) -> bool {
        self.cloth.vertices[vertex].hanging_length <= 0.0
    }

    /// `moved` is added to everything: the last tick's pose seen from where the entity is now.
    pub fn held(&self, tick: &Tick, moved: Vec3) -> Held {
        let places: Vec<Vec3> = self
            .cloth
            .vertices
            .iter()
            .map(|v| tick.turn * v.skin.blend(&tick.skinning).transform_point3(v.position) + moved)
            .collect();
        let capsules = self
            .cloth
            .capsules
            .iter()
            .map(|capsule| {
                let place = |point: Vec3| tick.turn * tick.model[capsule.joint].transform_point3(point) + moved;
                PlacedCapsule {
                    start: place(capsule.start),
                    end: place(capsule.end),
                    start_radius: capsule.start_radius,
                    end_radius: capsule.end_radius,
                }
            })
            .collect();
        Held { normals: self.normals(&places), places, capsules }
    }

    pub fn normals(&self, positions: &[Vec3]) -> Vec<Vec3> {
        let mut normals = vec![Vec3::ZERO; positions.len()];
        for t in &self.cloth.triangles {
            let normal = (positions[t[1]] - positions[t[0]]).cross(positions[t[2]] - positions[t[0]]);
            for corner in t {
                normals[*corner] += normal;
            }
        }
        normals.into_iter().map(Vec3::normalize_or_zero).collect()
    }

    /// Air pushes on a surface, not along it.
    pub fn blow(&self, velocities: &mut [Vec3], normals: &[Vec3], wind: Vec3, sec: f32) {
        let dragged = 1.0 - (-AIR_DRAG_PER_SEC * sec).exp();
        for (vertex, (velocity, normal)) in velocities.iter_mut().zip(normals).enumerate() {
            if !self.is_sewn(vertex) {
                let against = wind - *velocity;
                *velocity += *normal * (normal.dot(against) * dragged) + against * (0.2 * dragged);
            }
        }
    }

    /// Keeps a vertex near its place on the bones and lets it sink only a little towards the body.
    pub fn hold(&self, positions: &mut [Vec3], held: &Held) {
        for (vertex, position) in positions.iter_mut().enumerate() {
            let place = held.places[vertex];
            let freedom = (self.cloth.vertices[vertex].hanging_length * FREEDOM_SHARE).min(MAX_FREEDOM_M);
            if freedom <= 0.0 {
                *position = place;
                continue;
            }
            let stop = place - held.normals[vertex] * (MAX_SINK_M + SINK_STOP_RADIUS_M);
            let from_stop = *position - stop;
            if from_stop.length_squared() < SINK_STOP_RADIUS_M * SINK_STOP_RADIUS_M {
                *position = stop + from_stop.normalize_or(held.normals[vertex]) * SINK_STOP_RADIUS_M;
            }
            *position = place + (*position - place).clamp_length_max(freedom);
        }
    }

    pub fn tether(&self, positions: &mut [Vec3]) {
        for Tether { vertex, anchor, length } in &self.tethers {
            positions[*vertex] =
                positions[*anchor] + (positions[*vertex] - positions[*anchor]).clamp_length_max(*length);
        }
    }

    pub fn keep_out_of_capsules(&self, positions: &mut [Vec3], capsules: &[PlacedCapsule]) {
        for capsule in capsules {
            for (vertex, position) in positions.iter_mut().enumerate() {
                if let Some(out) = capsule.way_out(*position, THICKNESS_M)
                    && !self.is_sewn(vertex)
                {
                    *position += out;
                }
            }
        }
    }

    pub fn keep_over_underlay(&self, positions: &mut [Vec3], velocities: &mut [Vec3], tick: &Tick) {
        for (under, faces) in self.cloth.underlay.iter().zip(&self.faces_over_underlay) {
            let placed = under.skin.blend(&tick.skinning);
            let place = tick.turn * placed.transform_point3(under.position);
            let out = tick.turn * placed.transform_vector3(under.normal).normalize_or(Vec3::Y);
            let gap = under.gap.min(UNDERLAY_GAP_M);
            for face in faces {
                let corners = self.cloth.triangles[*face];
                let [a, b, c] = corners.map(|corner| positions[corner]);
                let Some((along, shares)) = cross_triangle(place, out, a, b, c) else { continue };
                if along >= gap || along <= -DEEPEST_UNDERLAY_M {
                    continue;
                }
                if (b - a).cross(c - a).normalize_or_zero().dot(out) < FACES_UNDERLAY {
                    continue;
                }
                let shares: [f32; 3] =
                    std::array::from_fn(|corner| if self.is_sewn(corners[corner]) { 0.0 } else { shares[corner] });
                let give: f32 = shares.iter().map(|share| share * share).sum();
                let push = ((gap - along) / give.max(1e-3)).min(DEEPEST_UNDERLAY_M);
                for (corner, share) in corners.into_iter().zip(shares) {
                    positions[corner] += out * (push * share);
                    let inwards = velocities[corner].dot(out).min(0.0);
                    velocities[corner] -= out * (inwards * share);
                }
            }
        }
    }

    /// The place and turn of every vertex for drawing: turned with the triangles around it, averaged once.
    pub fn matrices(&self, positions: &[Vec3], tick: &Tick) -> Vec<super::Mat4> {
        let add = |sum: &mut Quat, turn: Quat| *sum = if sum.dot(turn) < 0.0 { *sum - turn } else { *sum + turn };
        let mut turns = vec![Quat::from_xyzw(0.0, 0.0, 0.0, 0.0); positions.len()];
        for t in &self.cloth.triangles {
            let [a, b, c] = t.map(|corner| positions[corner]);
            let rest = t.map(|corner| self.cloth.vertices[corner].position);
            let axes = triangle_axes(a, b, c) * triangle_axes(rest[0], rest[1], rest[2]).transpose();
            let turn = Quat::from_mat3(&axes) * (b - a).cross(c - a).length();
            t.iter().for_each(|corner| add(&mut turns[*corner], turn));
        }
        let mut smooth = vec![Quat::from_xyzw(0.0, 0.0, 0.0, 0.0); positions.len()];
        for t in &self.cloth.triangles {
            for to in t {
                t.iter().for_each(|from| add(&mut smooth[*to], turns[*from].normalize()));
            }
        }
        let to_model = tick.turn.conjugate();
        self.cloth
            .vertices
            .iter()
            .enumerate()
            .map(|(vertex, v)| {
                if self.is_sewn(vertex) || smooth[vertex].length_squared() < 1e-16 {
                    return v.skin.blend(&tick.skinning);
                }
                let turn = to_model * smooth[vertex].normalize();
                super::Mat4::from_rotation_translation(turn, to_model * positions[vertex] - turn * v.position)
            })
            .collect()
    }
}

impl PlacedCapsule {
    pub fn between(before: &Self, now: &Self, share: f32) -> Self {
        Self { start: before.start.lerp(now.start, share), end: before.end.lerp(now.end, share), ..*now }
    }

    /// How to move a point that is inside the capsule, or closer than `gap`, out of it.
    pub fn way_out(&self, point: Vec3, gap: f32) -> Option<Vec3> {
        let axis = self.end - self.start;
        let along = ((point - self.start).dot(axis) / axis.length_squared().max(1e-8)).clamp(0.0, 1.0);
        let radius = self.start_radius + (self.end_radius - self.start_radius) * along + gap;
        let out = point - (self.start + axis * along);
        let distance_squared = out.length_squared();
        (distance_squared < radius * radius && distance_squared > 1e-12).then(|| {
            let distance = distance_squared.sqrt();
            out * ((radius - distance) / distance)
        })
    }
}

fn triangle_axes(a: Vec3, b: Vec3, c: Vec3) -> Mat3 {
    let along = (b - a).normalize_or(Vec3::X);
    let out = (b - a).cross(c - a).normalize_or(Vec3::Y);
    Mat3::from_cols(along, out.cross(along), out)
}

/// How far along `direction` the triangle is, and the corners' shares of the point that is hit.
fn cross_triangle(from: Vec3, direction: Vec3, a: Vec3, b: Vec3, c: Vec3) -> Option<(f32, [f32; 3])> {
    let (ab, ac) = (b - a, c - a);
    let p = direction.cross(ac);
    let determinant = ab.dot(p);
    if determinant.abs() < 1e-12 {
        return None;
    }
    let to = from - a;
    let u = to.dot(p) / determinant;
    let q = to.cross(ab);
    let v = direction.dot(q) / determinant;
    (u >= 0.0 && v >= 0.0 && u + v <= 1.0).then(|| (ac.dot(q) / determinant, [1.0 - u - v, u, v]))
}

/// The nearest sewn vertex of every hanging one, along the edges.
fn tethers(cloth: &Cloth, edges: &[Edge]) -> Vec<Tether> {
    let mut nearest: Vec<Option<(f32, usize)>> = cloth
        .vertices
        .iter()
        .enumerate()
        .map(|(vertex, v)| (v.hanging_length <= 0.0).then_some((0.0, vertex)))
        .collect();
    let mut changed = true;
    while changed {
        changed = false;
        for edge in edges {
            for [from, to] in [edge.ends, [edge.ends[1], edge.ends[0]]] {
                if let Some((way, anchor)) = nearest[from]
                    && nearest[to].is_none_or(|(known, _)| way + edge.length < known)
                {
                    nearest[to] = Some((way + edge.length, anchor));
                    changed = true;
                }
            }
        }
    }
    nearest
        .into_iter()
        .enumerate()
        .filter_map(|(vertex, found)| found.map(|(way, anchor)| Tether { vertex, anchor, length: way * MAX_STRETCH }))
        .filter(|tether| tether.length > 0.0)
        .collect()
}

//! Simulates the skirts and coats of a character. Position based, in short substeps with one pass each (XPBD), only
//! with what hanging clothes need.

use std::f32::consts::TAU;

use plana_asset::cloth::{Cloth, cross_triangle};
use plana_core::math::{FloatExt, Mat4, Quat, Vec3, WorldPosition};

use crate::cloth_rig::{Bend, BodyCapsule, ClothRig, triangle_axes, weighted_turn};

const SUBSTEP_SEC: f32 = 1.0 / 240.0;
const MOST_SUBSTEPS: f32 = 16.0;
const THICKNESS_M: f32 = 0.006;
const STRETCH_COMPLIANCE: f32 = 1e-6;
const BEND_COMPLIANCE: f32 = 100.0;
/// The share of the air drag that also acts along the surface.
const DRAG_ALONG_SURFACE: f32 = 0.2;
/// How far a vertex may sink towards the body, where other clothes are.
const MAX_SINK_M: f32 = 0.01;
const SINK_STOP_RADIUS_M: f32 = 0.4;
/// The cloth stays this far off what is under it, or less where it lies closer in the bind pose.
const UNDERLAY_GAP_M: f32 = 0.012;
const DEEPEST_UNDERLAY_M: f32 = 0.06;
const FACES_UNDERLAY: f32 = 0.7;
const SAME_PLACE_M: f32 = 1e-4;

/// The cloth that a character carries from tick to tick. Its axes are the world's, around the entity.
#[derive(Clone, Debug, Default)]
pub struct ClothSim {
    /// Empty until the first step, which starts where the bones hold the cloth.
    pub positions_m: Vec<Vec3>,
    velocities_mps: Vec<Vec3>,
    held: Held,
    entity: WorldPosition,
}

/// Where the bones hold the cloth and the body at one moment.
#[derive(Clone, Debug, Default)]
struct Held {
    places_m: Vec<Vec3>,
    normals: Vec<Vec3>,
    capsules: Vec<BodyCapsule>,
}

/// One tick of the entity. Lengths are those of the model, whatever the scale of the entity.
#[derive(Clone, Copy, Debug)]
pub struct ClothStep {
    pub delta_sec: f32,
    pub entity_position: WorldPosition,
    pub entity_rotation: Quat,
    pub entity_scale: f32,
    pub gravity_mps2: Vec3,
    pub wind_mps: Vec3,
    pub air_drag_per_sec: f32,
    /// How far the cloth may leave its place on the bones, against the usual.
    pub freedom_scale: f32,
}

impl Default for ClothStep {
    fn default() -> Self {
        Self {
            delta_sec: 0.0,
            entity_position: WorldPosition::default(),
            entity_rotation: Quat::IDENTITY,
            entity_scale: 1.0,
            gravity_mps2: Vec3::new(0.0, -9.81, 0.0),
            wind_mps: Vec3::ZERO,
            air_drag_per_sec: 3.0,
            freedom_scale: 1.0,
        }
    }
}

/// What the cloth hangs on this tick, in the space of the model.
#[derive(Clone, Copy)]
pub struct ClothPose<'a> {
    pub cloth: &'a Cloth,
    pub rig: &'a ClothRig,
    pub model_matrices: &'a [Mat4],
    pub skinning_matrices: &'a [Mat4],
}

/// Adds a matrix for each vertex that nothing but the bones moves.
pub fn follow_bones(cloth: &Cloth, skinning_matrices: &mut Vec<Mat4>) {
    for vertex in &cloth.vertices {
        skinning_matrices.push(vertex.skin.blend(skinning_matrices));
    }
}

impl ClothSim {
    /// Lets the cloth start again from the bones.
    pub fn reset(&mut self) {
        *self = Self::default();
    }

    /// Without time the cloth stands still, or lies on the bones when they were moved by hand. From a pose that is not
    /// finite it is empty after the step.
    pub fn step(&mut self, pose: &ClothPose, step: &ClothStep) {
        let held = Held::of(pose, step.entity_rotation);
        if self.positions_m.len() != held.places_m.len()
            || (step.delta_sec <= 0.0 && self.held.differs_from(&held))
        {
            *self = Self {
                positions_m: held.places_m.clone(),
                velocities_mps: vec![Vec3::ZERO; held.places_m.len()],
                held: held.clone(),
                entity: step.entity_position,
            };
        }
        if step.delta_sec <= 0.0 {
            return;
        }
        let moved = step.entity_position.offset_from(self.entity).as_vec3() / step.entity_scale;
        self.entity = step.entity_position;
        for position_m in &mut self.positions_m {
            *position_m -= moved;
        }
        self.held.move_by(-moved);
        self.blow(pose.rig, &held.normals, step);
        let count = (step.delta_sec / SUBSTEP_SEC)
            .round()
            .clamp(1.0, MOST_SUBSTEPS);
        for number in 1..=count as u32 {
            let held = Held::between(&self.held, &held, number as f32 / count);
            self.substep(pose.rig, &held, step, step.delta_sec / count);
        }
        self.held = held;
        self.keep_over_underlay(pose, step.entity_rotation);
        if !self
            .positions_m
            .iter()
            .all(|position_m| position_m.is_finite())
        {
            self.reset();
        }
    }

    /// Air pushes on a surface, hardly along it.
    fn blow(&mut self, rig: &ClothRig, normals: &[Vec3], step: &ClothStep) {
        let share = 1.0 - (-step.air_drag_per_sec * step.delta_sec).exp();
        let surface = self
            .velocities_mps
            .iter_mut()
            .zip(normals)
            .zip(&rig.vertices);
        for ((velocity_mps, normal), vertex) in surface {
            if vertex.inverse_mass > 0.0 {
                let against = step.wind_mps - *velocity_mps;
                *velocity_mps += *normal * (normal.dot(against) * share)
                    + against * (DRAG_ALONG_SURFACE * share);
            }
        }
    }

    fn substep(&mut self, rig: &ClothRig, held: &Held, step: &ClothStep, sec: f32) {
        let start_m = self.positions_m.clone();
        let positions_m = &mut self.positions_m;
        for (index, vertex) in rig.vertices.iter().enumerate() {
            if vertex.inverse_mass > 0.0 {
                let velocity_mps = &mut self.velocities_mps[index];
                *velocity_mps += step.gravity_mps2 * sec;
                positions_m[index] += *velocity_mps * sec;
            } else {
                positions_m[index] = held.places_m[index];
            }
        }
        bend(rig, positions_m, sec);
        stretch(rig, positions_m, sec);
        for tether in &rig.tethers {
            let seam_m = positions_m[tether.seam as usize];
            let position_m = &mut positions_m[tether.vertex as usize];
            *position_m = seam_m + (*position_m - seam_m).clamp_length_max(tether.length_m);
        }
        hold(rig, held, step.freedom_scale, positions_m);
        for capsule in &held.capsules {
            for (position_m, vertex) in positions_m.iter_mut().zip(&rig.vertices) {
                if vertex.inverse_mass > 0.0 {
                    *position_m += way_out(capsule, *position_m, THICKNESS_M);
                }
            }
        }
        let moved = self.velocities_mps.iter_mut().zip(positions_m).zip(start_m);
        for ((velocity_mps, position_m), start_m) in moved {
            *velocity_mps = (*position_m - start_m) / sec;
        }
    }

    fn keep_over_underlay(&mut self, pose: &ClothPose, entity_rotation: Quat) {
        let underlay = pose.cloth.underlay.iter();
        for (under, triangles) in underlay.zip(&pose.rig.triangles_over_underlay) {
            let placed = under.skin.blend(pose.skinning_matrices);
            let place_m = entity_rotation * placed.transform_point3(under.position_m.into());
            let normal = placed.transform_vector3(under.normal.into());
            let out = entity_rotation * normal.normalize_or(Vec3::Y);
            let gap_m = under.gap_m.min(UNDERLAY_GAP_M);
            for &triangle in triangles {
                let corners = pose.rig.triangles[triangle as usize].corners;
                let corners_m = corners.map(|corner| self.positions_m[corner as usize]);
                let Some((along_m, shares)) = cross_triangle(place_m, out, corners_m) else {
                    continue;
                };
                let is_over = along_m < gap_m && along_m > -DEEPEST_UNDERLAY_M;
                if !is_over || triangle_axes(corners_m).z_axis.dot(out) < FACES_UNDERLAY {
                    continue;
                }
                let is_sewn = |corner: u32| pose.rig.vertices[corner as usize].inverse_mass <= 0.0;
                let shares = [0, 1, 2].map(|at| {
                    if is_sewn(corners[at]) {
                        0.0
                    } else {
                        shares[at]
                    }
                });
                let give: f32 = shares.iter().map(|share| share * share).sum();
                let push_m = ((gap_m - along_m) / give.max(1e-3)).min(DEEPEST_UNDERLAY_M);
                for (corner, share) in corners.into_iter().zip(shares) {
                    self.positions_m[corner as usize] += out * (push_m * share);
                    let velocity_mps = &mut self.velocities_mps[corner as usize];
                    *velocity_mps -= out * (velocity_mps.dot(out).min(0.0) * share);
                }
            }
        }
    }

    /// Adds the matrix of each vertex: it turns with the triangles around it, so that the surface between the vertices
    /// bends smoothly.
    pub fn add_matrices(&self, pose: &ClothPose, entity_rotation: Quat, out: &mut Vec<Mat4>) {
        fn add(sum: &mut Quat, turn: Quat) {
            *sum = if sum.dot(turn) < 0.0 {
                *sum - turn
            } else {
                *sum + turn
            };
        }
        const NOTHING: Quat = Quat::from_xyzw(0.0, 0.0, 0.0, 0.0);
        let mut turns = vec![NOTHING; self.positions_m.len()];
        for triangle in &pose.rig.triangles {
            let corners = triangle.corners.map(|corner| corner as usize);
            let turn = weighted_turn(triangle, corners.map(|corner| self.positions_m[corner]));
            for corner in corners {
                add(&mut turns[corner], turn);
            }
        }
        // A sharp fold would push what lies off the cloth, such as its lining, through it.
        let mut smooth = vec![NOTHING; turns.len()];
        for turn in &mut turns {
            *turn = turn.normalize();
        }
        for triangle in &pose.rig.triangles {
            let corners = triangle.corners.map(|corner| corner as usize);
            for to in corners {
                for from in corners {
                    add(&mut smooth[to], turns[from]);
                }
            }
        }
        let to_model = entity_rotation.conjugate();
        for (index, vertex) in pose.rig.vertices.iter().enumerate() {
            let turn = smooth[index];
            out.push(
                if vertex.inverse_mass <= 0.0 || !(turn.length_squared() > 1e-16) {
                    pose.cloth.vertices[index]
                        .skin
                        .blend(pose.skinning_matrices)
                } else {
                    let turn = to_model * turn.normalize();
                    let place_m = to_model * self.positions_m[index];
                    Mat4::from_rotation_translation(turn, place_m - turn * vertex.bind_m)
                },
            );
        }
    }
}

fn stretch(rig: &ClothRig, positions_m: &mut [Vec3], sec: f32) {
    let give = STRETCH_COMPLIANCE / (sec * sec);
    for edge in &rig.edges {
        let [a, b] = edge.ends.map(|end| end as usize);
        let (mass_a, mass_b) = (rig.vertices[a].inverse_mass, rig.vertices[b].inverse_mass);
        let apart = positions_m[b] - positions_m[a];
        let length_m = apart.length();
        if mass_a + mass_b > 0.0 && length_m > 1e-9 {
            let too_long_m = length_m - edge.length_m;
            let push = apart * (too_long_m / (length_m * (mass_a + mass_b + give)));
            positions_m[a] += push * mass_a;
            positions_m[b] -= push * mass_b;
        }
    }
}

fn bend(rig: &ClothRig, positions_m: &mut [Vec3], sec: f32) {
    let give = BEND_COMPLIANCE / (sec * sec);
    for hinge in &rig.hinges {
        let corners = hinge.corners.map(|corner| corner as usize);
        let Some(bend) = Bend::of(corners.map(|corner| positions_m[corner])) else {
            continue;
        };
        let inverse_masses = corners.map(|corner| rig.vertices[corner].inverse_mass);
        let moves = inverse_masses.into_iter().zip(&bend.gradients);
        let weight = moves.fold(give, |sum, (inverse_mass, gradient)| {
            sum + inverse_mass * gradient.length_squared()
        });
        let off_rad = bend.angle_rad - hinge.rest_angle_rad;
        let off_rad = off_rad - TAU * (off_rad / TAU).round();
        for ((corner, inverse_mass), gradient) in
            corners.into_iter().zip(inverse_masses).zip(bend.gradients)
        {
            positions_m[corner] -= gradient * (off_rad * inverse_mass / weight);
        }
    }
}

/// Keeps a vertex near its place on the bones and lets it sink only a little towards the body.
fn hold(rig: &ClothRig, held: &Held, freedom_scale: f32, positions_m: &mut [Vec3]) {
    let places = held.places_m.iter().zip(&held.normals);
    for ((position_m, vertex), (&place_m, &normal)) in
        positions_m.iter_mut().zip(&rig.vertices).zip(places)
    {
        if vertex.inverse_mass <= 0.0 {
            *position_m = place_m;
            continue;
        }
        let stop_m = place_m - normal * (MAX_SINK_M + SINK_STOP_RADIUS_M);
        let from_stop = *position_m - stop_m;
        if from_stop.length_squared() < SINK_STOP_RADIUS_M * SINK_STOP_RADIUS_M {
            *position_m = stop_m + from_stop.normalize_or(normal) * SINK_STOP_RADIUS_M;
        }
        let freedom_m = vertex.freedom_m * freedom_scale;
        *position_m = place_m + (*position_m - place_m).clamp_length_max(freedom_m);
    }
}

impl Held {
    fn of(pose: &ClothPose, entity_rotation: Quat) -> Self {
        let vertices = pose.cloth.vertices.iter();
        let places_m: Vec<Vec3> = vertices
            .map(|vertex| {
                let placed = vertex.skin.blend(pose.skinning_matrices);
                entity_rotation * placed.transform_point3(vertex.position_m.into())
            })
            .collect();
        let mut normals = vec![Vec3::ZERO; places_m.len()];
        for triangle in &pose.rig.triangles {
            let corners = triangle.corners.map(|corner| corner as usize);
            let [a, b, c] = corners.map(|corner| places_m[corner]);
            for corner in corners {
                normals[corner] += (b - a).cross(c - a);
            }
        }
        for normal in &mut normals {
            *normal = normal.normalize_or_zero();
        }
        let capsules = pose.rig.capsules.iter();
        let capsules = capsules.map(|capsule| {
            placed(
                capsule,
                &pose.model_matrices[capsule.joint as usize],
                entity_rotation,
            )
        });
        Self {
            capsules: capsules.collect(),
            places_m,
            normals,
        }
    }

    fn differs_from(&self, other: &Self) -> bool {
        let mut places = self.places_m.iter().zip(&other.places_m);
        places.any(|(own, other)| own.distance_squared(*other) > SAME_PLACE_M * SAME_PLACE_M)
    }

    fn move_by(&mut self, offset_m: Vec3) {
        for place_m in &mut self.places_m {
            *place_m += offset_m;
        }
        for capsule in &mut self.capsules {
            capsule.start_m += offset_m;
            capsule.end_m += offset_m;
        }
    }

    fn between(from: &Self, to: &Self, share: f32) -> Self {
        let mix = |from: &[Vec3], to: &[Vec3]| {
            let pairs = from.iter().zip(to);
            pairs.map(|(from, to)| from.lerp(*to, share)).collect()
        };
        let capsules = from.capsules.iter().zip(&to.capsules);
        let capsules = capsules.map(|(from, to)| BodyCapsule {
            start_m: from.start_m.lerp(to.start_m, share),
            end_m: from.end_m.lerp(to.end_m, share),
            ..*to
        });
        Self {
            places_m: mix(&from.places_m, &to.places_m),
            normals: mix(&from.normals, &to.normals),
            capsules: capsules.collect(),
        }
    }
}

/// The capsule on its joint.
fn placed(capsule: &BodyCapsule, joint: &Mat4, entity_rotation: Quat) -> BodyCapsule {
    BodyCapsule {
        start_m: entity_rotation * joint.transform_point3(capsule.start_m),
        end_m: entity_rotation * joint.transform_point3(capsule.end_m),
        ..*capsule
    }
}

/// How a point gets out that is in the capsule or closer to it than the gap; zero for any other.
fn way_out(capsule: &BodyCapsule, point_m: Vec3, gap_m: f32) -> Vec3 {
    let axis = capsule.end_m - capsule.start_m;
    let share = (point_m - capsule.start_m).dot(axis) / axis.length_squared().max(1e-8);
    let share = share.clamp(0.0, 1.0);
    let radius_m = capsule.start_radius_m.lerp(capsule.end_radius_m, share) + gap_m;
    let out = point_m - (capsule.start_m + axis * share);
    let distance_m = out.length();
    if distance_m >= radius_m || distance_m < 1e-6 {
        return Vec3::ZERO;
    }
    out * ((radius_m - distance_m) / distance_m)
}

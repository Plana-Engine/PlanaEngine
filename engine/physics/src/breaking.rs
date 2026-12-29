//! What a `Breakable` is made of once it broke: the pieces that stand and the parts that fall.

use std::collections::{BTreeMap, BTreeSet, VecDeque};
use std::sync::Arc;

use plana_asset::fracture::{Fracture, FractureMaterial};
use plana_core::asset_path::PrefabPath;
use plana_core::hash::mix_bits;
use plana_core::math::{Quat, Vec3, WorldPosition};
use plana_world::components::Transform;
use plana_world::entity::EntityId;
use rapier3d_f64::parry::bounding_volume::BoundingVolume;
use rapier3d_f64::parry::query::distance;
use rapier3d_f64::prelude::{
    ColliderHandle, Group, InteractionGroups, Pose, QueryFilter, Real, RigidBodyBuilder,
    RigidBodyHandle, SharedShape, Vector,
};

use crate::bodies::{Simulation, WantedBody, collider_for, groups_of};
use crate::components::{BodyMotionKind, CollisionMessage};
use crate::convert::{point, pose, position_of, quat_of, vector};
use crate::layers::Layers;
use crate::shapes::ColliderShape;
use crate::tag::Tag;

/// A part that fell is gone after so long, seen or not, so that rubble does not pile up without end.
const FALLEN_SEC: f32 = 14.0;
const SHRINK_SEC: f32 = 1.2;
/// Hits that would make more bodies wait for the next tick.
const MOST_NEW_BODIES_PER_TICK: usize = 96;
/// The oldest parts make room for new ones.
const MOST_FALLING: usize = 600;
/// Smaller parts are rubble: characters walk through it, and it does not collide with other rubble.
const RUBBLE_M3: f32 = 0.06;
/// Pieces fit so closely that they would wedge each other in.
const FALLING_HULL: f32 = 0.92;
const FASTEST_PIECE_MPS: f32 = 16.0;

/// Where something hit and how hard.
#[derive(Clone, Copy, Debug)]
pub(crate) struct BreakHit {
    pub position: WorldPosition,
    /// The nearest piece alone at 0.
    pub radius_m: f32,
    pub impulse_ns: Vec3,
}

impl BreakHit {
    pub fn is_finite(&self) -> bool {
        point(self.position).is_finite() && self.radius_m.is_finite() && self.impulse_ns.is_finite()
    }
}

/// Pieces that fall as one body.
#[derive(Clone)]
struct Part {
    body: RigidBodyHandle,
    pieces: BTreeMap<u32, ColliderHandle>,
    /// The origin of the body in the space of the entity, already scaled.
    center: Vector,
    /// Where the body was a tick ago.
    before: Pose,
    age_sec: f32,
    born_at_step: u64,
}

#[derive(Clone)]
pub(crate) struct Broken {
    fracture: Arc<Fracture>,
    standing_hulls: Vec<SharedShape>,
    falling_hulls: Vec<SharedShape>,
    tag: Tag,
    wanted: WantedBody,
    pub position: WorldPosition,
    pub rotation: Quat,
    scale: Vec3,
    velocity: (Vector, Vector),
    ground: RigidBodyHandle,
    standing: BTreeMap<u32, ColliderHandle>,
    /// The pieces that something else holds up. Looked for at the first hit.
    anchors: Option<BTreeSet<u32>>,
    parts: Vec<Part>,
}

/// Loose pieces, for a message.
#[derive(Clone, Debug)]
pub(crate) struct Loosened {
    pub entity: EntityId,
    pub positions: Vec<WorldPosition>,
    pub had_fallen: bool,
}

/// A piece as it is drawn.
#[derive(Clone, Copy, Debug)]
pub struct DrawnPiece<'a> {
    pub piece: u32,
    pub mesh_path: &'a str,
    /// A tick ago.
    pub before: (WorldPosition, Quat),
    pub now: (WorldPosition, Quat),
    pub scale: Vec3,
}

#[derive(Clone, Default)]
pub(crate) struct Breaking {
    pub broken: BTreeMap<EntityId, Broken>,
    pub waiting: VecDeque<(EntityId, BreakHit)>,
    pub landings: VecDeque<(EntityId, BreakHit)>,
}

fn random_direction(seed: u64) -> Vector {
    let share = |salt: u64| (mix_bits(seed ^ salt) >> 11) as f64 / (1_u64 << 52) as f64 - 1.0;
    Vector::new(share(0x51), share(0xA3), share(0xF7)).normalize_or_zero()
}

impl Broken {
    fn place(&self) -> Pose {
        pose(self.position, self.rotation)
    }
    /// In the space of the entity, scaled.
    fn center_of(&self, piece: u32) -> Vector {
        let center = Vec3::from(self.fracture.piece(piece as usize).center_m);
        vector(center * self.scale)
    }
    fn volume_m3(&self, piece: u32) -> f32 {
        let scale = self.scale.element_product().abs();
        self.fracture.piece(piece as usize).volume_m3 * scale
    }
    fn mass_kg(&self, piece: u32) -> f32 {
        let body = &self.wanted.settings.body;
        if body.motion_kind == BodyMotionKind::Dynamic {
            let whole: f32 = self.fracture.pieces().map(|piece| piece.volume_m3).sum();
            body.mass_kg * self.fracture.piece(piece as usize).volume_m3 / whole
        } else {
            self.volume_m3(piece) * self.fracture.material.density_kg_m3()
        }
    }
    fn moves(&self) -> bool {
        self.wanted.settings.body.motion_kind != BodyMotionKind::Static
    }

    /// The groups of these pieces that hold on to each other.
    fn islands(&self, pieces: &BTreeSet<u32>) -> Vec<BTreeSet<u32>> {
        let mut islands = Vec::new();
        let mut left = pieces.clone();
        while let Some(first) = left.pop_first() {
            let mut island = BTreeSet::from([first]);
            let mut waiting = vec![first];
            while let Some(piece) = waiting.pop() {
                for bond in &self.fracture.bonds {
                    let other = match bond.pieces {
                        [a, b] if a == piece => b,
                        [a, b] if b == piece => a,
                        _ => continue,
                    };
                    if left.remove(&other) {
                        island.insert(other);
                        waiting.push(other);
                    }
                }
            }
            islands.push(island);
        }
        islands
    }

    /// The nearest piece and how near it is, among those of one body.
    fn distances(
        simulation: &Simulation,
        pieces: &BTreeMap<u32, ColliderHandle>,
        hit: &BreakHit,
    ) -> Vec<(f64, u32)> {
        let at = point(hit.position);
        let distance = |(&piece, &collider): (&u32, &ColliderHandle)| {
            let collider = simulation.rapier.colliders.get(collider)?;
            let distance_m = collider
                .shape()
                .distance_to_point(collider.position(), at, true);
            Some((distance_m, piece))
        };
        pieces.iter().filter_map(distance).collect()
    }

    fn drawn(
        &self,
        piece: u32,
        (before, now): (Pose, Pose),
        center: Vector,
        share: f32,
    ) -> DrawnPiece<'_> {
        let offset = self.center_of(piece) - center;
        let place = |body: Pose| {
            (
                position_of(body.transform_point(offset)),
                quat_of(&body.rotation),
            )
        };
        DrawnPiece {
            piece,
            mesh_path: self.fracture.piece(piece as usize).mesh_path,
            before: place(before),
            now: place(now),
            scale: self.scale * share,
        }
    }

    pub fn colliders(&self) -> impl Iterator<Item = ColliderHandle> {
        self.standing.values().copied()
    }
    pub fn bodies(&self) -> impl Iterator<Item = RigidBodyHandle> {
        self.parts.iter().map(|part| part.body)
    }
    pub fn standing_count(&self) -> u32 {
        self.standing.len() as u32
    }
    pub fn material(&self) -> FractureMaterial {
        self.fracture.material
    }
    pub fn dust(&self) -> &PrefabPath {
        &self.fracture.dust
    }
    pub fn stands_at(&self, transform: &Transform) -> bool {
        self.moves()
            || self.position == transform.position
                && self.rotation == transform.rotation.normalize()
                && self.scale == transform.scale
    }
    /// Whether these are the pieces that do not stand.
    pub fn has_lost(&self, loose: &[u32]) -> bool {
        loose.len() + self.standing.len() == self.fracture.piece_count() && !self.is_new_with(loose)
    }
    fn is_new_with(&self, loose: &[u32]) -> bool {
        loose.iter().any(|piece| self.standing.contains_key(piece))
    }
    /// Whether nothing that came loose would have to stand again.
    pub fn can_lose(&self, loose: &[u32]) -> bool {
        let mut gone = 0..self.fracture.piece_count() as u32;
        gone.all(|piece| self.standing.contains_key(&piece) || loose.contains(&piece))
    }
}

/// The hull of each piece from its center, scaled.
fn hulls_of(fracture: &Fracture, scale: Vec3) -> Vec<SharedShape> {
    let is_mirrored = scale.element_product() < 0.0;
    let hull = |piece: plana_asset::fracture::Piece| {
        let corners = piece
            .hull_corners
            .iter()
            .map(|&corner| vector(Vec3::from(corner) * scale));
        let corners: Vec<Vector> = corners.collect();
        let triangles = piece.hull_triangles.iter();
        let triangles: Vec<_> = triangles
            .map(|&[a, b, c]| if is_mirrored { [a, c, b] } else { [a, b, c] })
            .collect();
        SharedShape::convex_mesh(corners.clone(), &triangles)
            .or_else(|| SharedShape::convex_hull(&corners))
            .unwrap_or_else(|| SharedShape::ball(0.02))
    };
    fracture.pieces().map(hull).collect()
}

impl Simulation {
    /// All pieces stand, in place of the whole body. The rotation has been normalized: twice gives another one, and the
    /// entity would seem to have moved.
    pub(crate) fn start_breaking(
        &mut self,
        entity: EntityId,
        fracture: Arc<Fracture>,
        (tag, wanted): (Tag, WantedBody),
        transform: &Transform,
    ) {
        let mut velocity = (Vector::ZERO, Vector::ZERO);
        let (position, rotation) = (transform.position, transform.rotation);
        if let Some(body) = self.bodies.get(&entity) {
            let moved = &self.rapier.bodies[body.handle];
            velocity = (moved.linvel(), moved.angvel());
        }
        self.remove_body(entity, None);
        self.stop_breaking(entity);
        let place = pose(position, rotation);
        let ground = self
            .rapier
            .insert_body(RigidBodyBuilder::fixed().pose(place));
        let mut broken = Broken {
            standing_hulls: hulls_of(&fracture, transform.scale),
            falling_hulls: hulls_of(&fracture, transform.scale * FALLING_HULL),
            fracture,
            tag,
            wanted,
            position,
            rotation,
            scale: transform.scale,
            velocity,
            ground,
            standing: BTreeMap::new(),
            anchors: None,
            parts: Vec::new(),
        };
        for piece in 0..broken.fracture.piece_count() as u32 {
            let at = broken.center_of(piece);
            let groups = broken.wanted.groups;
            let hull = broken.standing_hulls[piece as usize].clone();
            let collider = self.add_piece(&broken, (piece, hull), (ground, at), groups);
            broken.standing.insert(piece, collider);
        }
        self.breaking.broken.insert(entity, broken);
        self.unsynced.insert(entity);
    }

    fn add_piece(
        &mut self,
        broken: &Broken,
        (piece, hull): (u32, SharedShape),
        (body, at): (RigidBodyHandle, Vector),
        groups: InteractionGroups,
    ) -> ColliderHandle {
        let shape = ColliderShape::of_hull(hull, at);
        let settings = &broken.wanted.settings;
        let rules = (settings.friction, settings.restitution);
        let collider = collider_for(&shape, broken.tag, rules, groups)
            .mass(broken.mass_kg(piece).max(0.01).into());
        let collider = self.rapier.insert_collider(collider, Some(body));
        self.show_to_queries(collider);
        collider
    }

    pub(crate) fn stop_breaking(&mut self, entity: EntityId) {
        let Some(broken) = self.breaking.broken.remove(&entity) else {
            return;
        };
        self.unsynced.insert(entity);
        for collider in broken.colliders() {
            self.wake_touching(collider);
        }
        self.rapier.remove_body(broken.ground);
        for body in broken.bodies() {
            self.rapier.remove_body(body);
        }
    }

    /// What touches something else that stands, or else what is lowest.
    fn find_anchors(&self, entity: EntityId, broken: &Broken) -> BTreeSet<u32> {
        const NEAR_M: Real = 0.03;
        let is_held = |handle: ColliderHandle| {
            let collider = &self.rapier.colliders[handle];
            let bounds = collider.compute_aabb().loosened(NEAR_M);
            let near = self
                .rapier
                .intersect_aabb_conservative(bounds, QueryFilter::only_fixed().exclude_sensors());
            near.into_iter().any(|(_, other)| {
                Tag::of(other).entity != entity
                    && distance(
                        collider.position(),
                        collider.shape(),
                        other.position(),
                        other.shape(),
                    )
                    .map_or(true, |found| found.distance <= NEAR_M)
            })
        };
        let held: BTreeSet<u32> = (broken.standing.iter())
            .filter(|&(_, &collider)| is_held(collider))
            .map(|(&piece, _)| piece)
            .collect();
        if !held.is_empty() {
            return held;
        }
        let low_of =
            |collider: ColliderHandle| self.rapier.colliders[collider].compute_aabb().mins.y;
        let lowest = broken
            .colliders()
            .map(low_of)
            .fold(Real::INFINITY, Real::min);
        (broken.standing.iter())
            .filter(|&(_, &collider)| low_of(collider) <= lowest + NEAR_M)
            .map(|(&piece, _)| piece)
            .collect()
    }

    /// The pieces that a hit takes away from those that stand, with those that nothing holds up any more. All pieces
    /// that are loose then.
    pub(crate) fn pieces_loose_after(
        &mut self,
        entity: EntityId,
        hit: &BreakHit,
    ) -> Option<Vec<u32>> {
        let mut broken = self.breaking.broken.remove(&entity)?;
        if broken.anchors.is_none() {
            broken.anchors = Some(self.find_anchors(entity, &broken));
        }
        let mut distances = Broken::distances(self, &broken.standing, hit);
        distances.sort_by(|a, b| a.partial_cmp(b).unwrap_or(std::cmp::Ordering::Equal));
        let nearest_part = (broken.parts.iter())
            .flat_map(|part| Broken::distances(self, &part.pieces, hit))
            .fold(Real::INFINITY, |nearest, (distance_m, _)| {
                nearest.min(distance_m)
            });
        let mut left: BTreeSet<u32> = broken.standing.keys().copied().collect();
        if broken.moves() {
            left.clear();
        } else if hit.radius_m > 0.0 {
            for (distance_m, piece) in distances {
                if distance_m <= hit.radius_m.into() {
                    left.remove(&piece);
                }
            }
        } else if let Some((_, piece)) = distances.first().filter(|(near, _)| *near <= nearest_part)
        {
            left.remove(piece);
        }
        let anchors = broken.anchors.clone().unwrap_or_default();
        let stands = |island: &BTreeSet<u32>| !island.is_disjoint(&anchors);
        let kept: BTreeSet<u32> = (broken.islands(&left).into_iter())
            .filter(stands)
            .flatten()
            .collect();
        let all = 0..broken.fracture.piece_count() as u32;
        let loose = all.filter(|piece| !kept.contains(piece)).collect();
        self.breaking.broken.insert(entity, broken);
        Some(loose)
    }

    /// Takes these pieces away from those that stand. With a hit they fall; without one they fell long ago.
    pub(crate) fn follow_loose(
        &mut self,
        entity: EntityId,
        loose: &[u32],
        hit: Option<&BreakHit>,
        layers: &Layers,
    ) -> Option<Loosened> {
        let is_new = |broken: &Broken| broken.is_new_with(loose);
        if !self.breaking.broken.get(&entity).is_some_and(is_new) {
            return None;
        }
        let mut broken = self.breaking.broken.remove(&entity)?;
        let gone: BTreeMap<u32, ColliderHandle> = (loose.iter())
            .filter_map(|piece| broken.standing.remove_entry(piece))
            .collect();
        let near: BTreeSet<u32> = hit.map_or_else(BTreeSet::new, |hit| {
            let mut distances = Broken::distances(self, &gone, hit);
            distances.sort_by(|a, b| a.partial_cmp(b).unwrap_or(std::cmp::Ordering::Equal));
            let is_near = |&(index, &(distance_m, _)): &(usize, &(f64, u32))| {
                broken.moves()
                    || distance_m <= hit.radius_m.into()
                    || hit.radius_m <= 0.0 && index == 0
            };
            let near = distances.iter().enumerate().filter(is_near);
            near.map(|(_, &(_, piece))| piece).collect()
        });
        for &collider in gone.values() {
            self.wake_touching(collider);
            self.rapier.remove_collider(collider);
        }
        let mut loosened = None;
        if let Some(hit) = hit {
            let place = broken.place();
            let from = Part {
                body: broken.ground,
                pieces: gone,
                center: Vector::ZERO,
                before: place,
                age_sec: 0.0,
                born_at_step: self.steps,
            };
            let velocity = broken.velocity;
            loosened = self.break_part(
                entity,
                &mut broken,
                (&from, place, velocity),
                &near,
                hit,
                layers,
            );
        }
        self.breaking.broken.insert(entity, broken);
        loosened
    }

    /// The pieces near the hit fly off one by one; the others go on in the parts that still hold together.
    fn break_part(
        &mut self,
        entity: EntityId,
        broken: &mut Broken,
        (from, place, (linear, angular)): (&Part, Pose, (Vector, Vector)),
        near: &BTreeSet<u32>,
        hit: &BreakHit,
        layers: &Layers,
    ) -> Option<Loosened> {
        let others = from
            .pieces
            .keys()
            .filter(|piece| !near.contains(piece))
            .copied()
            .collect();
        let mut groups = broken.islands(&others);
        groups.extend(near.iter().map(|&piece| BTreeSet::from([piece])));
        let mass_kg: f32 = near.iter().map(|&piece| broken.mass_kg(piece)).sum();
        let push = vector(hit.impulse_ns) / Real::from(mass_kg.max(0.01));
        let push = push.clamp_length_max(FASTEST_PIECE_MPS.into());
        let at = point(hit.position);
        for group in groups {
            let count = group.len() as f64;
            let center = group
                .iter()
                .map(|&piece| broken.center_of(piece))
                .sum::<Vector>()
                / count;
            let center_now = place.transform_point(center - from.center);
            let mut linear = linear + angular.cross(center_now - place.translation);
            let mut angular = angular;
            let first = *group.first()?;
            if near.contains(&first) {
                let away = (center_now - at).normalize_or_zero();
                let seed = u64::from(first) << 32 | self.steps;
                let speed = push.length();
                // Of each hit a part goes sideways, and no two pieces fly alike.
                linear += push * 0.75 + (away * 0.45 + random_direction(seed) * 0.2) * speed;
                angular += random_direction(!seed) * (speed * 1.6).min(14.0);
            }
            let volume_m3: f32 = group.iter().map(|&piece| broken.volume_m3(piece)).sum();
            let groups = if volume_m3 < RUBBLE_M3 {
                let rubble = groups_of(layers, Layers::DEBRIS, false);
                let others = rubble.filter - Group::from_bits_retain(1 << Layers::DEBRIS);
                rubble.with_filter(others)
            } else {
                broken.wanted.groups
            };
            let now = Pose::from_parts(center_now, place.rotation);
            let body = RigidBodyBuilder::dynamic()
                .pose(now)
                .linvel(linear)
                .angvel(angular)
                .angular_damping(0.4)
                // Thin shards would pass through the triangles of a floor.
                .soft_ccd_prediction(0.4);
            let body = self.rapier.insert_body(body);
            let pieces = (group.iter())
                .map(|&piece| {
                    let at = broken.center_of(piece) - center;
                    let hull = broken.falling_hulls[piece as usize].clone();
                    (
                        piece,
                        self.add_piece(broken, (piece, hull), (body, at), groups),
                    )
                })
                .collect();
            broken.parts.push(Part {
                body,
                pieces,
                center,
                before: now,
                age_sec: from.age_sec,
                born_at_step: self.steps,
            });
        }
        let shown = if near.is_empty() {
            from.pieces.keys().copied().collect()
        } else {
            near.clone()
        };
        let place_of = |piece: &u32| {
            position_of(place.transform_point(broken.center_of(*piece) - from.center))
        };
        Some(Loosened {
            entity,
            positions: shown.iter().map(place_of).collect(),
            had_fallen: from.body != broken.ground,
        })
    }

    /// Breaks up what fell already, near a hit.
    pub(crate) fn hit_parts(
        &mut self,
        entity: EntityId,
        hit: &BreakHit,
        layers: &Layers,
    ) -> Vec<Loosened> {
        let Some(mut broken) = self.breaking.broken.remove(&entity) else {
            return Vec::new();
        };
        let standing = Broken::distances(self, &broken.standing, hit).into_iter();
        let nearest_standing = standing
            .map(|(near, _)| near)
            .fold(Real::INFINITY, Real::min);
        let found = broken
            .parts
            .iter()
            .enumerate()
            .filter(|(_, part)| part.born_at_step < self.steps);
        let mut found: Vec<(usize, Vec<(f64, u32)>)> = found
            .map(|(index, part)| (index, Broken::distances(self, &part.pieces, hit)))
            .collect();
        if hit.radius_m > 0.0 {
            for (_, distances) in &mut found {
                distances.retain(|&(distance_m, _)| distance_m <= hit.radius_m.into());
            }
        } else {
            let nearest = found
                .iter()
                .flat_map(|(_, distances)| distances)
                .map(|(near, _)| *near);
            let nearest = nearest.fold(nearest_standing, Real::min);
            for (_, distances) in &mut found {
                distances.retain(|&(distance_m, _)| distance_m <= nearest);
                distances.truncate(1);
            }
        }
        let mut loosened = Vec::new();
        for (index, near) in found.into_iter().rev().filter(|(_, near)| !near.is_empty()) {
            let near: BTreeSet<u32> = near.into_iter().map(|(_, piece)| piece).collect();
            let part = broken.parts.remove(index);
            let body = &self.rapier.bodies[part.body];
            if part.pieces.len() == 1 {
                let impulse = vector(hit.impulse_ns)
                    .clamp_length_max(body.mass() * Real::from(FASTEST_PIECE_MPS));
                self.rapier.bodies[part.body].apply_impulse(impulse, true);
                broken.parts.push(part);
                continue;
            }
            let state = (&part, *body.position(), (body.linvel(), body.angvel()));
            loosened.extend(self.break_part(entity, &mut broken, state, &near, hit, layers));
            self.rapier.remove_body(part.body);
        }
        self.breaking.broken.insert(entity, broken);
        loosened
    }

    /// The parts that hit something hard in this step break up in the next one.
    fn find_landings(&mut self) {
        const HARD_MPS: f32 = 3.0;
        let sides = |contact: &CollisionMessage| [contact.entity_a, contact.entity_b];
        let contacts = self.contacts.iter();
        for (entity, contact) in contacts.flat_map(|it| sides(it).map(|side| (side.entity, it))) {
            let Some((entity, broken)) =
                entity.and_then(|it| self.breaking.broken.get_key_value(&it))
            else {
                continue;
            };
            let has_parts = broken.parts.iter().any(|part| part.pieces.len() > 1);
            if contact.relative_speed_mps < HARD_MPS || !has_parts {
                continue;
            }
            let count = broken.fracture.piece_count() as f32;
            let whole_m3: f32 = (0..count as u32).map(|piece| broken.volume_m3(piece)).sum();
            let piece_m = (whole_m3 / count).cbrt();
            let hit = BreakHit {
                position: contact.contact_point,
                radius_m: 0.6 * piece_m * contact.relative_speed_mps / HARD_MPS,
                impulse_ns: Vec3::ZERO,
            };
            let is_near = |other: &(EntityId, BreakHit)| {
                other.0 == *entity
                    && other.1.position.distance_to(hit.position) < f64::from(piece_m)
            };
            if !self.breaking.landings.iter().any(is_near) {
                self.breaking.landings.push_back((*entity, hit));
            }
        }
    }

    pub(crate) fn has_room_for_pieces(made: usize) -> bool {
        made < MOST_NEW_BODIES_PER_TICK
    }

    pub(crate) fn falling_count(&self) -> usize {
        self.breaking
            .broken
            .values()
            .map(|broken| broken.parts.len())
            .sum()
    }

    /// Before a tick: drawn between where a part was and where it goes.
    pub(crate) fn remember_parts(&mut self) {
        for part in self
            .breaking
            .broken
            .values_mut()
            .flat_map(|broken| &mut broken.parts)
        {
            part.before = *self.rapier.bodies[part.body].position();
        }
    }

    /// After a step.
    pub(crate) fn age_parts(&mut self, delta_sec: f32) {
        self.find_landings();
        let mut ages: Vec<(f32, (u32, u32))> = Vec::new();
        for part in self
            .breaking
            .broken
            .values_mut()
            .flat_map(|broken| &mut broken.parts)
        {
            part.age_sec += delta_sec;
            ages.push((part.age_sec, part.body.into_raw_parts()));
        }
        ages.sort_by(|a, b| b.0.total_cmp(&a.0).then(a.1.cmp(&b.1)));
        ages.truncate(ages.len().saturating_sub(MOST_FALLING));
        for broken in self.breaking.broken.values_mut() {
            broken.parts.retain(|part| {
                let too_many = || {
                    ages.iter()
                        .any(|&(_, body)| body == part.body.into_raw_parts())
                };
                let stays = part.age_sec < FALLEN_SEC && !too_many();
                if !stays {
                    self.rapier.remove_body(part.body);
                }
                stays
            });
        }
    }

    pub(crate) fn drawn_pieces(
        &self,
        entity: EntityId,
    ) -> Option<impl Iterator<Item = DrawnPiece<'_>>> {
        let broken = self.breaking.broken.get(&entity)?;
        let place = broken.place();
        let standing = broken.standing.keys();
        let standing =
            standing.map(move |&piece| broken.drawn(piece, (place, place), Vector::ZERO, 1.0));
        let falling = broken.parts.iter().flat_map(move |part| {
            let now = *self.rapier.bodies[part.body].position();
            let share = ((FALLEN_SEC - part.age_sec) / SHRINK_SEC).clamp(0.0, 1.0);
            let pieces = part.pieces.keys();
            pieces.map(move |&piece| broken.drawn(piece, (part.before, now), part.center, share))
        });
        Some(standing.chain(falling))
    }
}

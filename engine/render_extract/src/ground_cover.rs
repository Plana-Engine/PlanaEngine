//! Where the copies of a GroundCover stand.

use std::collections::BTreeMap;
use std::f32::consts::TAU;
use std::sync::{Arc, OnceLock};

use plana_asset::mesh::Mesh;
use plana_asset::terrain::GroundPoint;
use plana_core::angle::{Degrees, Radians};
use plana_core::background;
use plana_core::math::{
    DVec2, FloatExt, Mat3, Mat4, Quat, Vec2, Vec3, WorldPosition, shortest_arc_rotation,
};
use plana_core::random::RandomStream;
use plana_physics::ground_cover::{CoverArea, GroundCover, GroundCoverRuntime};
use plana_render::scene::{MeshCopies, MeshCopy, MeshCopyGroup};
use plana_world::components::GlobalTransform;
use plana_world::entity::EntityId;
use plana_world::query::Query;

use crate::ground::{GroundPiece, Grounds};

const MAX_COPIES: f32 = 1_000_000.0;

/// A mesh of the ground that a GroundCover grows on.
#[derive(Clone, Copy)]
pub struct GroundUnderCover<'a> {
    pub mesh: &'a Mesh,
    pub cover_to_ground: Mat4,
}

/// The copies come in patches: few enough copies for a draw to be left out as a whole, enough for the draws to stay
/// few.
struct PatchGrid {
    counts: [u32; 2],
    patch_size_m: Vec2,
    corner_m: Vec2,
    copies_per_patch: f32,
}

impl PatchGrid {
    /// Of the whole cover, so that each part of it grows as the whole does.
    fn new(cover: &GroundCover) -> Self {
        const WANTED_COPIES: f32 = 512.0;
        const MIN_EDGE_M: f32 = 4.0;
        const MAX_EDGE_M: f32 = 64.0;
        let size = cover.size_m.max(Vec2::ZERO);
        let spacing_m = cover.spacing_m.max(1.0e-3);
        let most_per_m2 = MAX_COPIES / (size.x * size.y).max(1.0e-3);
        let per_m2 = (1.0 / (spacing_m * spacing_m)).min(most_per_m2);
        let edge_m = (WANTED_COPIES / per_m2)
            .sqrt()
            .clamp(MIN_EDGE_M, MAX_EDGE_M);
        let count = |length_m: f32| ((length_m / edge_m).ceil() as u32).max(1);
        let counts = [count(size.x), count(size.y)];
        let patch_size_m = Vec2::new(size.x / counts[0] as f32, size.y / counts[1] as f32);
        Self {
            counts,
            patch_size_m,
            corner_m: size * -0.5,
            copies_per_patch: per_m2 * patch_size_m.x * patch_size_m.y,
        }
    }
}

/// Parts of a cover end where its patches do.
pub fn patch_size_m(cover: &GroundCover) -> Vec2 {
    PatchGrid::new(cover).patch_size_m
}

/// Points that fill a square evenly from the first one on: M. Roberts, "The Unreasonable Effectiveness of Quasirandom
/// Sequences" (2018).
fn evenly_spread_point(index: u32, start: Vec2) -> Vec2 {
    let step = |start: f32, step: f64| {
        let value = f64::from(start) + step * f64::from(index);
        (value - value.floor()) as f32
    };
    Vec2::new(
        step(start.x, 0.754_877_666_246_692_7),
        step(start.y, 0.569_840_290_998_053_2),
    )
}

fn random_stance(random: &mut RandomStream, max_tilt: Degrees) -> Quat {
    let tilt_toward_rad = random.next_f32_in(0.0, TAU);
    let tilt_rad = Radians::from(max_tilt).0 * random.next_f32();
    let yaw_rad = random.next_f32_in(0.0, TAU);
    let tilt_axis = Vec3::new(tilt_toward_rad.cos(), 0.0, tilt_toward_rad.sin());
    Quat::from_axis_angle(tilt_axis, tilt_rad) * Quat::from_axis_angle(Vec3::Y, yaw_rad)
}

/// What the copies of a group have in common.
struct Clump {
    /// From a copy, on the XZ plane.
    to_middle: Vec2,
    scale: f32,
    lean: Quat,
}

impl Clump {
    const MOST_SCALE: f32 = 1.1;

    /// The one whose middle is closest, of one in each square of a grid.
    fn around(place: Vec2, size_m: f32, seed: u32) -> Self {
        const LEAST_SCALE: f32 = 0.7;
        const MAX_LEAN: Degrees = Degrees(9.0);
        let cell = (place / size_m).floor();
        let neighbors = (-1..=1).flat_map(|z| (-1..=1).map(move |x| Vec2::new(x as f32, z as f32)));
        let clumps = neighbors.map(|step| {
            let cell = cell + step;
            let key = |axis: f32| (axis as i64).cast_unsigned();
            let mut random =
                RandomStream::from_keys(&[u64::from(seed), key(cell.x), key(cell.y), 1]);
            let middle = (cell + Vec2::new(random.next_f32(), random.next_f32())) * size_m;
            (middle - place, random)
        });
        let closest = clumps.min_by(|a, b| a.0.length_squared().total_cmp(&b.0.length_squared()));
        let (to_middle, mut random) = closest.expect("a grid has neighbors");
        Self {
            to_middle,
            scale: random.next_f32_in(LEAST_SCALE, Self::MOST_SCALE),
            lean: random_stance(&mut random, MAX_LEAN),
        }
    }
}

impl GroundUnderCover<'_> {
    /// The highest ground above, on or below a place, and where that is; both in the space of the cover.
    fn top_at(&self, place: Vec3) -> Option<(Vec3, GroundPoint)> {
        let inside = self.cover_to_ground.transform_point3(place);
        let to_cover = self.cover_to_ground.inverse();
        let points = self.mesh.ground_at(Vec2::new(inside.x, inside.z));
        let points = points.map(|point| {
            let on_ground = Vec3::new(inside.x, point.height_m, inside.z);
            let normal = Mat3::from_mat4(self.cover_to_ground).transpose() * point.normal;
            let normal = normal.normalize();
            let point = GroundPoint { normal, ..point };
            (to_cover.transform_point3(on_ground), point)
        });
        points.max_by(|a, b| a.0.y.total_cmp(&b.0.y))
    }
}

/// Moves a copy from the XZ plane onto the ground; none where nothing grows. Beside the ground it stays.
/// `grows_below` is a random number from 0 to 1.
fn stand(
    cover: &GroundCover,
    grounds: &[GroundUnderCover],
    grows_below: f32,
    copy: MeshCopy,
) -> Option<MeshCopy> {
    let tops = grounds
        .iter()
        .filter_map(|ground| ground.top_at(copy.position));
    let top = tops.max_by(|a, b| a.0.y.total_cmp(&b.0.y));
    let Some((position, ground)) = top else {
        return Some(copy);
    };
    let density = ground.layer_weights.dot(cover.layer_density_scale);
    let flattest_allowed = Radians::from(cover.max_slope_deg).0.cos();
    if grows_below >= density || ground.normal.y < flattest_allowed {
        return None;
    }
    let up = Vec3::Y
        .lerp(ground.normal, cover.slope_align_weight)
        .normalize();
    Some(MeshCopy {
        position,
        rotation: shortest_arc_rotation(Vec3::Y, up) * copy.rotation,
        ..copy
    })
}

fn fill_patch(
    cover: &GroundCover,
    grounds: &[GroundUnderCover],
    grid: &PatchGrid,
    [x, z]: [u32; 2],
    out: &mut MeshCopies,
) {
    let keys = [u64::from(cover.seed), u64::from(x), u64::from(z)];
    let mut random = RandomStream::from_keys(&keys);
    let count = (grid.copies_per_patch + random.next_f32()) as u32;
    if count == 0 {
        return;
    }
    let corner = grid.corner_m + Vec2::new(x as f32, z as f32) * grid.patch_size_m;
    let view_distance_m = cover.view_distance_m.max(0.0);
    let full_density_distance_m = cover.full_density_distance_m.clamp(0.0, view_distance_m);
    // Breaks up the lattice that the evenly spread points form.
    let jitter = 0.7 / (count as f32).sqrt();
    let start = Vec2::new(random.next_f32(), random.next_f32());
    let first = out.copies.len();
    for index in 0..count {
        let shift = Vec2::new(random.next_f32_in(-0.5, 0.5), random.next_f32_in(-0.5, 0.5));
        let in_patch = (evenly_spread_point(index, start) + shift * jitter)
            .max(Vec2::ZERO)
            .min(Vec2::splat(1.0));
        let mut place = corner + in_patch * grid.patch_size_m;
        let mut scale = random.next_f32_in(cover.min_scale, cover.max_scale);
        let mut rotation = random_stance(&mut random, cover.max_tilt_deg);
        if let Some(size_m) = cover.clump_size_m {
            const PULLED_SHARE: f32 = 0.28;
            let clump = Clump::around(place, size_m, cover.seed);
            place += clump.to_middle * PULLED_SHARE;
            scale *= clump.scale;
            rotation = clump.lean * rotation;
        }
        let rank = (index as f32 + 0.5) / count as f32;
        let copy = MeshCopy {
            position: Vec3::new(place.x, 0.0, place.y),
            scale,
            rotation,
            visible_distance_m: view_distance_m.lerp(full_density_distance_m, rank),
        };
        let grows_below = random.next_f32();
        out.copies.extend(stand(cover, grounds, grows_below, copy));
    }
    let Some(copy) = out.copies.get(first) else {
        return;
    };
    let (mut low, mut high) = (copy.position, copy.position);
    for copy in &out.copies[first..] {
        low = low.min(copy.position);
        high = high.max(copy.position);
    }
    out.groups.push(MeshCopyGroup {
        copies: first as u32..out.copies.len() as u32,
        center: (low + high) * 0.5,
        radius_m: (high - low).length() * 0.5,
        max_scale: cover.min_scale.max(cover.max_scale) * Clump::MOST_SCALE,
    });
}

/// The same for the same input on every machine.
pub fn place_ground_cover(
    cover: &GroundCover,
    area: CoverArea,
    grounds: &[GroundUnderCover],
) -> MeshCopies {
    let grid = PatchGrid::new(cover);
    let patch_at = |corner_m: Vec2| {
        let patches = (corner_m - grid.corner_m) / grid.patch_size_m.max(Vec2::splat(1.0e-3));
        let patches = patches.round().max(Vec2::ZERO);
        [patches.x as u32, patches.y as u32]
    };
    let (first, end) = (patch_at(area.min_m), patch_at(area.max_m));
    let mut placed = MeshCopies::default();
    for z in first[1]..end[1].min(grid.counts[1]) {
        for x in first[0]..end[0].min(grid.counts[0]) {
            fill_patch(cover, grounds, &grid, [x, z], &mut placed);
        }
    }
    placed
}

pub(crate) type Covers<'w> = Query<'w, (&'static GroundCover, &'static GroundCoverRuntime)>;

/// The places of the copies of every GroundCover, kept until it or the ground under it changes.
#[derive(Default)]
pub(crate) struct DrawnCovers(BTreeMap<EntityId, DrawnCover>);

struct DrawnCover {
    made_from: GroundCover,
    area: CoverArea,
    place: GlobalTransform,
    revision: u64,
    pieces: Vec<GroundPiece>,
    /// Filled by a thread in the background.
    growing: Arc<OnceLock<Arc<MeshCopies>>>,
    /// The former ones, until the new ones are there.
    shown: Option<Arc<MeshCopies>>,
}

impl DrawnCover {
    fn grow(&mut self) {
        let growing = Arc::new(OnceLock::new());
        self.growing = growing.clone();
        let (cover, area) = (self.made_from.clone(), self.area);
        let place = self.place.clone();
        let pieces = self.pieces.clone();
        background::spawn("extract.grow_ground_cover", move || {
            growing.get_or_init(|| place_on_pieces(&cover, area, &place, &pieces));
        });
    }

    /// Empty while nothing is there yet, unless they are to be seen `now`.
    fn copies(&mut self, now: bool) -> Arc<MeshCopies> {
        if now {
            let place = || place_on_pieces(&self.made_from, self.area, &self.place, &self.pieces);
            self.shown = Some(self.growing.get_or_init(place).clone());
        } else if let Some(grown) = self.growing.get() {
            self.shown = Some(grown.clone());
        }
        self.shown.clone().unwrap_or_default()
    }
}

fn place_on_pieces(
    cover: &GroundCover,
    area: CoverArea,
    place: &GlobalTransform,
    pieces: &[GroundPiece],
) -> Arc<MeshCopies> {
    let under_cover = pieces.iter().map(|piece| GroundUnderCover {
        mesh: &piece.mesh,
        cover_to_ground: matrix_from(place, &piece.place),
    });
    Arc::new(place_ground_cover(
        cover,
        area,
        &under_cover.collect::<Vec<_>>(),
    ))
}

fn matrix_from(from: &GlobalTransform, to: &GlobalTransform) -> Mat4 {
    let between = from.position.offset_from(to.position).as_vec3();
    let from_to_world = Mat4::from_scale_rotation_translation(from.scale, from.rotation, between);
    let to_to_world = Mat4::from_scale_rotation_translation(to.scale, to.rotation, Vec3::ZERO);
    to_to_world.inverse() * from_to_world
}

fn pieces_under(
    grounds: &Grounds,
    cover: &GroundCover,
    area: CoverArea,
    place: &GlobalTransform,
) -> Vec<GroundPiece> {
    // A clump pulls its copies together, also over the edge.
    let margin_m = Vec2::splat(cover.clump_size_m.unwrap_or(0.0));
    let (min, max) = (area.min_m - margin_m, area.max_m + margin_m);
    let corners = [
        (min.x, min.y),
        (min.x, max.y),
        (max.x, min.y),
        (max.x, max.y),
    ]
    .map(|(x, z)| {
        let corner = place.transform_point3(Vec3::new(x, 0.0, z));
        DVec2::new(corner.x, corner.z)
    });
    let low = corners.into_iter().fold(DVec2::INFINITY, DVec2::min);
    let high = corners.into_iter().fold(DVec2::NEG_INFINITY, DVec2::max);
    grounds.pieces_over(low, high).cloned().collect()
}

impl DrawnCovers {
    pub fn forget_removed(&mut self, present: &Covers) {
        self.0.retain(|&entity, _| present.contains(entity));
    }

    /// The places of an entity's GroundCover; none without one.
    pub fn copies_of(
        &mut self,
        things: &ThingsAround,
        entity: EntityId,
        place: &GlobalTransform,
    ) -> Option<Arc<MeshCopies>> {
        let (cover, runtime) = things.covers.get(entity)?;
        let area = cover.area(runtime);
        let revision = things.grounds.revision();
        let known = self.0.entry(entity).or_insert_with(|| DrawnCover {
            made_from: cover.clone(),
            area,
            place: place.clone(),
            revision: u64::MAX,
            pieces: Vec::new(),
            growing: Arc::default(),
            shown: None,
        });
        let is_same = known.made_from == *cover && known.area == area && known.place == *place;
        let is_new = known.revision == u64::MAX;
        if !is_same || known.revision != revision {
            let pieces = pieces_under(things.grounds, cover, area, place);
            if is_new || !is_same || known.pieces != pieces {
                known.made_from = cover.clone();
                known.area = area;
                known.place = place.clone();
                known.pieces = pieces;
                known.grow();
            }
            known.revision = revision;
        }
        let is_visible = || {
            let middle_m = (area.min_m + area.max_m) * 0.5;
            let middle = place.transform_point3(Vec3::new(middle_m.x, 0.0, middle_m.y));
            let outside_m = things.camera.offset_from(middle).as_vec3().length();
            let size_m =
                ((area.max_m - area.min_m) * 0.5).length() * place.scale.abs().max_element();
            outside_m - size_m < cover.view_distance_m
        };
        let now = things.wait || (known.shown.is_none() && is_visible());
        Some(known.copies(now))
    }
}

/// What the places of the copies depend on.
pub(crate) struct ThingsAround<'a, 'w> {
    pub covers: &'a Covers<'w>,
    pub grounds: &'a Grounds,
    pub camera: WorldPosition,
    /// Else the places appear in a later frame, except where the camera is.
    pub wait: bool,
}

/// What finds the places of the copies of a mesh with a GroundCover.
pub(crate) struct GrowingThings<'a, 'w> {
    pub drawn: &'a mut DrawnCovers,
    pub around: ThingsAround<'a, 'w>,
}

impl GrowingThings<'_, '_> {
    pub fn copies_of(
        &mut self,
        entity: EntityId,
        place: &GlobalTransform,
    ) -> Option<Arc<MeshCopies>> {
        self.drawn.copies_of(&self.around, entity, place)
    }
}

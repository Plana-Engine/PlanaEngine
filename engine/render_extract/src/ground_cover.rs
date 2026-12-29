//! Where the copies of a GroundCover stand.

use std::f32::consts::TAU;

use plana_asset::terrain::Terrain;
use plana_core::angle::{Degrees, Radians};
use plana_core::math::{FloatExt, Mat3, Mat4, Quat, Vec2, Vec3, shortest_arc_rotation};
use plana_core::random::RandomStream;
use plana_physics::terrain::GroundCover;
use plana_render::scene::{MeshCopies, MeshCopy, MeshCopyGroup};

const MAX_COPIES: f32 = 1_000_000.0;

/// The terrain that a GroundCover grows on.
#[derive(Clone, Copy)]
pub struct GroundUnderCover<'a> {
    pub terrain: &'a Terrain,
    pub cover_to_terrain: Mat4,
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
    /// Moves a copy from the XZ plane onto the terrain; none where nothing grows. Beside the terrain it stays.
    /// `grows_below` is a random number from 0 to 1.
    fn stand(&self, cover: &GroundCover, grows_below: f32, copy: MeshCopy) -> Option<MeshCopy> {
        let in_terrain = self.cover_to_terrain.transform_point3(copy.position);
        let Some(ground) = self.terrain.sample(Vec2::new(in_terrain.x, in_terrain.z)) else {
            return Some(copy);
        };
        let layers = ground.layer_weights.iter();
        let density: f32 = layers
            .zip(cover.layer_density_scale.to_array())
            .map(|(weight, scale)| weight * scale)
            .sum();
        let flattest_allowed = Radians::from(cover.max_slope_deg).0.cos();
        if grows_below >= density || ground.normal.y < flattest_allowed {
            return None;
        }
        let on_ground = Vec3::new(in_terrain.x, ground.height_m, in_terrain.z);
        let to_cover = Mat3::from_mat4(self.cover_to_terrain).transpose();
        let normal = (to_cover * ground.normal).normalize();
        let up = Vec3::Y.lerp(normal, cover.slope_align_weight).normalize();
        Some(MeshCopy {
            position: self.cover_to_terrain.inverse().transform_point3(on_ground),
            rotation: shortest_arc_rotation(Vec3::Y, up) * copy.rotation,
            ..copy
        })
    }
}

fn fill_patch(
    cover: &GroundCover,
    ground: Option<&GroundUnderCover>,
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
        let copy = match ground {
            Some(ground) => ground.stand(cover, grows_below, copy),
            None => Some(copy),
        };
        out.copies.extend(copy);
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
pub fn place_ground_cover(cover: &GroundCover, ground: Option<&GroundUnderCover>) -> MeshCopies {
    let grid = PatchGrid::new(cover);
    let mut placed = MeshCopies::default();
    for z in 0..grid.counts[1] {
        for x in 0..grid.counts[0] {
            fill_patch(cover, ground, &grid, [x, z], &mut placed);
        }
    }
    placed
}

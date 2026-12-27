//! The waves wind raises, as sums of sine waves whose sizes follow measured seas (JONSWAP in water of finite depth).

use std::f32::consts::{PI, TAU};

use plana_core::math::{DVec2, Vec2, Vec3};
use plana_core::random::RandomStream;
use rayon::prelude::*;

use crate::components::Sea;
use crate::shore_waves::ShoreWaveTrain;

pub(crate) const GRAVITY_MPS2: f32 = 9.81;

pub const PATCH_COUNT: usize = 3;
/// None is a multiple of another, so the three together do not visibly repeat.
const PATCH_SIZES_M: [f32; PATCH_COUNT] = [173.0, 41.0, 9.7];
/// The longest wave of a patch goes this many times into it.
const FEWEST_WAVES_PER_PATCH: f32 = 6.0;
/// The waves of the finest patch are too short to leave foam.
const PATCHES_THAT_BREAK: usize = 2;
/// Pulls the water toward the crests, which makes them sharper than the troughs.
const CHOPPINESS: f32 = 1.15;

const CELLS: usize = SeaWavePatch::CELLS;
const CELL_COUNT: usize = CELLS * CELLS;

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct SeaPoint {
    /// Of the water that rests at this place.
    pub offset_m: Vec3,
    /// Below 0 the crest has folded over itself.
    pub fold: f32,
    pub velocity_mps: Vec3,
    /// How much the surface climbs along x and z.
    pub slope: Vec2,
    /// How much of the water is white, 0 to 1.
    pub foam: f32,
}

impl Default for SeaPoint {
    fn default() -> Self {
        Self {
            offset_m: Vec3::ZERO,
            fold: 1.0,
            velocity_mps: Vec3::ZERO,
            slope: Vec2::ZERO,
            foam: 0.0,
        }
    }
}

/// Repeats every `size_m` along x and z.
#[derive(Clone, Debug)]
pub struct SeaWavePatch {
    pub size_m: f32,
    /// `CELLS` rows along z of `CELLS` points along x.
    pub points: Vec<SeaPoint>,
}

impl SeaWavePatch {
    pub const CELLS: usize = 128;

    /// Without the foam.
    pub fn sample(&self, position_xz_m: DVec2) -> SeaPoint {
        let at = position_xz_m * (CELLS as f64 / f64::from(self.size_m));
        let (corner_x, corner_z) = (at.x.floor(), at.y.floor());
        let (within_x, within_z) = ((at.x - corner_x) as f32, (at.y - corner_z) as f32);
        let wrap = |index: f64| index.rem_euclid(CELLS as f64) as usize % CELLS;
        let mut out = SeaPoint {
            fold: 0.0,
            ..SeaPoint::default()
        };
        for (z, weight_z) in [(corner_z, 1.0 - within_z), (corner_z + 1.0, within_z)] {
            for (x, weight_x) in [(corner_x, 1.0 - within_x), (corner_x + 1.0, within_x)] {
                let point = &self.points[wrap(z) * CELLS + wrap(x)];
                let weight = weight_x * weight_z;
                out.offset_m += point.offset_m * weight;
                out.fold += point.fold * weight;
                out.velocity_mps += point.velocity_mps * weight;
                out.slope += point.slope * weight;
            }
        }
        out
    }

    /// Folded crests turn white. What an earlier moment of this patch left fades over the time between them.
    pub fn add_foam(&mut self, earlier: Option<(&Self, f32)>) {
        const WHITE_BELOW_FOLD: f32 = 0.80;
        const WHITE_PER_FOLD: f32 = 6.0;
        const FOAM_LIFE_SEC: f32 = 4.0;
        for point in &mut self.points {
            point.foam = ((WHITE_BELOW_FOLD - point.fold) * WHITE_PER_FOLD).clamp(0.0, 1.0);
        }
        if let Some((earlier, passed_sec)) = earlier {
            let kept = (-passed_sec / FOAM_LIFE_SEC).exp();
            for (point, old) in self.points.iter_mut().zip(&earlier.points) {
                point.foam = point.foam.max(old.foam * kept);
            }
        }
    }
}

/// Long, middle and short waves, each on a patch of its own.
#[derive(Clone, Debug)]
pub struct SeaSurface {
    pub time_sec: f64,
    pub patches: [SeaWavePatch; PATCH_COUNT],
}

impl SeaSurface {
    /// The surface straight above or below a place, measured from the still water; `offset_m.y` is its height.
    /// `patches_left`: how much of the waves of each patch is there, 0 to 1.
    pub fn find_at(&self, position_xz_m: DVec2, patches_left: Vec3) -> SeaPoint {
        // The waves also move water sideways: look for the water that is at this place now.
        const TRIES: usize = 4;
        let mut rest = position_xz_m;
        for _ in 0..TRIES {
            let offset_m = self.sample(rest, patches_left).offset_m;
            rest = position_xz_m - DVec2::new(offset_m.x.into(), offset_m.z.into());
        }
        self.sample(rest, patches_left)
    }

    fn sample(&self, rest_xz_m: DVec2, patches_left: Vec3) -> SeaPoint {
        let mut sum = SeaPoint::default();
        for (patch, left) in self.patches.iter().zip(patches_left.to_array()) {
            let point = patch.sample(rest_xz_m);
            sum.offset_m += point.offset_m * left;
            sum.fold += (point.fold - 1.0) * left;
            sum.velocity_mps += point.velocity_mps * left;
            sum.slope += point.slope * left;
        }
        sum
    }
}

fn angular_speed_of(wave_number: f32, depth_m: f32) -> f32 {
    (GRAVITY_MPS2 * wave_number * (wave_number * depth_m).tanh()).sqrt()
}

/// How much energy the waves of a sea have.
struct WindSea<'a> {
    sea: &'a Sea,
    peak_speed: f32,
    energy: f32,
}

impl<'a> WindSea<'a> {
    fn new(sea: &'a Sea) -> Self {
        let wind = sea.wind_speed_mps;
        Self {
            sea,
            peak_speed: 22.0 * (GRAVITY_MPS2 * GRAVITY_MPS2 / (wind * sea.fetch_m)).cbrt(),
            energy: 0.076 * (wind * wind / (sea.fetch_m * GRAVITY_MPS2)).powf(0.22),
        }
    }

    /// JONSWAP, lowered in shallow water as Kitaigorodskii found.
    fn energy_at(&self, speed: f32) -> f32 {
        let width = if speed <= self.peak_speed { 0.07 } else { 0.09 };
        let from_peak = (speed - self.peak_speed) / (width * self.peak_speed);
        let peak = 3.3_f32.powf((-0.5 * from_peak * from_peak).exp());
        let falloff = (-1.25 * (self.peak_speed / speed).powi(4)).exp();
        let depth_speed = (speed * (self.sea.depth_m / GRAVITY_MPS2).sqrt()).min(2.0);
        let shallow = if depth_speed <= 1.0 {
            0.5 * depth_speed * depth_speed
        } else {
            1.0 - 0.5 * (2.0 - depth_speed) * (2.0 - depth_speed)
        };
        self.energy * GRAVITY_MPS2 * GRAVITY_MPS2 / speed.powi(5) * falloff * peak * shallow
    }

    /// Donelan and Banner: waves near the peak run with the wind, shorter ones spread out.
    fn spread_at(&self, speed: f32, angle_rad: f32) -> f32 {
        let ratio = speed / self.peak_speed;
        let narrowness = if ratio < 0.95 {
            2.61 * ratio.max(0.56).powf(1.3)
        } else if ratio < 1.6 {
            2.28 * ratio.powf(-1.3)
        } else {
            10.0_f32.powf(-0.4 + 0.8393 * (-0.567 * (ratio * ratio).ln()).exp())
        };
        let sech = 1.0 / (narrowness * angle_rad).cosh();
        narrowness * sech * sech / (2.0 * (narrowness * PI).tanh())
    }

    /// Energy per area of wave vectors.
    fn density_at(&self, wave_vector: Vec2) -> f32 {
        let depth_m = self.sea.depth_m;
        let wave_number = wave_vector.length();
        let speed = angular_speed_of(wave_number, depth_m);
        let tanh = (wave_number * depth_m).tanh();
        let speed_per_wave_number =
            GRAVITY_MPS2 * (tanh + wave_number * depth_m * (1.0 - tanh * tanh)) / (2.0 * speed);
        let angle_rad = wave_vector.x.atan2(-wave_vector.y);
        self.energy_at(speed) * self.spread_at(speed, angle_rad) * speed_per_wave_number
            / wave_number
    }

    fn shore_waves(&self) -> ShoreWaveTrain {
        const STEPS: usize = 64;
        let step_speed = 4.0 * self.peak_speed / STEPS as f32;
        let height_variance: f32 = (0..STEPS)
            .map(|step| step_speed * self.energy_at((step as f32 + 0.5) * step_speed))
            .sum();
        // Only the larger waves make it to the beach as single ones, farther apart than they are out at sea.
        let highest_third_m = 4.0 * height_variance.sqrt();
        ShoreWaveTrain {
            height_m: 0.55 * highest_third_m,
            period_sec: 1.5 * TAU / self.peak_speed,
        }
    }
}

fn next_gaussian_pair(random: &mut RandomStream) -> Vec2 {
    let radius = (-2.0 * (1.0 - random.next_f32()).ln()).sqrt();
    let angle_rad = TAU * random.next_f32();
    Vec2::new(angle_rad.cos(), angle_rad.sin()) * radius
}

fn signed_frequency(index: usize) -> f32 {
    if index < CELLS / 2 {
        index as f32
    } else {
        index as f32 - CELLS as f32
    }
}

fn multiply_complex(a: Vec2, b: Vec2) -> Vec2 {
    Vec2::new(a.x * b.x - a.y * b.y, a.x * b.y + a.y * b.x)
}

/// A quarter turn of a complex number.
fn quarter(a: Vec2) -> Vec2 {
    Vec2::new(-a.y, a.x)
}

#[derive(Clone, Copy, Debug, Default)]
struct Wave {
    /// In rad/m.
    vector: Vec2,
    angular_speed: f32,
    /// Height, as a complex number, of the wave along the vector and of the one against it.
    along: Vec2,
    against: Vec2,
}

/// The waves of one sea. They travel along -Z. The same conditions and time always give the same surface.
#[derive(Debug)]
pub struct SeaWaves {
    sea: Sea,
    shore_waves: ShoreWaveTrain,
    patches: [Vec<Wave>; PATCH_COUNT],
    /// `exp(i * angle)` of the angles of the transform.
    roots: Vec<Vec2>,
}

impl SeaWaves {
    pub fn new(sea: &Sea) -> Self {
        let wind = WindSea::new(sea);
        let root = |index: usize| {
            let angle_rad = TAU * index as f32 / CELLS as f32;
            Vec2::new(angle_rad.cos(), angle_rad.sin())
        };
        Self {
            sea: sea.clone(),
            shore_waves: wind.shore_waves(),
            patches: std::array::from_fn(|patch| raise_waves(&wind, patch)),
            roots: (0..CELLS / 2).map(root).collect(),
        }
    }

    /// What they were made for.
    pub fn sea(&self) -> &Sea {
        &self.sea
    }
    pub fn shore_waves(&self) -> ShoreWaveTrain {
        self.shore_waves
    }

    /// `earlier` left foam that is still there.
    pub fn surface_at(&self, time_sec: f64, earlier: Option<&SeaSurface>) -> SeaSurface {
        let mut patches: [Option<SeaWavePatch>; PATCH_COUNT] = Default::default();
        patches.par_iter_mut().enumerate().for_each(|(index, out)| {
            let mut patch = self.simulate(index, time_sec);
            if index < PATCHES_THAT_BREAK {
                patch.add_foam(earlier.map(|earlier| {
                    let passed_sec = (time_sec - earlier.time_sec) as f32;
                    (&earlier.patches[index], passed_sec)
                }));
            }
            *out = Some(patch);
        });
        SeaSurface {
            time_sec,
            patches: patches.map(|patch| patch.expect("each patch is simulated")),
        }
    }

    /// Without foam.
    pub fn simulate(&self, patch: usize, time_sec: f64) -> SeaWavePatch {
        let mut height_and_offset_x = FieldPair::new();
        let mut offset_z_and_slope_x = FieldPair::new();
        let mut slope_z_and_stretch_x = FieldPair::new();
        let mut stretch_z_and_shear = FieldPair::new();
        let mut velocity_y_and_x = FieldPair::new();
        let mut velocity_z = FieldPair::new();
        for (cell, wave) in self.patches[patch].iter().enumerate() {
            if wave.angular_speed <= 0.0 {
                continue;
            }
            let turned_rad =
                (f64::from(wave.angular_speed) * time_sec % std::f64::consts::TAU) as f32;
            let turn = Vec2::new(turned_rad.cos(), -turned_rad.sin());
            let along = multiply_complex(wave.along, turn);
            let against = multiply_complex(wave.against, Vec2::new(turn.x, -turn.y));
            let height = along + against;
            let rise = quarter(against - along) * wave.angular_speed;
            let (height_turned, rise_turned) = (quarter(height), quarter(rise));
            let k = wave.vector;
            let direction = k * (CHOPPINESS / k.length());
            height_and_offset_x.set(cell, height, height_turned * direction.x);
            offset_z_and_slope_x.set(cell, height_turned * direction.y, height_turned * k.x);
            slope_z_and_stretch_x.set(cell, height_turned * k.y, height * (-k.x * direction.x));
            stretch_z_and_shear.set(
                cell,
                height * (-k.y * direction.y),
                height * (-k.x * direction.y),
            );
            velocity_y_and_x.set(cell, rise, rise_turned * direction.x);
            velocity_z.set(cell, rise_turned * direction.y, Vec2::ZERO);
        }
        let mut scratch = FieldPair::new();
        for field in [
            &mut height_and_offset_x,
            &mut offset_z_and_slope_x,
            &mut slope_z_and_stretch_x,
            &mut stretch_z_and_shear,
            &mut velocity_y_and_x,
            &mut velocity_z,
        ] {
            field.sum_waves(&mut scratch, &self.roots);
        }

        // A folded crest would divide by zero.
        const LEAST_STRETCH: f32 = 0.35;
        let point = |cell: usize| {
            let (z, x) = (cell / CELLS, cell % CELLS);
            let stretch_x = 1.0 + slope_z_and_stretch_x.second[z][x];
            let stretch_z = 1.0 + stretch_z_and_shear.first[z][x];
            let shear = stretch_z_and_shear.second[z][x];
            SeaPoint {
                offset_m: Vec3::new(
                    height_and_offset_x.second[z][x],
                    height_and_offset_x.first[z][x],
                    offset_z_and_slope_x.first[z][x],
                ),
                fold: stretch_x * stretch_z - shear * shear,
                velocity_mps: Vec3::new(
                    velocity_y_and_x.second[z][x],
                    velocity_y_and_x.first[z][x],
                    velocity_z.first[z][x],
                ),
                slope: Vec2::new(
                    offset_z_and_slope_x.second[z][x] / stretch_x.max(LEAST_STRETCH),
                    slope_z_and_stretch_x.first[z][x] / stretch_z.max(LEAST_STRETCH),
                ),
                foam: 0.0,
            }
        };
        SeaWavePatch {
            size_m: PATCH_SIZES_M[patch],
            points: (0..CELL_COUNT).map(point).collect(),
        }
    }
}

fn raise_waves(wind: &WindSea, patch: usize) -> Vec<Wave> {
    let step_rad_per_m = TAU / PATCH_SIZES_M[patch];
    let longest_wave_number = if patch == 0 {
        0.0
    } else {
        FEWEST_WAVES_PER_PATCH * step_rad_per_m
    };
    let shortest_wave_number = PATCH_SIZES_M
        .get(patch + 1)
        .map_or(0.5 * CELLS as f32 * step_rad_per_m, |next_size_m| {
            FEWEST_WAVES_PER_PATCH * TAU / next_size_m
        });
    let mut random = RandomStream::from_keys(&[patch as u64]);
    let mut waves: Vec<Wave> = (0..CELL_COUNT)
        .map(|cell| {
            let gaussian = next_gaussian_pair(&mut random);
            let vector = Vec2::new(
                signed_frequency(cell % CELLS),
                signed_frequency(cell / CELLS),
            ) * step_rad_per_m;
            let wave_number = vector.length();
            if wave_number <= longest_wave_number || wave_number > shortest_wave_number {
                return Wave::default();
            }
            Wave {
                vector,
                angular_speed: angular_speed_of(wave_number, wind.sea.depth_m),
                along: gaussian * (0.5 * step_rad_per_m * wind.density_at(vector).sqrt()),
                against: Vec2::ZERO,
            }
        })
        .collect();
    for cell in 0..CELL_COUNT {
        let opposite = |index: usize| (CELLS - index) % CELLS;
        let opposite = waves[opposite(cell / CELLS) * CELLS + opposite(cell % CELLS)].along;
        waves[cell].against = Vec2::new(opposite.x, -opposite.y);
    }
    waves
}

type Row = [f32; CELLS];

/// Two fields of real numbers, transformed together as the real and imaginary part of one.
struct FieldPair {
    first: Vec<Row>,
    second: Vec<Row>,
}

impl FieldPair {
    fn new() -> Self {
        Self {
            first: vec![[0.0; CELLS]; CELLS],
            second: vec![[0.0; CELLS]; CELLS],
        }
    }

    fn set(&mut self, cell: usize, first: Vec2, second: Vec2) {
        self.first.as_flattened_mut()[cell] = first.x - second.y;
        self.second.as_flattened_mut()[cell] = first.y + second.x;
    }

    /// Waves to heights: a Fourier transform along both axes.
    fn sum_waves(&mut self, scratch: &mut Self, roots: &[Vec2]) {
        self.transform_columns(scratch, roots);
        self.transform_columns(scratch, roots);
    }

    /// Sums the waves along z, then swaps x and z. Works on whole rows at once, which the compiler turns into vector
    /// instructions.
    fn transform_columns(&mut self, scratch: &mut Self, roots: &[Vec2]) {
        for z in 0..CELLS {
            let from = z.reverse_bits() >> (usize::BITS - CELLS.ilog2());
            scratch.first[z] = self.first[from];
            scratch.second[z] = self.second[from];
        }
        let mut span = 2;
        while span <= CELLS {
            let groups = scratch.first.chunks_exact_mut(span);
            for (first, second) in groups.zip(scratch.second.chunks_exact_mut(span)) {
                let (first_a, first_b) = first.split_at_mut(span / 2);
                let (second_a, second_b) = second.split_at_mut(span / 2);
                let rows_a = first_a.iter_mut().zip(second_a);
                let rows_b = first_b.iter_mut().zip(second_b);
                let roots = roots.iter().step_by(CELLS / span);
                for ((a, b), root) in rows_a.zip(rows_b).zip(roots) {
                    combine_rows(a, b, *root);
                }
            }
            span *= 2;
        }
        for z in 0..CELLS {
            for x in 0..CELLS {
                self.first[x][z] = scratch.first[z][x];
                self.second[x][z] = scratch.second[z][x];
            }
        }
    }
}

fn combine_rows(
    (first_a, second_a): (&mut Row, &mut Row),
    (first_b, second_b): (&mut Row, &mut Row),
    root: Vec2,
) {
    for x in 0..CELLS {
        let first = first_b[x] * root.x - second_b[x] * root.y;
        let second = first_b[x] * root.y + second_b[x] * root.x;
        first_b[x] = first_a[x] - first;
        second_b[x] = second_a[x] - second;
        first_a[x] += first;
        second_a[x] += second;
    }
}

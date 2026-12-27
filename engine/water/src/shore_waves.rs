//! The waves that come ashore: the longest of the sea, one after the other.

use plana_asset::sea_shore::SeaShoreMap;
use plana_core::math::{Vec2, Vec3, lerp, smoothstep};

use crate::sea_waves::GRAVITY_MPS2;

/// Where the water that runs up the beach is lost under the waves.
const SHEET_DEPTH_M: f32 = 0.6;
/// A little past the shore, where arrival times no longer change fast.
const ASHORE_MARGIN_M: f32 = 0.6;

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct ShoreWaveTrain {
    /// Of the crest over the still water, before the bottom changes it.
    pub height_m: f32,
    pub period_sec: f32,
}

#[derive(Clone, Copy, Debug, Default)]
pub struct ShoreWater {
    /// Of the still water; below 0 on land.
    pub depth_m: f32,
    /// Of the wave over the still water.
    pub height_m: f32,
    /// Of the water that runs up the beach, over the still water.
    pub sheet_height_m: f32,
    /// From the front of that water back; below 0 where it has not come.
    pub behind_edge_m: f32,
    /// How far that water has run up by now.
    pub run_up_m: f32,
    pub travel_xz: Vec2,
    /// Where the front of a wave falls over, more for a higher wave, 0 to 1.
    pub breaking: f32,
}

impl ShoreWater {
    pub fn is_wet(&self) -> bool {
        self.depth_m > 0.0 || self.behind_edge_m > 0.0
    }

    /// The surface over the still water where the wind waves are this high.
    pub fn surface_height_m(&self, wind_waves_m: f32) -> f32 {
        const BLEND_M: f32 = 0.05;
        let waves_m = wind_waves_m + self.height_m;
        if self.depth_m >= SHEET_DEPTH_M {
            return waves_m;
        }
        let overlap = (BLEND_M - (waves_m - self.sheet_height_m).abs()).max(0.0) / BLEND_M;
        waves_m.max(self.sheet_height_m) + 0.25 * BLEND_M * overlap * overlap
    }
}

/// How much of the wind waves of each patch is left in water this deep: long ones feel the bottom first.
pub fn wind_waves_left(depth_m: f32) -> Vec3 {
    Vec3::new(
        smoothstep(1.0, 7.0, depth_m),
        smoothstep(0.4, 3.5, depth_m),
        smoothstep(0.02, 0.35, depth_m),
    )
}

fn scramble(value: u32) -> u32 {
    let word = ((value >> ((value >> 28) + 4)) ^ value).wrapping_mul(277_803_737);
    (word >> 22) ^ word
}

fn random01(a: u32, b: u32, c: u32) -> f32 {
    let step = |value: u32| value.wrapping_mul(747_796_405).wrapping_add(2_891_336_453);
    let mixed = scramble(step(a)).wrapping_add(b);
    let mixed = step(mixed).wrapping_add(c);
    (scramble(scramble(mixed)) >> 8) as f32 / 16_777_216.0
}

/// What varies from wave to wave and along the beach.
#[derive(Clone, Copy)]
enum Vary {
    Rough = 0,
    Fine = 1,
    Height = 2,
    Late = 3,
    RunUp = 4,
    LateAsWhole = 5,
}

/// Smooth random values, 0 to 1, that differ from wave to wave.
fn unevenness(place_m: Vec2, size_m: f32, wave: i32, kind: Vary) -> f32 {
    let at = place_m / size_m;
    let corner = Vec2::new(at.x.floor(), at.y.floor());
    let within = at - corner;
    let blend = |along: f32| along * along * (3.0 - 2.0 * along);
    let (x, z) = (corner.x as i32 as u32, corner.y as i32 as u32);
    let (next_x, next_z) = (x.wrapping_add(1), z.wrapping_add(1));
    let seed = (wave as u32).wrapping_mul(8).wrapping_add(kind as u32);
    lerp(
        lerp(
            random01(x, z, seed),
            random01(next_x, z, seed),
            blend(within.x),
        ),
        lerp(
            random01(x, next_z, seed),
            random01(next_x, next_z, seed),
            blend(within.x),
        ),
        blend(within.y),
    )
}

/// Works out the same heights as engine/render/shaders/SeaShore.slang draws. None outside the map. The place is in the
/// space of the beach's terrain, the sea level too.
pub fn find_shore_water(
    beach: &SeaShoreMap,
    waves: ShoreWaveTrain,
    place_m: Vec2,
    sea_level_m: f32,
    time_sec: f64,
) -> Option<ShoreWater> {
    let sample = beach.sample(place_m, sea_level_m)?;
    let mut out = ShoreWater {
        depth_m: sea_level_m - sample.ground_height_m,
        sheet_height_m: -1000.0,
        behind_edge_m: -1000.0,
        ..ShoreWater::default()
    };
    let arrival = sample.arrival;
    let rise_depth_m = 13.0 * waves.height_m;
    let arrives = Vec2::new(arrival.travel_x, arrival.travel_z);
    let strength = arrives.length();
    let slope = arrival.beach_slope;
    if out.depth_m >= rise_depth_m || slope <= 0.0 || strength <= 0.0 {
        return Some(out);
    }
    out.travel_xz = arrives / strength;
    let wet_depth_m = out.depth_m.max(0.0);
    // The shape below was tuned for waves this many seconds apart.
    let pace = waves.period_sec / 6.8;
    let period_sec = f64::from(waves.period_sec);
    let waves_before = (time_sec / period_sec).floor();
    let wave_number = waves_before as i32;
    let since_passed_sec = (time_sec - waves_before * period_sec) as f32 - arrival.time_sec;
    let sheet_is_near = out.depth_m < SHEET_DEPTH_M;
    // The run up starts when the wave gets to the shore in front of this place.
    let mut since_ashore_sec = since_passed_sec;
    if sheet_is_near && wet_depth_m > 0.0 {
        let ashore_m = place_m + out.travel_xz * (wet_depth_m / slope + ASHORE_MARGIN_M);
        if let Some(ashore) = beach.sample(ashore_m, sea_level_m) {
            since_ashore_sec += arrival.time_sec - ashore.arrival.time_sec;
        }
    }
    let latest = (since_passed_sec / waves.period_sec).floor() as i32;
    let latest_ashore = (since_ashore_sec / waves.period_sec).floor() as i32;
    let first = if sheet_is_near {
        latest_ashore - 3
    } else {
        latest - 1
    };
    for wave in first..=latest + 2 {
        let number = wave_number + wave;
        let rough = unevenness(place_m, 14.0, number, Vary::Rough);
        let fine = unevenness(place_m, 4.5, number, Vary::Fine);
        let of_wave = |kind: Vary| random01(number as u32, 0, kind as u32);
        let height_m =
            waves.height_m * strength * (0.75 + 0.5 * of_wave(Vary::Height)) * (0.55 + 0.9 * rough);
        let late_sec = pace
            * (1.3 * (unevenness(place_m, 19.0, number, Vary::Late) - 0.5)
                + 0.35 * (fine - 0.5)
                + 0.8 * (of_wave(Vary::LateAsWhole) - 0.5));
        let wave_sec = wave as f32 * waves.period_sec + late_sec;
        if wave >= latest - 1 {
            let since = since_passed_sec - wave_sec;
            let break_depth_m = height_m / 0.62 * (0.85 + 0.4 * fine);
            let risen = (height_m * wet_depth_m.max(0.3).powf(-0.2)).min(0.62 * wet_depth_m)
                * (1.0 - smoothstep(0.3 * rise_depth_m, rise_depth_m, wet_depth_m));
            let steep = 1.0 - smoothstep(0.9 * break_depth_m, 3.2 * break_depth_m, wet_depth_m);
            let length_sec = pace
                * if since < 0.0 {
                    lerp(0.95, 0.13, steep)
                } else {
                    lerp(1.1, 0.85, steep)
                };
            let sech = 1.0 / (1.6 * since.abs() / length_sec).min(20.0).cosh();
            out.height_m += risen * sech * sech;
            let broken = 1.0 - smoothstep(0.72 * break_depth_m, 1.12 * break_depth_m, wet_depth_m);
            let from_front = since / 0.2;
            let breaking =
                broken * smoothstep(0.12, 0.45, risen) * (-from_front * from_front).exp();
            out.breaking = out.breaking.max(breaking);
        }
        // The water that runs up the beach is thrown up it like a stone, and gravity pulls it back.
        let ran_sec = since_ashore_sec - wave_sec + 0.25;
        if sheet_is_near && ran_sec > 0.0 {
            let start_mps = 1.04
                * (GRAVITY_MPS2 * height_m).sqrt()
                * (0.88 + 0.24 * unevenness(place_m, 2.3, number, Vary::RunUp));
            let run_up_m =
                start_mps * ran_sec - 0.5 * 0.82 * GRAVITY_MPS2 * slope * ran_sec * ran_sec;
            out.run_up_m = out.run_up_m.max(run_up_m);
        }
    }
    out.height_m = out.height_m.min(0.8 * wet_depth_m);
    if sheet_is_near {
        out.behind_edge_m = out.run_up_m + out.depth_m / slope;
        out.sheet_height_m = -out.depth_m
            + 0.3 * slope * out.behind_edge_m.max(0.0) * smoothstep(0.0, 0.5, out.behind_edge_m);
    }
    Some(out)
}

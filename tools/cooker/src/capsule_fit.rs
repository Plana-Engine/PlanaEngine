//! Finds the capsule with the least distance to a surface, as in "Keep it SMPL" (Bogo et al. 2016), section 3.1, by the
//! Levenberg-Marquardt method. Cauchy weights keep ornaments that stand off the body from pulling at it.

use plana_core::math::Vec3;

#[derive(Clone, Copy, Debug, Default)]
pub struct SurfacePoint {
    pub position_m: Vec3,
    pub area_m2: f32,
}

#[derive(Clone, Copy, Debug, Default)]
pub struct Capsule {
    pub start_m: Vec3,
    pub end_m: Vec3,
    pub start_radius_m: f32,
    pub end_radius_m: f32,
}

/// The numbers in meters that a capsule is made of. Unused ones stay zero.
pub type CapsuleNumbers = [f32; MAX_NUMBERS];

const MAX_NUMBERS: usize = 6;
const MAX_STEPS: usize = 60;
const DIFFERENCE_STEP_M: f32 = 1e-3;
/// A point this far from the capsule counts half.
const OUTLIER_DISTANCE_M: f64 = 0.01;

type Row = [f64; MAX_NUMBERS + 1];

fn distance_m(capsule: &Capsule, point_m: Vec3) -> f64 {
    let along_m = capsule.end_m - capsule.start_m;
    let length_squared = along_m.dot(along_m);
    let share = if length_squared > 1e-10 {
        ((point_m - capsule.start_m).dot(along_m) / length_squared).clamp(0.0, 1.0)
    } else {
        0.0
    };
    let radius_m = capsule.start_radius_m * (1.0 - share) + capsule.end_radius_m * share;
    f64::from((point_m - capsule.start_m - along_m * share).length() - radius_m)
}

fn cost(surface: &[SurfacePoint], capsule: &Capsule) -> f64 {
    let mut sum = 0.0;
    for point in surface {
        let ratio = distance_m(capsule, point.position_m) / OUTLIER_DISTANCE_M;
        sum += f64::from(point.area_m2) * (ratio * ratio).ln_1p();
    }
    sum
}

/// Solves for a symmetric positive matrix with its right side in the last column.
fn solve(mut rows: [Row; MAX_NUMBERS], count: usize) -> CapsuleNumbers {
    for pivot in 0..count {
        for other in (0..count).filter(|&other| other != pivot) {
            let factor = rows[other][pivot] / rows[pivot][pivot];
            for column in pivot..=MAX_NUMBERS {
                rows[other][column] -= factor * rows[pivot][column];
            }
        }
    }
    let mut solution = CapsuleNumbers::default();
    for index in 0..count {
        solution[index] = (rows[index][MAX_NUMBERS] / rows[index][index]) as f32;
    }
    solution
}

pub fn fit_capsule(
    surface: &[SurfacePoint],
    start: CapsuleNumbers,
    number_count: usize,
    make_capsule: impl Fn(&CapsuleNumbers) -> Capsule,
) -> Capsule {
    let mut best = start;
    let mut capsule = make_capsule(&best);
    let mut best_cost = cost(surface, &capsule);
    let mut damping = 1e-3;
    for _ in 0..MAX_STEPS {
        if damping >= 1e6 {
            break;
        }
        let mut moved = [Capsule::default(); MAX_NUMBERS];
        for index in 0..number_count {
            let mut numbers = best;
            numbers[index] += DIFFERENCE_STEP_M;
            moved[index] = make_capsule(&numbers);
        }
        let mut rows = [Row::default(); MAX_NUMBERS];
        let mut area_m2 = 0.0;
        for point in surface {
            let here_m = distance_m(&capsule, point.position_m);
            let ratio = here_m / OUTLIER_DISTANCE_M;
            let weight = f64::from(point.area_m2) / (1.0 + ratio * ratio);
            area_m2 += weight;
            let mut slope = [0.0; MAX_NUMBERS];
            for index in 0..number_count {
                slope[index] = (distance_m(&moved[index], point.position_m) - here_m)
                    / f64::from(DIFFERENCE_STEP_M);
            }
            for first in 0..number_count {
                for second in 0..number_count {
                    rows[first][second] += weight * slope[first] * slope[second];
                }
                rows[first][MAX_NUMBERS] -= weight * slope[first] * here_m;
            }
        }
        for (index, row) in rows.iter_mut().enumerate().take(number_count) {
            row[index] += damping * area_m2;
        }
        let change = solve(rows, number_count);
        let mut next = best;
        for index in 0..number_count {
            next[index] += change[index];
        }
        let next_capsule = make_capsule(&next);
        let next_cost = cost(surface, &next_capsule);
        if next_cost.partial_cmp(&best_cost) != Some(std::cmp::Ordering::Less) {
            damping *= 10.0;
            continue;
        }
        let is_done = best_cost - next_cost < best_cost * 1e-6;
        best = next;
        capsule = next_capsule;
        best_cost = next_cost;
        damping *= 0.1;
        if is_done {
            break;
        }
    }
    capsule
}

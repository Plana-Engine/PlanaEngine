//! What the programs in `examples` share: the random numbers of `cpp/support.h` and the comparison with what a C++
//! program wrote.

use plana_core::math::{Mat4, Quat, Vec3};
use std::collections::BTreeMap;
use std::fs::File;
use std::io::{BufRead, BufReader, Lines};
use std::iter::Peekable;
use std::process::ExitCode;

const MAX_DISTANCE_M: f32 = 1e-3;
const MAX_TURN_DEG: f32 = 0.1;
const MAX_RELATIVE: f32 = 1e-4;
/// Below this a number is compared as if it were this large: 1e-4 of it is 0.1 mm or 0.006 degrees.
const SMALLEST_NUMBER: f32 = 1.0;

/// The same numbers as `Random` in `cpp/support.h`.
pub struct Random(pub u64);

impl Random {
    pub fn next_number(&mut self) -> u64 {
        self.0 = self.0.wrapping_add(0x9E37_79B9_7F4A_7C15);
        let mut z = self.0;
        z = (z ^ (z >> 30)).wrapping_mul(0xBF58_476D_1CE4_E5B9);
        z = (z ^ (z >> 27)).wrapping_mul(0x94D0_49BB_1331_11EB);
        z ^ (z >> 31)
    }
    pub fn within(&mut self, low: f32, high: f32) -> f32 {
        low + (high - low) * ((self.next_number() >> 40) as f32 / 16_777_216.0)
    }
    pub fn one_in(&mut self, count: u64) -> bool {
        self.next_number().is_multiple_of(count)
    }
    pub fn one_in_or(&mut self, count: u64, low: f32, high: f32, otherwise: f32) -> f32 {
        if self.one_in(count) {
            self.within(low, high)
        } else {
            otherwise
        }
    }
    pub fn vector(&mut self, reach: f32) -> Vec3 {
        Vec3::new(
            self.within(-reach, reach),
            self.within(-reach, reach),
            self.within(-reach, reach),
        )
    }
    pub fn turn(&mut self, reach: f32) -> Quat {
        let axis = self.vector(reach);
        turn(axis.x, axis.y, axis.z)
    }
}

pub fn turn(x: f32, y: f32, z: f32) -> Quat {
    Quat::from_array([x, y, z, 1.0]).normalize()
}

#[derive(Default)]
struct Spread {
    lines: usize,
    lines_off: usize,
    first_off: String,
    distance_m: f32,
    turn_deg: f32,
    relative: f32,
}

/// What this program made against what the C++ program wrote.
pub struct Comparison {
    lines: Peekable<Lines<BufReader<File>>>,
    pub case: String,
    spreads: BTreeMap<String, Spread>,
}

impl Comparison {
    /// Reads the file that the first argument of the program names.
    pub fn of_arguments() -> Self {
        let path = std::env::args().nth(1);
        let file = path.map(File::open);
        Self {
            lines: BufReader::new(
                file.and_then(Result::ok)
                    .expect("the file with the output of the C++ program"),
            )
            .lines()
            .peekable(),
            case: String::new(),
            spreads: BTreeMap::new(),
        }
    }

    pub fn has_more(&mut self) -> bool {
        self.lines.peek().is_some()
    }

    fn expected(&mut self, label: &str, count: usize) -> Vec<f32> {
        let line = self
            .lines
            .next()
            .expect("the C++ program wrote less")
            .expect("the file can be read");
        let mut words = line.split(' ');
        assert_eq!(words.next(), Some(label), "the C++ program wrote this next");
        let values: Vec<f32> = words.map(|word| word.parse().expect("a number")).collect();
        assert_eq!(values.len(), count, "numbers of {label} in {}", self.case);
        values
    }

    fn record(&mut self, label: &str, distance_m: f32, turn_deg: f32, relative: f32) {
        let spread = self.spreads.entry(label.to_owned()).or_default();
        spread.lines += 1;
        // Written so that a NaN is off.
        let near =
            distance_m <= MAX_DISTANCE_M && turn_deg <= MAX_TURN_DEG && relative <= MAX_RELATIVE;
        if !near {
            spread.lines_off += 1;
            if spread.first_off.is_empty() {
                spread.first_off.clone_from(&self.case);
            }
        }
        spread.distance_m = spread.distance_m.max(distance_m);
        spread.turn_deg = spread.turn_deg.max(turn_deg);
        spread.relative = spread.relative.max(relative);
    }

    pub fn numbers(&mut self, label: &str, values: &[f32]) {
        let expected = self.expected(label, values.len());
        let relative = std::iter::zip(values, &expected)
            .map(|(value, expected)| (value - expected).abs() / expected.abs().max(SMALLEST_NUMBER))
            .fold(0.0, f32::max);
        self.record(label, 0.0, 0.0, relative);
    }

    /// Compares, and returns what the C++ program wrote.
    pub fn points(&mut self, label: &str, points: &[Vec3]) -> Vec<Vec3> {
        let expected: Vec<Vec3> = self
            .expected(label, points.len() * 3)
            .as_chunks()
            .0
            .iter()
            .map(|&[x, y, z]| Vec3::new(x, y, z))
            .collect();
        let distance_m = std::iter::zip(points, &expected)
            .map(|(&point, &expected)| (point - expected).length())
            .fold(0.0, f32::max);
        self.record(label, distance_m, 0.0, 0.0);
        expected
    }

    pub fn matrices(&mut self, label: &str, matrices: &[Mat4]) {
        let expected = self.expected(label, matrices.len() * 12);
        let (mut distance_m, mut turn_deg) = (0.0_f32, 0.0_f32);
        for (matrix, expected) in std::iter::zip(matrices, expected.as_chunks::<12>().0) {
            let column = |index: usize| {
                Vec3::new(
                    expected[index * 3],
                    expected[index * 3 + 1],
                    expected[index * 3 + 2],
                )
            };
            distance_m = distance_m.max((matrix.w_axis.truncate() - column(3)).length());
            for (axis, own) in matrix.0[..3].iter().enumerate() {
                let (own, other) = (own.truncate(), column(axis));
                let turned = own.cross(other).length().atan2(own.dot(other));
                turn_deg = turn_deg.max(turned.to_degrees());
            }
        }
        self.record(label, distance_m, turn_deg, 0.0);
    }

    /// Prints every spread, and fails when one is over the tolerance.
    pub fn report(&self) -> ExitCode {
        println!(
            "{:<36}{:>9}{:>8}{:>12}{:>12}{:>12}  first off",
            "", "results", "off", "mm", "degrees", "relative"
        );
        for (label, spread) in &self.spreads {
            println!(
                "{label:<36}{:>9}{:>8}{:>12.5}{:>12.5}{:>12.1e}  {}",
                spread.lines,
                spread.lines_off,
                spread.distance_m * 1000.0,
                spread.turn_deg,
                spread.relative,
                spread.first_off
            );
        }
        if self.spreads.values().all(|spread| spread.lines_off == 0) {
            ExitCode::SUCCESS
        } else {
            ExitCode::FAILURE
        }
    }
}

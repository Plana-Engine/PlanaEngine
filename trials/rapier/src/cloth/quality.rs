//! What is wrong with a cloth: it trembles, stretches, sinks into the legs or hangs stiff.

use super::Vec3;
use super::drape::Drape;
use super::recording::Recording;

/// From when the avatar of the walking recording has stood still for a second and a half.
const STANDING_FROM: usize = 660;

pub struct ClothFaults {
    /// How much a vertex changes its way from tick to tick, beyond what the bones do.
    tremble_standing_mm: Vec<f32>,
    tremble_moving_mm: Vec<f32>,
    stretch_percent: Vec<f32>,
    in_leg_mm: Vec<f32>,
    /// Between the cloth and where the bones hold it: 0 would be no simulation at all.
    away_mm: Vec<f32>,
}

fn quantile(samples: &[f32], share: f32) -> f32 {
    let mut sorted = samples.to_vec();
    sorted.sort_by(f32::total_cmp);
    sorted.get(((sorted.len() as f32 - 1.0) * share) as usize).copied().unwrap_or(f32::NAN)
}

impl ClothFaults {
    pub fn header() -> &'static str {
        "tremble mm standing p50/p99/max | moving p50/p99/max | stretch % p99/max | in leg mm p99/max | away mm p50/p99"
    }

    pub fn row(&self) -> String {
        let q = quantile;
        format!(
            "{:7.3} {:7.3} {:7.3}         | {:5.2} {:5.2} {:6.2} | {:5.1} {:5.1}     | {:5.1} {:5.1}      | {:5.1} {:5.1}",
            q(&self.tremble_standing_mm, 0.5),
            q(&self.tremble_standing_mm, 0.99),
            q(&self.tremble_standing_mm, 1.0),
            q(&self.tremble_moving_mm, 0.5),
            q(&self.tremble_moving_mm, 0.99),
            q(&self.tremble_moving_mm, 1.0),
            q(&self.stretch_percent, 0.99),
            q(&self.stretch_percent, 1.0),
            q(&self.in_leg_mm, 0.99),
            q(&self.in_leg_mm, 1.0),
            q(&self.away_mm, 0.5),
            q(&self.away_mm, 0.99),
        )
    }

    pub fn of(recording: &Recording, positions: &[Vec<Vec3>]) -> Self {
        let drape = Drape::new(&recording.cloth);
        let hanging: Vec<usize> = (0..recording.cloth.vertices.len()).filter(|v| !drape.is_sewn(*v)).collect();
        let held: Vec<_> = recording.ticks.iter().map(|tick| drape.held(tick, Vec3::ZERO)).collect();
        let mut faults = Self {
            tremble_standing_mm: Vec::new(),
            tremble_moving_mm: Vec::new(),
            stretch_percent: Vec::new(),
            in_leg_mm: Vec::new(),
            away_mm: Vec::new(),
        };
        for tick in 2..positions.len() {
            let off = |tick: usize, vertex: usize| positions[tick][vertex] - held[tick].places[vertex];
            for vertex in &hanging {
                let away = off(tick, *vertex);
                let bent = away - off(tick - 1, *vertex) * 2.0 + off(tick - 2, *vertex);
                let tremble = 1000.0 * bent.length();
                if tick >= STANDING_FROM {
                    faults.tremble_standing_mm.push(tremble);
                } else {
                    faults.tremble_moving_mm.push(tremble);
                }
                faults.away_mm.push(1000.0 * away.length());
                let deepest = held[tick]
                    .capsules
                    .iter()
                    .filter_map(|capsule| capsule.way_out(positions[tick][*vertex], 0.0))
                    .fold(0.0, |deepest: f32, out| deepest.max(out.length()));
                faults.in_leg_mm.push(1000.0 * deepest);
            }
            for edge in drape.edges.iter().filter(|edge| !edge.ends.iter().all(|end| drape.is_sewn(*end))) {
                let length = positions[tick][edge.ends[0]].distance(positions[tick][edge.ends[1]]);
                faults.stretch_percent.push(100.0 * (length / edge.length - 1.0).max(0.0));
            }
        }
        faults
    }
}

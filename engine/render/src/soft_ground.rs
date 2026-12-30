//! Snow, mud and plants that give way to feet and bodies.

use std::sync::Arc;

use plana_core::math::{FloatExt, Vec2, Vec3, WorldPosition};

use crate::gpu_types::{GpuPlantLean, GpuSceneGlobals, PLANT_LEAN_CELL_M, PLANT_LEAN_CELLS};
use crate::scene::Placement;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum MarkShape {
    LeftFoot,
    RightFoot,
    #[default]
    Round,
}

/// A place where the ground was pressed down.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct GroundMark {
    /// On the firm ground.
    pub center: WorldPosition,
    /// Along x and z, from the center to the end ahead.
    pub half_along_m: Vec2,
    pub half_width_m: f32,
    pub snow_depth_m: f32,
    pub mud_depth_m: f32,
    /// `WeatherSettings::fallen_snow_m` when it was made.
    pub fallen_snow_m: f32,
    pub shape: MarkShape,
}

#[derive(Clone, Debug, Default, PartialEq)]
pub struct GroundMarks {
    /// Oldest first.
    pub marks: Vec<GroundMark>,
    /// With those that are gone already.
    pub made_count: u64,
}

/// The way of something through plants.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct PlantPush {
    pub from: WorldPosition,
    pub to: WorldPosition,
    pub velocity_mps: Vec3,
    pub half_width_m: f32,
    pub height_m: f32,
    /// Since it was at `to`.
    pub age_sec: f32,
}

/// The heights of the ground around the camera, on which snow lies. Every one of them is on the lines of a grid of the
/// world, `SNOW_SAMPLE_CELL_M` apart.
#[derive(Clone, Debug, PartialEq)]
pub struct SnowGround {
    /// Of the first sample; the heights count from it.
    pub corner: WorldPosition,
    pub samples_per_side: u32,
    /// Row by row along +X, then +Z: the height, and how well snow lies there from 0 to 1. Below 0 there is no ground.
    pub samples: Arc<Vec<[f32; 2]>>,
    pub lowest_m: f32,
    pub highest_m: f32,
}

pub const SNOW_SAMPLE_CELL_M: f32 = 0.25;

impl SnowGround {
    pub fn placement(&self) -> Placement {
        Placement {
            position: self.corner,
            ..Placement::default()
        }
    }
}

/// How far plants lean in each cell around the camera.
pub struct PlantLeans {
    /// Relative to the camera.
    corner: Vec2,
    pub cells: Vec<GpuPlantLean>,
}

/// The place on the way that is nearest to a point.
fn nearest_on_way(from: Vec2, to: Vec2, point: Vec2) -> Vec2 {
    let way = to - from;
    let along = (point - from).dot(way) / way.length_squared().max(1.0e-6);
    from + way * along.clamp(0.0, 1.0)
}

/// What one push does to a plant now: how strongly it still holds it, and where it leans.
fn lean_of(push: &PlantPush, age_sec: f32, from_way: Vec2) -> (f32, Vec2) {
    const MARGIN_M: f32 = 0.35;
    const FADES_PER_SEC: f32 = 1.6;
    const SWAYS_PER_SEC: f32 = 1.1;
    const DRAG_PER_MPS: f32 = 0.45;
    /// Lower bodies push only the foot of a plant.
    const FULL_HEIGHT_M: f32 = 0.8;
    let distance_m = from_way.length();
    let touch = 1.0 - distance_m.smoothstep(push.half_width_m, push.half_width_m + MARGIN_M);
    let hold = touch * (-FADES_PER_SEC * age_sec).exp();
    if hold <= 0.0 {
        return (0.0, Vec2::ZERO);
    }
    let velocity = Vec2::new(push.velocity_mps.x, push.velocity_mps.z);
    // Straight below the middle of a body nothing is pushed sideways.
    let outward = from_way / distance_m.max(0.5 * push.half_width_m).max(0.05);
    let toward = outward + velocity * DRAG_PER_MPS;
    let toward = toward / toward.length().max(1.0);
    let sway = (std::f32::consts::TAU * SWAYS_PER_SEC * age_sec).cos();
    let share = (push.height_m / FULL_HEIGHT_M).min(1.0);
    (hold, toward * (hold * sway * share))
}

impl PlantLeans {
    /// None when no plant was touched lately. `delta_sec`: since the last picture.
    pub fn new(pushes: &[PlantPush], delta_sec: f32, camera: WorldPosition) -> Option<Self> {
        if pushes.is_empty() {
            return None;
        }
        const CELL_M: f64 = PLANT_LEAN_CELL_M as f64;
        let half_cells = f64::from(PLANT_LEAN_CELLS / 2);
        // Fixed to the world, so that a plant finds the same cells while the camera moves.
        let snap = |value: f64| ((value / CELL_M).floor() - half_cells) * CELL_M - value;
        let corner = Vec2::new(snap(camera.x) as f32, snap(camera.z) as f32);
        let side = PLANT_LEAN_CELLS as usize;
        let mut cells = vec![GpuPlantLean::default(); side * side];
        let mut holds = vec![[0.0_f32; 2]; side * side];
        let level = |place: WorldPosition| {
            let place = place.offset_from(camera).as_vec3();
            Vec2::new(place.x, place.z)
        };
        for push in pushes {
            let (from, to) = (level(push.from), level(push.to));
            let reach = Vec2::splat(push.half_width_m + 0.4);
            let cell_of = |place: Vec2| {
                let cell = (place - corner) / PLANT_LEAN_CELL_M;
                let last = side as f32 - 1.0;
                [cell.x, cell.y].map(|cell| cell.clamp(0.0, last) as usize)
            };
            let [west, north] = cell_of(from.min(to) - reach);
            let [east, south] = cell_of(from.max(to) + reach);
            for z in north..=south {
                for x in west..=east {
                    let middle = Vec2::new(x as f32 + 0.5, z as f32 + 0.5);
                    let place = corner + middle * PLANT_LEAN_CELL_M;
                    let from_way = place - nearest_on_way(from, to, place);
                    let index = z * side + x;
                    let [now, before] = &mut holds[index];
                    let cell = &mut cells[index];
                    let (hold, lean) = lean_of(push, push.age_sec.max(0.0), from_way);
                    if hold > *now {
                        (*now, cell.now) = (hold, lean.to_array());
                    }
                    let (hold, lean) = lean_of(push, (push.age_sec - delta_sec).max(0.0), from_way);
                    if hold > *before {
                        (*before, cell.before) = (hold, lean.to_array());
                    }
                }
            }
        }
        Some(Self { corner, cells })
    }

    pub fn fill(&self, globals: &mut GpuSceneGlobals) {
        globals.has_plant_lean = 1;
        globals.plant_lean_corner = self.corner.to_array();
    }
}

/// Snow and mud on somebody's feet and legs, each from 0 to 1.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Coating {
    pub snow: f32,
    pub mud: f32,
    /// How far up from the object's place they reach.
    pub height_m: f32,
}

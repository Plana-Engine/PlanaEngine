//! Shallow water on a grid, run at cook time until a river settles. The scheme is the second-order finite volume one
//! of Buttinger-Kreuzhuber et al. 2019 (doi.org/10.1016/j.advwatres.2019.03.010) with the bed treatment of Chen and
//! Noelle 2017: water at rest stays at rest, depth never goes negative, and steep ground and dry banks need no special
//! case. Water leaves the simulation where the ground ends.

use crate::terrain_grid::WaterTerrain;
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::math::{Vec2, clamp, max, min};
use rayon::prelude::*;

const GRAVITY_MPS2: f32 = 9.81;
const DRY_DEPTH_M: f32 = 1e-4;
const COURANT_NUMBER: f32 = 0.25; // the largest that keeps depth from going negative on a 2D grid
const MAX_STEP_SEC: f32 = 0.05;
const MINMOD_SHARPNESS: f32 = 1.3;
const REACH_PER_STAGE: usize = 2; // a stage changes a cell by what is within two cells of it
const REACH_PER_STEP: usize = 2 * REACH_PER_STAGE;
const MIN_ROWS_PER_STRIP: u32 = 8;

const FIRST_AVERAGE_SEC: f64 = 10.0;
const SETTLED_FLOW_CHANGE: f64 = 0.02;
const SETTLED_INFLOW_IMBALANCE: f64 = 0.01;

#[derive(Clone, Copy, Debug, Default)]
pub struct WaterSource {
    pub position_xz_m: Vec2,
    pub radius_m: f32,
    pub flow_cubic_m_per_sec: f32,
}

#[derive(Clone, Copy, Debug, Default)]
pub struct WaterAverageCell {
    pub depth_m: f32,
    /// Depth times velocity.
    pub discharge_xz_square_m_per_sec: Vec2,
}

#[derive(Clone, Copy, Default)]
struct State {
    depth: f32,
    discharge_x: f32,
    discharge_z: f32,
}

#[derive(Clone, Copy, Default)]
struct Flow {
    depth: f32,
    velocity_x: f32,
    velocity_z: f32,
}

#[derive(Clone, Copy, Default)]
struct Sum {
    depth: f64,
    discharge_x: f64,
    discharge_z: f64,
}

#[derive(Clone, Copy, Default)]
struct FaceFlux {
    mass: f32,
    /// Out of the cell on the lower side, with the push of the bed between the cells.
    momentum_before: f32,
    /// Into the cell on the higher side.
    momentum_after: f32,
    momentum_along: f32,
}

#[derive(Clone, Copy, Default)]
struct Columns {
    begin: usize,
    end: usize,
}

impl Columns {
    fn join(self, other: Self) -> Self {
        if self.begin == self.end {
            return other;
        }
        if other.begin == other.end {
            return self;
        }
        Self {
            begin: self.begin.min(other.begin),
            end: self.end.max(other.end),
        }
    }
}

#[derive(Clone, Copy, Default)]
struct CellColumn {
    ground: f32,
    depth: f32,
    /// Through the faces being measured.
    velocity_across: f32,
    velocity_along: f32,
    has_ground: bool,
}

impl CellColumn {
    fn surface(&self) -> f32 {
        self.ground + self.depth
    }
}

#[derive(Clone, Copy, Default)]
struct FaceSide {
    surface: f32,
    depth: f32,
    velocity_across: f32,
    velocity_along: f32,
}

#[derive(Clone, Copy, Default)]
struct CellSides {
    center: CellColumn,
    low: FaceSide,
    high: FaceSide,
}

fn limited_slope(before: f32, center: f32, after: f32) -> f32 {
    let backward = MINMOD_SHARPNESS * (center - before);
    let forward = MINMOD_SHARPNESS * (after - center);
    let central = 0.5 * (after - before);
    let smaller_side = min(backward.abs(), forward.abs());
    let smallest = min(smaller_side, central.abs());
    if backward * forward > 0.0 {
        smallest.copysign(central)
    } else {
        0.0
    }
}

fn flat_sides(center: CellColumn) -> CellSides {
    let flat = FaceSide {
        surface: center.surface(),
        depth: center.depth,
        velocity_across: center.velocity_across,
        velocity_along: center.velocity_along,
    };
    CellSides {
        center,
        low: flat,
        high: flat,
    }
}

fn measure_sides(before: &CellColumn, center: CellColumn, after: &CellColumn) -> CellSides {
    let mut sides = flat_sides(center);
    if before.depth <= DRY_DEPTH_M || center.depth <= DRY_DEPTH_M || after.depth <= DRY_DEPTH_M {
        return sides;
    }
    let surface = center.surface();
    let half_depth = 0.5 * limited_slope(before.depth, center.depth, after.depth);
    let mut half_surface = 0.5 * limited_slope(before.surface(), surface, after.surface());
    sides.low.depth = center.depth - half_depth;
    sides.high.depth = center.depth + half_depth;

    let low_bed = surface - half_surface - sides.low.depth;
    let high_bed = surface + half_surface - sides.high.depth;
    let half_bed = 0.5 * limited_slope(before.ground, center.ground, after.ground);
    if (low_bed > before.surface() || high_bed > after.surface())
        && half_surface.abs() > half_bed.abs()
    {
        half_surface = half_depth + half_bed;
    }
    sides.low.surface = surface - half_surface;
    sides.high.surface = surface + half_surface;

    // Weighted by the depth on the other side, so that the two sides together keep the cell's discharge.
    let low_weight = sides.high.depth / center.depth;
    let high_weight = sides.low.depth / center.depth;
    let half_across = 0.5
        * limited_slope(
            before.velocity_across,
            center.velocity_across,
            after.velocity_across,
        );
    let half_along = 0.5
        * limited_slope(
            before.velocity_along,
            center.velocity_along,
            after.velocity_along,
        );
    sides.low.velocity_across = center.velocity_across - low_weight * half_across;
    sides.high.velocity_across = center.velocity_across + high_weight * half_across;
    sides.low.velocity_along = center.velocity_along - low_weight * half_along;
    sides.high.velocity_along = center.velocity_along + high_weight * half_along;
    sides
}

/// Ground ends beyond this cell: water runs over the edge onto a dry floor at the same height.
fn dry_floor_beside(edge: &CellSides) -> CellSides {
    let ground = edge.center.ground;
    let dry = FaceSide {
        surface: ground,
        ..FaceSide::default()
    };
    CellSides {
        center: CellColumn {
            ground,
            ..CellColumn::default()
        },
        low: dry,
        high: dry,
    }
}

fn face_flux(before: &CellSides, after: &CellSides) -> FaceFlux {
    if before.center.depth <= 0.0 && after.center.depth <= 0.0 {
        return FaceFlux::default();
    }
    if !before.center.has_ground {
        return flux_over_ground(&dry_floor_beside(after), after);
    }
    if !after.center.has_ground {
        return flux_over_ground(before, &dry_floor_beside(before));
    }
    flux_over_ground(before, after)
}

fn flux_over_ground(before_cell: &CellSides, after_cell: &CellSides) -> FaceFlux {
    let (before, after) = (&before_cell.high, &after_cell.low);
    let lower_surface = min(before.surface, after.surface);
    let bed = min(
        max(before.surface - before.depth, after.surface - after.depth),
        lower_surface,
    );
    let depth_before = clamp(before.surface - bed, 0.0, before.depth);
    let depth_after = clamp(after.surface - bed, 0.0, after.depth);
    let wave_before = (GRAVITY_MPS2 * depth_before).sqrt();
    let wave_after = (GRAVITY_MPS2 * depth_after).sqrt();
    let fastest = max(
        max(
            before.velocity_across + wave_before,
            after.velocity_across + wave_after,
        ),
        0.0,
    );
    let slowest = min(
        min(
            before.velocity_across - wave_before,
            after.velocity_across - wave_after,
        ),
        0.0,
    );
    let spread = fastest - slowest;

    let mut mass = 0.0;
    let mut momentum = 0.0;
    if spread > 0.0 {
        let discharge_before = depth_before * before.velocity_across;
        let discharge_after = depth_after * after.velocity_across;
        let momentum_before = discharge_before * before.velocity_across
            + 0.5 * GRAVITY_MPS2 * depth_before * depth_before;
        let momentum_after = discharge_after * after.velocity_across
            + 0.5 * GRAVITY_MPS2 * depth_after * depth_after;
        let mixing = fastest * slowest;
        mass = (fastest * discharge_before - slowest * discharge_after
            + mixing * (depth_after - depth_before))
            / spread;
        momentum = (fastest * momentum_before - slowest * momentum_after
            + mixing * (discharge_after - discharge_before))
            / spread;
    }
    let bed_push = |cell: &CellColumn, depth_at_face: f32| {
        0.5 * GRAVITY_MPS2 * (cell.depth + depth_at_face) * (bed - cell.ground)
    };
    FaceFlux {
        mass,
        momentum_before: momentum + bed_push(&before_cell.center, depth_before),
        momentum_after: momentum + bed_push(&after_cell.center, depth_after),
        // Carried by the water that crosses, not mixed by the waves: mixing would blur the edge of an eddy.
        momentum_along: mass
            * if mass >= 0.0 {
                before.velocity_along
            } else {
                after.velocity_along
            },
    }
}

/// What the strips only read during a step.
struct Grid {
    cell_count_x: u32,
    cell_count_z: u32,
    /// The grid has a border one cell wide without ground.
    stride: usize,
    cell_size_m: f32,
    manning_roughness: f32,
    ground: Vec<f32>,
    has_ground: Vec<bool>,
    source_depth_per_sec: Vec<f32>,
    current: Vec<State>,
    /// Of each row, what water can have touched by the end of the next step; only grows.
    reached: Vec<Columns>,
}

/// The fields of a strip that measuring the fluxes writes, counted from `first_index`.
struct Fluxes {
    first_index: usize,
    flows: Vec<Flow>,
    /// Of the face on the lower X side of each cell.
    x: Vec<FaceFlux>,
    z: Vec<FaceFlux>,
}

/// A band of rows one job advances. Its fields cover a few rows more on both sides.
struct Strip {
    begin_row: usize,
    end_row: usize,
    predicted: Vec<State>,
    corrected: Vec<State>,
    fluxes: Fluxes,
    fastest_wave: f32,
}

impl Grid {
    fn column<const ACROSS_X: bool>(&self, fluxes: &Fluxes, index: usize) -> CellColumn {
        let cell = fluxes.flows[index - fluxes.first_index];
        let (velocity_across, velocity_along) = if ACROSS_X {
            (cell.velocity_x, cell.velocity_z)
        } else {
            (cell.velocity_z, cell.velocity_x)
        };
        CellColumn {
            ground: self.ground[index],
            depth: cell.depth,
            velocity_across,
            velocity_along,
            has_ground: self.has_ground[index],
        }
    }

    /// Requires a cell inside the border.
    fn sides<const ACROSS_X: bool>(&self, fluxes: &Fluxes, index: usize) -> CellSides {
        let next = if ACROSS_X { 1 } else { self.stride };
        let center = self.column::<ACROSS_X>(fluxes, index);
        if center.depth <= DRY_DEPTH_M {
            return flat_sides(center);
        }
        let before = self.column::<ACROSS_X>(fluxes, index - next);
        let after = self.column::<ACROSS_X>(fluxes, index + next);
        measure_sides(&before, center, &after)
    }

    fn measure_fluxes(
        &self,
        from: &[State],
        begin_row: usize,
        end_row: usize,
        fluxes: &mut Fluxes,
    ) {
        let first_index = fluxes.first_index;
        let last_flow_row = (end_row + REACH_PER_STAGE).min(self.cell_count_z as usize + 2);
        for row in begin_row.saturating_sub(REACH_PER_STAGE)..last_flow_row {
            let row_start = row * self.stride - first_index;
            let span = row_start + self.reached[row].begin..row_start + self.reached[row].end;
            for (flow, cell) in fluxes.flows[span.clone()].iter_mut().zip(&from[span]) {
                let per_depth = if cell.depth > DRY_DEPTH_M {
                    1.0 / cell.depth
                } else {
                    0.0
                };
                *flow = Flow {
                    depth: cell.depth,
                    velocity_x: cell.discharge_x * per_depth,
                    velocity_z: cell.discharge_z * per_depth,
                };
            }
        }

        // Nothing flows through the faces around the reached cells, so only the faces before each of them are measured.
        let mut before = vec![CellSides::default(); self.stride];
        let mut after = vec![CellSides::default(); self.stride];
        let measure_row = |fluxes: &Fluxes, row: usize, span: Columns, out: &mut [CellSides]| {
            let inside_grid = row > 0 && row <= self.cell_count_z as usize;
            for (x, sides) in out.iter_mut().enumerate().take(span.end).skip(span.begin) {
                *sides = if inside_grid {
                    self.sides::<false>(fluxes, row * self.stride + x)
                } else {
                    CellSides::default()
                };
            }
        };
        measure_row(fluxes, begin_row - 1, self.reached[begin_row], &mut before);
        for row in begin_row..=end_row {
            let span = self.reached[row];
            let measured = if row < end_row {
                span.join(self.reached[row + 1])
            } else {
                span
            };
            measure_row(fluxes, row, measured, &mut after);
            for x in span.begin..span.end {
                fluxes.z[row * self.stride + x - first_index] = face_flux(&before[x], &after[x]);
            }
            std::mem::swap(&mut before, &mut after);
        }
        for row in begin_row..end_row {
            let span = self.reached[row];
            let mut left = CellSides::default();
            for x in span.begin..span.end {
                let right = self.sides::<true>(fluxes, row * self.stride + x);
                fluxes.x[row * self.stride + x - first_index] = face_flux(&left, &right);
                left = right;
            }
            fluxes.x[row * self.stride + span.end - first_index] =
                face_flux(&left, &CellSides::default());
        }
    }

    fn add_stage(
        &self,
        from: &[State],
        step_sec: f32,
        begin_row: usize,
        end_row: usize,
        fluxes: &mut Fluxes,
        to: &mut [State],
    ) {
        self.measure_fluxes(from, begin_row, end_row, fluxes);
        let step_per_cell = step_sec / self.cell_size_m;
        for row in begin_row..end_row {
            let span = self.reached[row];
            for index in row * self.stride + span.begin..row * self.stride + span.end {
                if !self.has_ground[index] {
                    continue;
                }
                let local = index - fluxes.first_index;
                let old = from[local];
                let (low_x, high_x) = (&fluxes.x[local], &fluxes.x[local + 1]);
                let (low_z, high_z) = (&fluxes.z[local], &fluxes.z[local + self.stride]);
                let push_x = low_x.momentum_after - high_x.momentum_before + low_z.momentum_along
                    - high_z.momentum_along;
                let push_z = low_z.momentum_after - high_z.momentum_before + low_x.momentum_along
                    - high_x.momentum_along;
                let inflow = low_x.mass - high_x.mass + low_z.mass - high_z.mass;
                let depth = max(
                    old.depth
                        + step_per_cell * inflow
                        + step_sec * self.source_depth_per_sec[index],
                    0.0,
                );
                let mut new = State {
                    depth,
                    ..State::default()
                };
                if new.depth > DRY_DEPTH_M {
                    let mut friction = 0.0;
                    if old.depth > DRY_DEPTH_M {
                        let moving = &fluxes.flows[local];
                        let speed = (moving.velocity_x * moving.velocity_x
                            + moving.velocity_z * moving.velocity_z)
                            .sqrt();
                        friction =
                            GRAVITY_MPS2 * self.manning_roughness * self.manning_roughness * speed
                                / (old.depth * old.depth.cbrt());
                    }
                    let kept = 1.0 / (1.0 + step_sec * friction);
                    new.discharge_x = kept * (old.discharge_x + step_per_cell * push_x);
                    new.discharge_z = kept * (old.discharge_z + step_per_cell * push_z);
                }
                to[local] = new;
            }
        }
    }

    /// `next` and `sums` hold the rows of the strip.
    fn advance_strip(
        &self,
        step_sec: f32,
        average_weight: f64,
        rows: &mut Strip,
        next: &mut [State],
        sums: &mut [Sum],
    ) {
        // The rows around the strip that the second stage reads are computed here too, so that strips never wait for
        // each other within a step.
        let predicted_begin = if rows.begin_row > REACH_PER_STAGE {
            rows.begin_row - REACH_PER_STAGE
        } else {
            1
        };
        let predicted_end = (rows.end_row + REACH_PER_STAGE).min(self.cell_count_z as usize + 1);
        let first_index = rows.fluxes.first_index;
        let from = &self.current[first_index..first_index + rows.fluxes.flows.len()];
        self.add_stage(
            from,
            step_sec,
            predicted_begin,
            predicted_end,
            &mut rows.fluxes,
            &mut rows.predicted,
        );
        let (begin, end) = (rows.begin_row, rows.end_row);
        self.add_stage(
            &rows.predicted,
            step_sec,
            begin,
            end,
            &mut rows.fluxes,
            &mut rows.corrected,
        );

        let mut fastest = 0.0;
        for row in begin..end {
            let span = self.reached[row];
            for index in row * self.stride + span.begin..row * self.stride + span.end {
                let old = &self.current[index];
                let corrected = &rows.corrected[index - first_index];
                let mut new = State {
                    depth: f32::midpoint(old.depth, corrected.depth),
                    ..State::default()
                };
                let own = index - begin * self.stride;
                if new.depth > DRY_DEPTH_M {
                    new.discharge_x = f32::midpoint(old.discharge_x, corrected.discharge_x);
                    new.discharge_z = f32::midpoint(old.discharge_z, corrected.discharge_z);
                    let total = &mut sums[own];
                    total.depth += average_weight * f64::from(new.depth);
                    total.discharge_x += average_weight * f64::from(new.discharge_x);
                    total.discharge_z += average_weight * f64::from(new.discharge_z);
                    let discharge = max(new.discharge_x.abs(), new.discharge_z.abs());
                    fastest = max(
                        fastest,
                        discharge / new.depth + (GRAVITY_MPS2 * new.depth).sqrt(),
                    );
                }
                next[own] = new;
            }
        }
        rows.fastest_wave = fastest;
    }

    fn widen_reach(&mut self, wet_index: usize) {
        let wet_row = wet_index / self.stride;
        let wet_column = wet_index % self.stride;
        let last_row = (wet_row + REACH_PER_STEP).min(self.cell_count_z as usize + 1);
        let columns = Columns {
            begin: if wet_column > REACH_PER_STEP {
                wet_column - REACH_PER_STEP
            } else {
                1
            },
            end: (wet_column + REACH_PER_STEP).min(self.cell_count_x as usize) + 1,
        };
        for reached in &mut self.reached[wet_row.saturating_sub(REACH_PER_STEP)..=last_row] {
            *reached = reached.join(columns);
        }
    }

    fn index_of(&self, x: usize, z: usize) -> usize {
        (z + 1) * self.stride + x + 1
    }

    fn make_strips(&self) -> Vec<Strip> {
        let cores = std::thread::available_parallelism().map_or(1, |count| count.get() as u32);
        let rows = self.cell_count_z as usize;
        let strip_count = (self.cell_count_z / MIN_ROWS_PER_STRIP).clamp(1, 4 * cores) as usize;
        (0..strip_count)
            .map(|index| {
                let begin_row = 1 + rows * index / strip_count;
                let end_row = 1 + rows * (index + 1) / strip_count;
                let first_row = begin_row.saturating_sub(REACH_PER_STEP);
                let last_row = (end_row + REACH_PER_STEP).min(rows + 2);
                let size = (last_row - first_row) * self.stride;
                Strip {
                    begin_row,
                    end_row,
                    predicted: vec![State::default(); size],
                    corrected: vec![State::default(); size],
                    fluxes: Fluxes {
                        first_index: first_row * self.stride,
                        flows: vec![Flow::default(); size],
                        x: vec![FaceFlux::default(); size],
                        z: vec![FaceFlux::default(); size],
                    },
                    fastest_wave: 0.0,
                }
            })
            .collect()
    }
}

/// Cuts off the rows of each strip.
fn rows_of_strips<'a, T>(strips: &[Strip], stride: usize, cells: &'a mut [T]) -> Vec<&'a mut [T]> {
    let (_, mut rest) = cells.split_at_mut(stride);
    let mut parts = Vec::with_capacity(strips.len());
    for strip in strips {
        let (own, after) = rest.split_at_mut((strip.end_row - strip.begin_row) * stride);
        parts.push(own);
        rest = after;
    }
    parts
}

pub struct WaterFlowSimulation {
    grid: Grid,
    min_xz_m: Vec2,
    height_offset_m: f32,
    next: Vec<State>,
    sums: Vec<Sum>,
    strips: Vec<Strip>,
    /// A step of 0 only measures how long the next one may be.
    next_step_sec: f32,
}

impl WaterFlowSimulation {
    fn over(terrain: &WaterTerrain, manning_roughness: f32) -> Self {
        // Heights count from the lowest ground, where f32 is finest.
        let height_offset_m = terrain
            .ground_heights_m
            .iter()
            .flatten()
            .copied()
            .fold(f32::MAX, min);
        let stride = terrain.cell_count_x as usize + 2;
        let row_count = terrain.cell_count_z as usize + 2;
        let cell_count = stride * row_count;
        let mut grid = Grid {
            cell_count_x: terrain.cell_count_x,
            cell_count_z: terrain.cell_count_z,
            stride,
            cell_size_m: terrain.cell_size_m,
            manning_roughness,
            ground: vec![0.0; cell_count],
            has_ground: vec![false; cell_count],
            source_depth_per_sec: vec![0.0; cell_count],
            current: vec![State::default(); cell_count],
            reached: vec![Columns::default(); row_count],
        };
        for (cell, height) in terrain.ground_heights_m.iter().enumerate() {
            let count_x = terrain.cell_count_x as usize;
            let index = grid.index_of(cell % count_x, cell / count_x);
            grid.has_ground[index] = height.is_some();
            grid.ground[index] = height.unwrap_or(height_offset_m) - height_offset_m;
        }
        Self {
            strips: grid.make_strips(),
            grid,
            min_xz_m: terrain.min_xz_m,
            height_offset_m,
            next: vec![State::default(); cell_count],
            sums: vec![Sum::default(); cell_count],
            next_step_sec: 0.0,
        }
    }

    /// Fails when a source has no ground under it.
    pub fn new(
        terrain: &WaterTerrain,
        sources: &[WaterSource],
        manning_roughness: f32,
    ) -> Result<Self> {
        let mut simulation = Self::over(terrain, manning_roughness);
        for source in sources {
            let mut cells = Vec::new();
            for z in 0..terrain.cell_count_z as usize {
                for x in 0..terrain.cell_count_x as usize {
                    let index = simulation.grid.index_of(x, z);
                    let from_center = source.position_xz_m - simulation.center_xz_m(x, z);
                    if simulation.grid.has_ground[index] && from_center.length() <= source.radius_m
                    {
                        cells.push(index);
                    }
                }
            }
            if cells.is_empty() {
                let Vec2 { x, y } = source.position_xz_m;
                bail!(
                    "the water source at [{x}, {y}] covers no ground; move it or make its radius at least a cell"
                );
            }
            let area_m2 = cells.len() as f32 * terrain.cell_size_m * terrain.cell_size_m;
            for index in cells {
                simulation.grid.source_depth_per_sec[index] +=
                    source.flow_cubic_m_per_sec / area_m2;
                simulation.grid.widen_reach(index);
            }
        }
        Ok(simulation)
    }

    fn center_xz_m(&self, x: usize, z: usize) -> Vec2 {
        self.min_xz_m + (Vec2::new(x as f32, z as f32) + Vec2::splat(0.5)) * self.grid.cell_size_m
    }

    pub fn fill_to(&mut self, surface_height_m: f32) {
        for index in 0..self.grid.current.len() {
            if self.grid.has_ground[index] {
                let depth = max(
                    surface_height_m - self.height_offset_m - self.grid.ground[index],
                    0.0,
                );
                self.grid.current[index] = State {
                    depth,
                    ..State::default()
                };
                self.grid.widen_reach(index);
            }
        }
        self.next_step_sec = 0.0;
    }

    /// Starts from the flow another grid over the same ground arrived at.
    pub fn start_from(&mut self, other_terrain: &WaterTerrain, other_cells: &[WaterAverageCell]) {
        let other_last = Vec2::new(
            (other_terrain.cell_count_x - 1) as f32,
            (other_terrain.cell_count_z - 1) as f32,
        );
        for z in 0..self.grid.cell_count_z as usize {
            for x in 0..self.grid.cell_count_x as usize {
                let cell =
                    (self.center_xz_m(x, z) - other_terrain.min_xz_m) / other_terrain.cell_size_m;
                let cell = Vec2::new(cell.x.floor(), cell.y.floor())
                    .max(Vec2::ZERO)
                    .min(other_last);
                let other = cell.y as usize * other_terrain.cell_count_x as usize + cell.x as usize;
                let index = self.grid.index_of(x, z);
                let water = &other_cells[other];
                self.grid.current[index] = State::default();
                if !self.grid.has_ground[index] || water.depth_m <= DRY_DEPTH_M {
                    continue;
                }
                let surface_height_m =
                    other_terrain.ground_heights_m[other].unwrap_or(0.0) + water.depth_m;
                let depth = max(
                    surface_height_m - self.height_offset_m - self.grid.ground[index],
                    0.0,
                );
                let discharge = water.discharge_xz_square_m_per_sec * (depth / water.depth_m);
                self.grid.current[index] = State {
                    depth,
                    discharge_x: discharge.x,
                    discharge_z: discharge.y,
                };
                self.grid.widen_reach(index);
            }
        }
        self.next_step_sec = 0.0;
    }

    pub fn measure_volume_cubic_m(&self) -> f64 {
        let depth_sum: f64 = self
            .grid
            .current
            .iter()
            .fold(0.0, |sum, cell| sum + f64::from(cell.depth));
        depth_sum * f64::from(self.grid.cell_size_m) * f64::from(self.grid.cell_size_m)
    }

    /// Returns the fastest wave, in m/s.
    fn step_once(&mut self, step_sec: f32, average_weight: f64) -> f32 {
        let grid = &self.grid;
        let next = rows_of_strips(&self.strips, grid.stride, &mut self.next);
        let sums = rows_of_strips(&self.strips, grid.stride, &mut self.sums);
        self.strips
            .par_iter_mut()
            .zip(next)
            .zip(sums)
            .for_each(|((strip, next), sums)| {
                grid.advance_strip(step_sec, average_weight, strip, next, sums);
            });
        std::mem::swap(&mut self.grid.current, &mut self.next);
        for row in 1..=self.grid.cell_count_z as usize {
            let span = self.grid.reached[row];
            let row_start = row * self.grid.stride;
            let cells = &self.grid.current[row_start + span.begin..row_start + span.end];
            let is_wet = |cell: &State| cell.depth != 0.0;
            if let (Some(first), Some(last)) = (
                cells.iter().position(is_wet),
                cells.iter().rposition(is_wet),
            ) {
                self.grid.widen_reach(row_start + span.begin + first);
                self.grid.widen_reach(row_start + span.begin + last);
            }
        }
        self.strips
            .iter()
            .map(|strip| strip.fastest_wave)
            .reduce(max)
            .unwrap_or(0.0)
    }

    /// The average over the advanced time.
    pub fn advance(&mut self, duration_sec: f64) -> Vec<WaterAverageCell> {
        self.sums.fill(Sum::default());
        let mut elapsed_sec = 0.0;
        while elapsed_sec < duration_sec {
            let step_sec = min(f64::from(self.next_step_sec), duration_sec - elapsed_sec);
            let fastest = self.step_once(step_sec as f32, step_sec / duration_sec);
            self.next_step_sec = if fastest > 0.0 {
                min(
                    MAX_STEP_SEC,
                    COURANT_NUMBER * self.grid.cell_size_m / fastest,
                )
            } else {
                MAX_STEP_SEC
            };
            elapsed_sec += step_sec;
        }
        let (count_x, count_z) = (
            self.grid.cell_count_x as usize,
            self.grid.cell_count_z as usize,
        );
        (0..count_x * count_z)
            .map(|cell| {
                let sum = &self.sums[self.grid.index_of(cell % count_x, cell / count_x)];
                WaterAverageCell {
                    depth_m: sum.depth as f32,
                    discharge_xz_square_m_per_sec: Vec2::new(
                        sum.discharge_x as f32,
                        sum.discharge_z as f32,
                    ),
                }
            })
            .collect()
    }
}

#[derive(Clone, Debug, Default)]
pub struct SettledWaterFlow {
    pub cells: Vec<WaterAverageCell>,
    pub simulated_sec: f64,
    /// Between the last two averages, as a part of the flow.
    pub flow_change: f64,
    /// The part of the inflow that did not leave.
    pub inflow_imbalance: f64,
}

/// Eddies behind rocks may never stop, so the flow counts as settled when its average over twice the time stays the
/// same and as much water leaves as comes in.
pub fn settle_water_flow(
    simulation: &mut WaterFlowSimulation,
    inflow_cubic_m_per_sec: f64,
    max_duration_sec: f64,
) -> Result<SettledWaterFlow> {
    let mut window_sec = FIRST_AVERAGE_SEC;
    let mut flow = SettledWaterFlow {
        cells: simulation.advance(window_sec),
        simulated_sec: window_sec,
        ..SettledWaterFlow::default()
    };
    while flow.simulated_sec < max_duration_sec {
        window_sec *= 2.0;
        let volume_before = simulation.measure_volume_cubic_m();
        let next = simulation.advance(window_sec);
        flow.simulated_sec += window_sec;
        flow.inflow_imbalance = (simulation.measure_volume_cubic_m() - volume_before).abs()
            / (inflow_cubic_m_per_sec * window_sec);
        let mut change = 0.0;
        let mut total = 0.0;
        for (new, old) in next.iter().zip(&flow.cells) {
            let new = new.discharge_xz_square_m_per_sec;
            change += f64::from((old.discharge_xz_square_m_per_sec - new).length());
            total += f64::from(new.length());
        }
        flow.flow_change = if total > 0.0 { change / total } else { 0.0 };
        flow.cells = next;
        if !change.is_finite() || !flow.inflow_imbalance.is_finite() {
            return Err(Error::new(
                ErrorCode::Internal,
                "the water simulation broke down (values are not finite)",
            ));
        }
        if flow.flow_change <= SETTLED_FLOW_CHANGE
            && flow.inflow_imbalance <= SETTLED_INFLOW_IMBALANCE
        {
            return Ok(flow);
        }
    }
    bail!(
        "the water did not settle in {:.0} simulated seconds: the flow still changes by {:.1} % and {:.1} % of the \
         inflow has not left; check that it has a way out, or raise max_duration_sec",
        flow.simulated_sec,
        flow.flow_change * 100.0,
        flow.inflow_imbalance * 100.0
    )
}

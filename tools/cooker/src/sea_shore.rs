//! Bakes when waves get to a beach, over a cooked terrain model.

use rayon::prelude::*;
use std::cmp::{Ordering, Reverse};
use std::collections::BinaryHeap;
use std::path::Path;

use bytemuck::{Pod, Zeroable};

use crate::files;
use crate::format::{self, AssetKind, Chunk, Cooked, chunk};
use crate::terrain_grid::{load_cooked_terrain, measure_terrain};
use plana_core::bail;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::math::{Vec2, Vec3, Vec4, max, min};
use plana_core::reader::JsonObjectReader;
use plana_core::uuid::Uuid;

/// Raise it when the same file and terrain give another map, so that they cook again.
const BAKE_VERSION: u32 = 1;
const UNREACHED: f32 = f32::INFINITY;
const FILE_SUFFIX: &str = ".shore.json";

#[derive(Clone, Copy, Debug, Default, Pod, Zeroable)]
#[repr(C)]
pub struct SeaShoreHeader {
    pub cell_count_x: u32,
    pub cell_count_z: u32,
    pub cell_size_m: f32,
    pub min_x_m: f32,
    pub min_z_m: f32,
    pub level_count: u32,
    pub lowest_level_m: f32,
    pub level_step_m: f32,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Pod, Zeroable)]
#[repr(C)]
pub struct SeaShoreArrival {
    pub time_sec: f32,
    pub travel_x: f32,
    pub travel_z: f32,
    pub beach_slope: f32,
}

#[derive(Clone, Debug, Default)]
pub struct SeaShoreMap {
    pub header: SeaShoreHeader,
    pub ground_heights_m: Vec<f32>,
    pub arrivals: Vec<SeaShoreArrival>,
}

#[derive(Clone, Debug)]
pub struct SeaShoreDescription {
    pub terrain: String,
    pub cell_size_m: f32,
    pub wave_direction_xz: Vec2,
    pub lowest_level_m: f32,
    pub highest_level_m: f32,
    pub level_step_m: f32,
}

#[derive(Clone, Copy, PartialEq)]
struct QueuedCell(f32, u32);
impl Eq for QueuedCell {}
impl PartialOrd for QueuedCell {
    fn partial_cmp(&self, other: &Self) -> Option<Ordering> {
        Some(self.cmp(other))
    }
}
impl Ord for QueuedCell {
    fn cmp(&self, other: &Self) -> Ordering {
        self.0
            .partial_cmp(&other.0)
            .unwrap_or(Ordering::Equal)
            .then(self.1.cmp(&other.1))
    }
}
type NearestFirst = BinaryHeap<Reverse<QueuedCell>>;

fn wave_speed_mps(depth_m: f32) -> f32 {
    const GRAVITY_MPS2: f32 = 9.81;
    const LEAST_DEPTH_M: f32 = 0.03; // a wave would never get to water without depth
    (GRAVITY_MPS2 * max(depth_m, LEAST_DEPTH_M)).sqrt()
}

fn smoothstep(edge0: f32, edge1: f32, x: f32) -> f32 {
    let t = min(max((x - edge0) / (edge1 - edge0), 0.0), 1.0);
    t * t * (3.0 - 2.0 * t)
}

/// The beach at one height of the sea.
struct ShoreAtLevel<'a> {
    map: &'a SeaShoreMap,
    count_x: u32,
    count_z: u32,
    cell_size_m: f32,
    wave_direction: Vec2,
    level_m: f32,
    times_sec: Vec<f32>,
    queue: NearestFirst,
}

impl<'a> ShoreAtLevel<'a> {
    fn new(map: &'a SeaShoreMap, wave_direction: Vec2, level_m: f32) -> Self {
        let header = &map.header;
        Self {
            map,
            count_x: header.cell_count_x,
            count_z: header.cell_count_z,
            cell_size_m: header.cell_size_m,
            wave_direction,
            level_m,
            times_sec: vec![UNREACHED; map.ground_heights_m.len()],
            queue: NearestFirst::new(),
        }
    }

    /// Times count from the moment a wave in the open passes the middle of the terrain model.
    fn bake(mut self) -> Vec<SeaShoreArrival> {
        self.let_waves_in();
        self.spread_waves();
        let mut arrivals = vec![SeaShoreArrival::default(); self.times_sec.len()];
        for cell in 0..self.times_sec.len() as u32 {
            let time_sec = self.times_sec[cell as usize];
            if time_sec < UNREACHED {
                let travel = self.find_travel(cell);
                arrivals[cell as usize] = SeaShoreArrival {
                    time_sec,
                    travel_x: travel.x,
                    travel_z: travel.y,
                    beach_slope: 0.0,
                };
            }
        }
        self.carry_from_shore(&mut arrivals);
        self.smooth_land(&mut arrivals);
        arrivals
    }

    fn depth_m(&self, cell: u32) -> f32 {
        self.level_m - self.map.ground_heights_m[cell as usize]
    }

    /// The cells around with their sides: 0 and 1 beside the cell along x, 2 and 3 along z, more for the corners.
    fn neighbors(&self, cell: u32, sides: usize) -> impl Iterator<Item = (u32, usize)> + use<> {
        const STEPS: [[i32; 2]; 8] = [
            [-1, 0],
            [1, 0],
            [0, -1],
            [0, 1],
            [-1, -1],
            [1, -1],
            [-1, 1],
            [1, 1],
        ];
        let (count_x, count_z) = (self.count_x, self.count_z);
        let (x, z) = (cell % count_x, cell / count_x);
        STEPS[..sides]
            .iter()
            .enumerate()
            .filter_map(move |(side, step)| {
                let next_x = x
                    .checked_add_signed(step[0])
                    .filter(|&next| next < count_x)?;
                let next_z = z
                    .checked_add_signed(step[1])
                    .filter(|&next| next < count_z)?;
                Some((next_z * count_x + next_x, side))
            })
    }

    fn offset_from_middle_m(&self, cell: u32) -> Vec2 {
        let at = Vec2::new((cell % self.count_x) as f32, (cell / self.count_x) as f32);
        let middle = Vec2::new((self.count_x - 1) as f32, (self.count_z - 1) as f32) * 0.5;
        (at - middle) * self.cell_size_m
    }

    /// Straight waves come in over the deep part of the sides that face them.
    fn let_waves_in(&mut self) {
        let lowest = self
            .map
            .ground_heights_m
            .iter()
            .copied()
            .reduce(min)
            .unwrap_or(0.0);
        let open_speed = wave_speed_mps(self.level_m - lowest);
        for cell in 0..self.times_sec.len() as u32 {
            let (x, z) = (cell % self.count_x, cell / self.count_x);
            let faces_waves = (x == 0 && self.wave_direction.x > 0.0)
                || (x == self.count_x - 1 && self.wave_direction.x < 0.0)
                || (z == 0 && self.wave_direction.y > 0.0)
                || (z == self.count_z - 1 && self.wave_direction.y < 0.0);
            const DEEP_SPEED_PART: f32 = 0.7;
            let depth_m = self.depth_m(cell);
            if faces_waves
                && depth_m > 0.0
                && wave_speed_mps(depth_m) >= DEEP_SPEED_PART * open_speed
            {
                let time_sec =
                    self.offset_from_middle_m(cell).dot(self.wave_direction) / open_speed;
                self.times_sec[cell as usize] = time_sec;
                self.queue.push(Reverse(QueuedCell(time_sec, cell)));
            }
        }
    }

    /// Fast marching: the earliest cell is settled first and gives its neighbors their times.
    fn spread_waves(&mut self) {
        while let Some(Reverse(QueuedCell(time_sec, cell))) = self.queue.pop() {
            if time_sec > self.times_sec[cell as usize] {
                continue;
            }
            for (neighbor, _) in self.neighbors(cell, 4) {
                if self.depth_m(neighbor) <= 0.0 {
                    continue;
                }
                let through = self.time_through(neighbor);
                if through < self.times_sec[neighbor as usize] {
                    self.times_sec[neighbor as usize] = through;
                    self.queue.push(Reverse(QueuedCell(through, neighbor)));
                }
            }
        }
    }

    /// When a wave gets to the cell from the neighbors it has reached so far.
    fn time_through(&self, cell: u32) -> f32 {
        let mut earliest = [UNREACHED; 2];
        for (neighbor, side) in self.neighbors(cell, 4) {
            earliest[side / 2] = min(earliest[side / 2], self.times_sec[neighbor as usize]);
        }
        let crossing_sec = self.cell_size_m / wave_speed_mps(self.depth_m(cell));
        let (first, second) = if earliest[1] < earliest[0] {
            (earliest[1], earliest[0])
        } else {
            (earliest[0], earliest[1])
        };
        let apart = second - first;
        if apart < crossing_sec {
            0.5 * (first + second + (2.0 * crossing_sec * crossing_sec - apart * apart).sqrt())
        } else {
            first + crossing_sec
        }
    }

    /// Waves go where time grows. Behind a cape they have turned far away from the open sea's waves and are weak.
    fn find_travel(&self, cell: u32) -> Vec2 {
        let time_sec = self.times_sec[cell as usize];
        let mut growth = Vec2::ZERO;
        for (neighbor, side) in self.neighbors(cell, 4) {
            let neighbor_sec = self.times_sec[neighbor as usize];
            if neighbor_sec < UNREACHED {
                let sign = if side % 2 == 0 { -1.0 } else { 1.0 };
                growth[side / 2] += sign * (neighbor_sec - time_sec);
            }
        }
        let length = growth.length();
        if length <= 0.0 {
            return Vec2::ZERO;
        }
        let direction = growth / length;
        direction * smoothstep(-0.2, 0.6, direction.dot(self.wave_direction))
    }

    /// From the ground around the cell, wide enough to pass over single stones.
    fn find_beach_slope(&self, cell: u32) -> f32 {
        const REACH_M: f32 = 2.0;
        let reach = max((REACH_M / self.cell_size_m).round() as u32, 1);
        let (x, z) = (cell % self.count_x, cell / self.count_x);
        let columns = [x - min(x, reach), min(x + reach, self.count_x - 1)];
        let rows = [z - min(z, reach), min(z + reach, self.count_z - 1)];
        let ground = &self.map.ground_heights_m;
        let climb = |from: u32, to: u32, cells: u32| {
            (ground[to as usize] - ground[from as usize])
                / (max(cells, 1) as f32 * self.cell_size_m)
        };
        let row_start = z * self.count_x;
        let slope = Vec2::new(
            climb(
                row_start + columns[0],
                row_start + columns[1],
                columns[1] - columns[0],
            ),
            climb(
                rows[0] * self.count_x + x,
                rows[1] * self.count_x + x,
                rows[1] - rows[0],
            ),
        );
        const GENTLEST_SLOPE: f32 = 0.02;
        const STEEPEST_SLOPE: f32 = 0.5;
        slope.length().clamp(GENTLEST_SLOPE, STEEPEST_SLOPE)
    }

    /// Gives every cell the slope of the nearest shore, and dry cells also the wave that ends there.
    fn carry_from_shore(&self, arrivals: &mut [SeaShoreArrival]) {
        let mut distances_m = vec![UNREACHED; arrivals.len()];
        let mut nearest = NearestFirst::new();
        for cell in 0..arrivals.len() as u32 {
            let ashore = self
                .neighbors(cell, 4)
                .any(|(neighbor, _)| self.depth_m(neighbor) <= 0.0);
            if ashore && self.times_sec[cell as usize] < UNREACHED {
                arrivals[cell as usize].beach_slope = self.find_beach_slope(cell);
                distances_m[cell as usize] = 0.0;
                nearest.push(Reverse(QueuedCell(0.0, cell)));
            }
        }
        while let Some(Reverse(QueuedCell(distance_m, cell))) = nearest.pop() {
            if distance_m > distances_m[cell as usize] {
                continue;
            }
            for (neighbor, side) in self.neighbors(cell, 8) {
                let step = if side < 4 {
                    1.0
                } else {
                    std::f32::consts::SQRT_2
                };
                let farther = distance_m + self.cell_size_m * step;
                if farther >= distances_m[neighbor as usize] {
                    continue;
                }
                distances_m[neighbor as usize] = farther;
                nearest.push(Reverse(QueuedCell(farther, neighbor)));
                if self.times_sec[neighbor as usize] < UNREACHED {
                    arrivals[neighbor as usize].beach_slope = arrivals[cell as usize].beach_slope;
                } else {
                    arrivals[neighbor as usize] = arrivals[cell as usize];
                }
            }
        }
    }

    /// Two dry cells side by side can belong to shores far apart.
    fn smooth_land(&self, arrivals: &mut [SeaShoreArrival]) {
        const SMOOTHED_M: f32 = 2.0;
        let passes =
            ((SMOOTHED_M * SMOOTHED_M) / (self.cell_size_m * self.cell_size_m)).ceil() as u32;
        for _ in 0..passes {
            let before = arrivals.to_vec();
            for cell in 0..arrivals.len() as u32 {
                let mut sum = Vec4::ZERO;
                let mut count = 0.0;
                for (neighbor, _) in self.neighbors(cell, 4) {
                    let from = &before[neighbor as usize];
                    if from.beach_slope > 0.0 {
                        sum += Vec4::new(
                            from.time_sec,
                            from.travel_x,
                            from.travel_z,
                            from.beach_slope,
                        );
                        count += 1.0;
                    }
                }
                if count > 0.0 {
                    sum /= count;
                    let arrival = &mut arrivals[cell as usize];
                    arrival.beach_slope = sum.w;
                    if self.times_sec[cell as usize] == UNREACHED {
                        *arrival = SeaShoreArrival {
                            time_sec: sum.x,
                            travel_x: sum.y,
                            travel_z: sum.z,
                            beach_slope: sum.w,
                        };
                    }
                }
            }
        }
    }
}

fn pack(map: &SeaShoreMap, source_hash: Uuid) -> Result<Cooked> {
    let chunks = [
        Chunk::new(chunk::SEA_SHORE_HEADER, bytemuck::bytes_of(&map.header)),
        Chunk::new(
            chunk::SEA_SHORE_GROUND,
            bytemuck::cast_slice(&map.ground_heights_m),
        ),
        Chunk::new(
            chunk::SEA_SHORE_ARRIVALS,
            bytemuck::cast_slice(&map.arrivals),
        ),
    ];
    format::serialize_container(AssetKind::SeaShore, source_hash, &chunks)
}

pub fn is_sea_shore_file_name(name: &str) -> bool {
    name.len() > FILE_SUFFIX.len() && name.to_ascii_lowercase().ends_with(FILE_SUFFIX)
}

pub fn parse_description(text: &[u8]) -> Result<SeaShoreDescription> {
    let root = Json::parse(text)?;
    let mut description = SeaShoreDescription {
        terrain: String::new(),
        cell_size_m: 0.0,
        wave_direction_xz: Vec2::ZERO,
        lowest_level_m: 0.0,
        highest_level_m: 0.0,
        level_step_m: 0.5,
    };
    let mut reader = JsonObjectReader::new(&root, "sea shore");
    reader.read_required("terrain", &mut description.terrain);
    reader.read_required("cell_size_m", &mut description.cell_size_m);
    reader.read_required("wave_direction_xz", &mut description.wave_direction_xz);
    reader.read_required("lowest_level_m", &mut description.lowest_level_m);
    reader.read_required("highest_level_m", &mut description.highest_level_m);
    reader.read("level_step_m", &mut description.level_step_m);
    let is_positive = |value: f32| value.is_finite() && value > 0.0;
    if !reader.has_error()
        && !(is_positive(description.cell_size_m) && is_positive(description.level_step_m))
    {
        reader.fail("cell_size_m", "and level_step_m must be above 0");
    }
    if !reader.has_error() && !is_positive(description.wave_direction_xz.length()) {
        reader.fail("wave_direction_xz", "must point somewhere");
    }
    let (lowest, highest) = (description.lowest_level_m, description.highest_level_m);
    if !reader.has_error() && !(lowest.is_finite() && highest.is_finite() && highest >= lowest) {
        reader.fail("highest_level_m", "must not be below lowest_level_m");
    }
    reader.finish()?;
    description.wave_direction_xz = description.wave_direction_xz.normalize();
    Ok(description)
}

pub fn bake_sea_shore(
    description: &SeaShoreDescription,
    triangles: &[Vec3],
) -> Result<SeaShoreMap> {
    let terrain = measure_terrain(triangles, description.cell_size_m)?;
    let level_steps = ((description.highest_level_m - description.lowest_level_m)
        / description.level_step_m
        - 1e-3)
        .ceil();
    const MOST_LEVEL_STEPS: f32 = 63.0;
    if level_steps > MOST_LEVEL_STEPS {
        bail!("there are more than 64 levels; raise level_step_m");
    }
    let grounds = &terrain.ground_heights_m;
    let lowest_ground_m = grounds.iter().flatten().copied().fold(f32::MAX, min);
    let mut map = SeaShoreMap {
        header: SeaShoreHeader {
            cell_count_x: terrain.cell_count_x,
            cell_count_z: terrain.cell_count_z,
            cell_size_m: terrain.cell_size_m,
            min_x_m: terrain.min_xz_m.x,
            min_z_m: terrain.min_xz_m.y,
            level_count: level_steps as u32 + 1,
            lowest_level_m: description.lowest_level_m,
            level_step_m: description.level_step_m,
        },
        ground_heights_m: grounds
            .iter()
            .map(|ground| ground.unwrap_or(lowest_ground_m))
            .collect(),
        arrivals: Vec::new(),
    };
    let bake = |level| {
        let level_m = description.lowest_level_m + level as f32 * description.level_step_m;
        ShoreAtLevel::new(&map, description.wave_direction_xz, level_m).bake()
    };
    let levels: Vec<_> = (0..map.header.level_count)
        .into_par_iter()
        .map(bake)
        .collect();
    // The same moment for all levels, so that the tide does not shift the waves.
    let earliest_shore_sec = (map.ground_heights_m.iter().zip(&levels[0]))
        .filter(|(ground_m, arrival)| {
            **ground_m >= description.lowest_level_m && arrival.beach_slope > 0.0
        })
        .map(|(_, arrival)| arrival.time_sec)
        .fold(f32::MAX, min);
    if earliest_shore_sec == f32::MAX {
        bail!(
            "no wave gets to a shore; check wave_direction_xz, the levels and that the terrain reaches into the sea"
        );
    }
    map.arrivals = levels.concat();
    for arrival in &mut map.arrivals {
        arrival.time_sec -= earliest_shore_sec;
    }
    Ok(map)
}

pub struct SeaShoreCookSummary {
    pub key: String,
    pub header: SeaShoreHeader,
    pub file: files::CookedFile,
}

pub fn cook_sea_shore_file(
    input: &Path,
    output: &Path,
    key: &str,
    force: bool,
) -> Result<SeaShoreCookSummary> {
    let key = if key.is_empty() {
        format!("engine://water/{}", files::file_name_text(input))
    } else {
        key.to_owned()
    };
    files::check_content_root(&key)?;
    let text = files::read_file(input)?;
    let description = parse_description(&text)?;
    let terrain = load_cooked_terrain(output, &description.terrain)?;
    let map = bake_sea_shore(&description, &terrain.triangles)?;
    let title = format!("sea shore {BAKE_VERSION}\n");
    let source_hash = format::content_hash(&[title.as_bytes(), &text, &terrain.identity].concat());
    let cooked = pack(&map, source_hash)?;
    let file = files::write_cooked_asset(output, &key, AssetKind::SeaShore, &cooked, force)?;
    Ok(SeaShoreCookSummary {
        key,
        header: map.header,
        file,
    })
}

//! Where the light probes around the camera stand, and which of them gather light in a frame.

use plana_core::math::{Vec3, WorldPosition};

use crate::frustum::Frustum;
use crate::gpu_types::{GI_FADE_CELLS, GI_MAX_RAYS_PER_PROBE, GI_RAY_GROUP_SIZE};
use crate::scene::{GiGrid, RenderScene};

/// Where the probes of a grid stand in the world and in memory.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct ProbeGrid {
    pub probe_counts: [u32; 3],
    pub spacing_m: f32,
    /// The cell of the first probe, counted from the middle of the world.
    first_cell: [i64; 3],
}

/// Along the axes of the world, with its center counted from the camera.
#[derive(Clone, Copy, Debug)]
pub struct AxisBox {
    pub center: Vec3,
    pub half_sides: Vec3,
}

impl ProbeGrid {
    /// It moves by whole cells, so that a probe stays where it is.
    pub fn around(camera: WorldPosition, grid: &GiGrid) -> Self {
        let first = |place: f64, count: u32| {
            (place / f64::from(grid.spacing_m)).round() as i64 - i64::from(count / 2)
        };
        let [x, y, z] = grid.probe_counts;
        Self {
            probe_counts: grid.probe_counts,
            spacing_m: grid.spacing_m,
            first_cell: [first(camera.x, x), first(camera.y, y), first(camera.z, z)],
        }
    }

    pub fn of_scene(scene: &RenderScene) -> Vec<Self> {
        let camera = scene.camera.world_origin;
        let grids = scene.gi_grids.iter();
        grids.map(|grid| Self::around(camera, grid)).collect()
    }

    pub fn first_probe(&self) -> WorldPosition {
        let [x, y, z] = self
            .first_cell
            .map(|cell| (cell as f64 + 0.5) * f64::from(self.spacing_m));
        WorldPosition::new(x, y, z)
    }

    pub fn probe_count(&self) -> u32 {
        self.probe_counts.iter().product()
    }

    /// Whether the probes that came in since then only stand where the grid passes its light over to the next one.
    pub fn is_close_to(&self, before: &Self) -> bool {
        let moved = |axis: usize| self.first_cell[axis].abs_diff(before.first_cell[axis]);
        self.probe_counts == before.probe_counts
            && self.spacing_m == before.spacing_m
            && (0..3).all(|axis| moved(axis) as f32 <= GI_FADE_CELLS)
    }

    /// The places in memory of the probes around whatever the camera sees.
    pub fn list_seen(&self, camera: WorldPosition, view: &Frustum) -> Vec<u32> {
        let first_probe = self.first_probe().offset_from(camera).as_vec3();
        // A surface reads the probes at the corners of its cell.
        let reach_m = 3.0_f32.sqrt() * self.spacing_m;
        let is_seen = |(_, cell): &(u32, [u32; 3])| {
            let cell = Vec3::from_array(cell.map(|cell| cell as f32));
            let center = first_probe + cell * self.spacing_m;
            view.sees(center.extend(reach_m))
        };
        let seen = self.cells().filter(is_seen);
        seen.map(|(slot, _)| slot).collect()
    }

    /// Marks the places in memory of the probes that a surface in this box reads, or a ray that hits it. `camera` is
    /// where the box is counted from, and `bias` how far in front of itself a surface reads, in cells.
    pub fn mark_read(&self, camera: WorldPosition, of: &AxisBox, bias: f32, is_read: &mut [bool]) {
        let first_probe = self.first_probe().offset_from(camera).as_vec3();
        let center = (of.center - first_probe) / self.spacing_m;
        let reach = of.half_sides / self.spacing_m + bias;
        let (low, high) = ((center - reach).floor(), (center + reach).floor() + 1.0);
        let (low, high) = (low.to_array(), high.to_array());
        let cells: [_; 3] = std::array::from_fn(|axis| {
            low[axis].max(0.0) as u32..(high[axis] + 1.0).max(0.0) as u32
        });
        let [xs, ys, zs] = cells;
        let [x_count, y_count, z_count] = self.probe_counts;
        let wrap = self.wrap();
        for z in zs.start..zs.end.min(z_count) {
            for y in ys.start..ys.end.min(y_count) {
                for x in xs.start..xs.end.min(x_count) {
                    let slot = [
                        (x + wrap[0]) % x_count,
                        (y + wrap[1]) % y_count,
                        (z + wrap[2]) % z_count,
                    ];
                    let slot = slot[0] + x_count * (slot[1] + y_count * slot[2]);
                    is_read[slot as usize] = true;
                }
            }
        }
    }

    /// Where the first probe lies in the memory of the grid, along each axis.
    pub fn wrap(&self) -> [u32; 3] {
        std::array::from_fn(|axis| {
            self.first_cell[axis].rem_euclid(i64::from(self.probe_counts[axis])) as u32
        })
    }

    /// The places in memory in their order, each with the cell of the grid that it holds, counted from the first.
    fn cells(&self) -> impl Iterator<Item = (u32, [u32; 3])> + use<> {
        let (counts, wrap) = (self.probe_counts, self.wrap());
        let along = move |axis: usize| {
            let (count, wrap) = (counts[axis], wrap[axis]);
            (count - wrap..count).chain(0..count - wrap)
        };
        let rows = along(2).flat_map(move |z| along(1).map(move |y| (y, z)));
        let cells = rows.flat_map(move |(y, z)| along(0).map(move |x| [x, y, z]));
        (0..).zip(cells)
    }

    /// The places in memory of the probes that were not there when the grid stood at `before`.
    pub fn entered_since<'a>(&'a self, before: &Self) -> impl Iterator<Item = u32> + 'a {
        let moved: [i64; 3] =
            std::array::from_fn(|axis| self.first_cell[axis] - before.first_cell[axis]);
        let is_new = move |(_, cell): &(u32, [u32; 3])| {
            let was_in = |axis: usize| {
                let before = i64::from(cell[axis]) + moved[axis];
                (0..i64::from(self.probe_counts[axis])).contains(&before)
            };
            !(0..3).all(was_in)
        };
        let cells = (moved != [0; 3]).then(|| self.cells());
        let new = cells.into_iter().flatten().filter(is_new);
        new.map(|(slot, _)| slot)
    }
}

/// Whole trace groups.
pub fn round_rays_per_probe(rays: u32) -> u32 {
    let clamped = rays.clamp(GI_RAY_GROUP_SIZE, GI_MAX_RAYS_PER_PROBE);
    (clamped + GI_RAY_GROUP_SIZE / 2) / GI_RAY_GROUP_SIZE * GI_RAY_GROUP_SIZE
}

/// The probes that a frame lights anew, counted on from the first one after the last.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct ProbeUpdate {
    pub first_probe: u32,
    pub probe_count: u32,
}

impl ProbeUpdate {
    /// Walks around all probes, frame by frame.
    pub fn of_frame(total_probes: u32, probes_per_frame: u32, frame: u64) -> Self {
        let probe_count = total_probes.min(probes_per_frame);
        if probe_count == 0 {
            return Self::default();
        }
        Self {
            first_probe: (frame * u64::from(probe_count) % u64::from(total_probes)) as u32,
            probe_count,
        }
    }
}

/// Updates in which a probe gathers nearly all light, also between white walls, where each of them brings only what one
/// more reflection adds.
const UPDATES_TO_SETTLE: u64 = 24;

/// How much of its old light a probe keeps in an update. Until it has settled it is the mean of its updates, in which
/// later ones count more: they already hold what the other probes have gathered.
pub fn history_weight_of_update(updates_before: u64, settled_weight: f32) -> f32 {
    /// Higher brings light sooner around many corners, but leaves more noise.
    const LATE_UPDATES_COUNT: f32 = 16.0;
    if updates_before >= UPDATES_TO_SETTLE {
        return settled_weight;
    }
    let new = LATE_UPDATES_COUNT / (updates_before as f32 + LATE_UPDATES_COUNT);
    settled_weight.min(1.0 - new)
}

/// Frames from when the probes begin to gather light anew until they have settled.
pub fn count_settle_frames(total_probes: u32, probes_per_frame: u32) -> u32 {
    if probes_per_frame == 0 {
        return 0;
    }
    UPDATES_TO_SETTLE as u32 * total_probes.div_ceil(probes_per_frame)
}

/// A probe that gathers light in a frame.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct DueProbe {
    pub probe: u32,
    pub updates_before: u32,
    /// Its place in memory holds the light of another place.
    pub is_new: bool,
}

/// Decides which probes gather light in a frame.
#[derive(Clone, Debug)]
pub struct ProbeSchedule {
    frame: u64,
    /// The first probe that waits for its turn, apart from those in view.
    next: u32,
    /// How often each probe has gathered light at its place.
    updates: Vec<u32>,
    due: Vec<DueProbe>,
    is_due: Vec<bool>,
}

impl ProbeSchedule {
    pub fn new(probe_count: u32) -> Self {
        Self {
            frame: 0,
            next: 0,
            updates: vec![0; probe_count as usize],
            due: Vec::new(),
            is_due: vec![false; probe_count as usize],
        }
    }

    pub fn probe_count(&self) -> u32 {
        self.updates.len() as u32
    }

    pub fn due(&self) -> &[DueProbe] {
        &self.due
    }

    /// Whether the probe has gathered no light yet.
    pub fn is_unlit(&self, probe: u32) -> bool {
        self.updates[probe as usize] == 0
    }

    pub fn list_unlit(&self) -> Vec<u32> {
        (0..self.probe_count())
            .filter(|probe| self.is_unlit(*probe))
            .collect()
    }

    /// For a still picture, which reads no probes but `read`: they take equal turns.
    pub fn next_settling_frame(&mut self, entered: &[u32], read: &[u32], probes_per_frame: u32) {
        self.begin_frame(entered);
        let turn = ProbeUpdate::of_frame(read.len() as u32, probes_per_frame, self.frame);
        for index in 0..turn.probe_count {
            let probe = read[(turn.first_probe + index) as usize % read.len()];
            self.call(probe, false);
        }
        self.frame += 1;
    }

    fn begin_frame(&mut self, entered: &[u32]) {
        for due in self.due.drain(..) {
            self.is_due[due.probe as usize] = false;
        }
        for &probe in entered {
            self.call(probe, true);
        }
    }

    fn call(&mut self, probe: u32, is_new: bool) {
        let index = probe as usize;
        if self.is_due[index] {
            return;
        }
        if is_new {
            self.updates[index] = 0;
        }
        self.is_due[index] = true;
        self.due.push(DueProbe {
            probe,
            updates_before: self.updates[index],
            is_new,
        });
        self.updates[index] += 1;
    }

    /// `entered` came to their places in this frame, and are due at once, so that none is dark. Those in view, listed
    /// for each grid from the finest on, get up to three quarters of the turns: when a lamp goes on, the light around
    /// it follows soon. All others share the rest.
    pub fn next_frame(&mut self, entered: &[u32], in_view: &[Vec<u32>], probes_per_frame: u32) {
        self.begin_frame(entered);
        let probes_per_frame = probes_per_frame.min(self.probe_count());
        let is_full = |due: &[DueProbe], limit: u32| due.len() as u32 >= limit;
        for probes in in_view {
            let left = (probes_per_frame / 4 * 3).saturating_sub(self.due.len() as u32);
            let turn = ProbeUpdate::of_frame(probes.len() as u32, left, self.frame);
            for index in 0..turn.probe_count {
                let index = (turn.first_probe + index) as usize % probes.len();
                self.call(probes[index], false);
            }
        }
        while !is_full(&self.due, probes_per_frame) {
            self.call(self.next, false);
            self.next = (self.next + 1) % self.probe_count();
        }
        self.frame += 1;
    }
}

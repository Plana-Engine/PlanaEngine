//! Where the light probes of a scene stand, and which of them are lit anew in a frame.

use plana_core::math::Vec3;

use crate::gpu_types::{
    GI_MAX_PROBES, GI_MAX_PROBES_PER_AXIS, GI_MAX_RAYS_PER_PROBE, GI_MAX_VOLUMES, GI_RAY_GROUP_SIZE,
};
use crate::scene::GiVolume;

pub const MIN_CELL_SIZE_M: f32 = 0.01;

/// A box is cut into equal cells of about the spacing, with a probe in the middle of each.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct GiVolumeLayout {
    pub probe_counts: [u32; 3],
    pub probe_spacing_m: Vec3,
    /// From the center of the box.
    pub first_probe_offset_m: Vec3,
}

impl GiVolumeLayout {
    pub fn new(half_extents_m: Vec3, probe_spacing_m: f32) -> Self {
        let spacing_m = probe_spacing_m.max(MIN_CELL_SIZE_M);
        let axis = |half_extent_m: f32| {
            let size_m = (half_extent_m * 2.0).max(MIN_CELL_SIZE_M * 2.0);
            let count = ((size_m / spacing_m).round() as u32).clamp(2, GI_MAX_PROBES_PER_AXIS);
            let cell_m = size_m / count as f32;
            (count, cell_m, -0.5 * size_m + 0.5 * cell_m)
        };
        let [x, y, z] = half_extents_m.to_array().map(axis);
        Self {
            probe_counts: [x.0, y.0, z.0],
            probe_spacing_m: Vec3::new(x.1, y.1, z.1),
            first_probe_offset_m: Vec3::new(x.2, y.2, z.2),
        }
    }

    pub fn of(volume: &GiVolume) -> Self {
        Self::new(volume.half_extents_m, volume.probe_spacing_m)
    }

    pub fn probe_count(&self) -> u32 {
        self.probe_counts.iter().product()
    }
}

/// The volumes that get probes, the smallest first as it tells the most about its place. One that needs more probes
/// than are left gets none.
pub fn select_gi_volumes(volumes: &[GiVolume]) -> Vec<usize> {
    let box_volume = |index: &usize| {
        let half = volumes[*index].half_extents_m;
        half.x * half.y * half.z
    };
    let mut order: Vec<usize> = (0..volumes.len()).collect();
    order.sort_by(|a, b| box_volume(a).total_cmp(&box_volume(b)));
    let mut probes_left = GI_MAX_PROBES;
    order.retain(|&index| {
        let needed = GiVolumeLayout::of(&volumes[index]).probe_count();
        let left = probes_left.checked_sub(needed);
        probes_left = left.unwrap_or(probes_left);
        left.is_some()
    });
    order.truncate(GI_MAX_VOLUMES as usize);
    order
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

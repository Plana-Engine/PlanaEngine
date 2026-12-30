//! Which reflection probes light the frame, and which of them is captured next. A probe holds the light that was around
//! it when it was captured, so it is captured again when that light has changed.

use std::cmp::Ordering;
use std::collections::HashMap;

use plana_core::math::{Vec3, WorldPosition};

use crate::scene::{ReflectionProbe, RenderScene};

pub const MAX_REFLECTION_PROBES: usize = 8;

/// While the light keeps changing, a capture waits for this many frames without a change.
const QUIET_FRAMES_BEFORE_CAPTURE: u32 = 3;
/// But it waits no longer than this.
const MOST_FRAMES_BETWEEN_CAPTURES: u32 = 30;

/// The probes nearest to the camera, as many as there is room for, the smallest box first. Indices into `probes`.
pub fn order_reflection_probes(probes: &[ReflectionProbe], camera: WorldPosition) -> Vec<usize> {
    let by_box = |&a: &usize, &b: &usize| -> Ordering {
        let volume = |index: usize| {
            let half = probes[index].half_extents_m;
            half.x * half.y * half.z
        };
        volume(a).total_cmp(&volume(b))
    };
    let mut order: Vec<usize> = (0..probes.len()).collect();
    if order.len() > MAX_REFLECTION_PROBES {
        let distance_m = |index: usize| {
            let probe = &probes[index];
            distance_to_box(probe.position.offset_from(camera).as_vec3(), probe)
        };
        order.sort_by(|a, b| {
            let by_distance = distance_m(*a).total_cmp(&distance_m(*b));
            by_distance.then_with(|| by_box(a, b))
        });
        order.truncate(MAX_REFLECTION_PROBES);
        order.sort_unstable();
    }
    order.sort_by(by_box);
    order
}

/// From a point that is this far from the center of the probe; 0 inside.
pub fn distance_to_box(from_center: Vec3, probe: &ReflectionProbe) -> f32 {
    let outside = from_center.abs() - probe.half_extents_m;
    outside.max(Vec3::ZERO).length()
}

/// The light that captures show, coarse enough that a change in the weather does not capture anew in every frame.
#[derive(Clone, Copy, Debug, PartialEq)]
struct LightAround {
    to_sun: Vec3,
    sun_light: Vec3,
    sky_intensity: f32,
    cloud_cover_eighths: u32,
    cloud_transmittance_sixteenths: u32,
    sky_colors: [Vec3; 3],
    sky_changes: u32,
    objects: usize,
    local_lights: usize,
    has_gi: bool,
}

/// A lamp that shines into the box of a probe.
#[derive(Clone, Copy, Debug, Default)]
struct Lamp {
    position: WorldPosition,
    /// Without the exposure.
    light: Vec3,
    range_m: f32,
}

impl Lamp {
    fn differs_by(&self, other: &Self) -> f32 {
        let moved_m = self.position.distance_to(other.position) as f32;
        let moved = (moved_m / self.range_m).min(1.0) * self.light.max_element();
        moved.max((self.light - other.light).abs().max_element())
    }
}

/// Tells when lamps have clearly changed. A flame flickers around the same light, which is no change.
#[derive(Debug, Default)]
struct LampWatch {
    /// By the entity, as they were when the probes were last to be captured.
    noted: HashMap<u64, Lamp>,
    /// As they are on average, over the last second or so since then.
    usual: HashMap<u64, Lamp>,
    frames_since_noted: u32,
}

impl LampWatch {
    fn note(&mut self, scene: &RenderScene) {
        self.noted = lamps_around_probes(scene);
        self.usual.clone_from(&self.noted);
        self.frames_since_noted = 0;
    }

    fn have_changed(&mut self, scene: &RenderScene) -> bool {
        const AVERAGE_FRAMES: f32 = 60.0;
        const SMALLEST_SEEN_SHARE: f32 = 0.1;
        let current = lamps_around_probes(scene);
        let usual = current.iter().map(|(&entity, now)| {
            let before = self.usual.get(&entity).unwrap_or(now);
            let step = now.position.offset_from(before.position).as_vec3() / AVERAGE_FRAMES;
            let average = Lamp {
                position: before.position.translated(step),
                light: before.light.lerp(now.light, 1.0 / AVERAGE_FRAMES),
                range_m: now.range_m,
            };
            (entity, average)
        });
        self.usual = usual.collect();
        self.frames_since_noted = self.frames_since_noted.saturating_add(1);
        if self.frames_since_noted < MOST_FRAMES_BETWEEN_CAPTURES {
            return false;
        }

        let sum = |lamps: &HashMap<u64, Lamp>| -> f32 {
            lamps.values().map(|lamp| lamp.light.max_element()).sum()
        };
        let new_or_different = self.usual.iter().map(|(entity, usual)| {
            let noted = self.noted.get(entity);
            noted.map_or(usual.light.max_element(), |noted| usual.differs_by(noted))
        });
        let is_gone = |entity: &u64| !self.usual.contains_key(entity);
        let gone = self.noted.iter().filter(|(entity, _)| is_gone(entity));
        let gone = gone.map(|(_, lamp)| lamp.light.max_element());
        let change: f32 = new_or_different.chain(gone).sum();
        change > SMALLEST_SEEN_SHARE * sum(&self.usual).max(sum(&self.noted))
    }
}

/// Without the lights of particle effects, which belong to no entity and are soon over.
fn lamps_around_probes(scene: &RenderScene) -> HashMap<u64, Lamp> {
    let camera_ev100 = scene.post_process.camera_exposure_ev100;
    let lamps = scene.local_lights.iter().filter(|light| {
        light.entity_id != 0
            && scene.reflection_probes.iter().any(|probe| {
                let from_center = light.position.offset_from(probe.position).as_vec3();
                distance_to_box(from_center, probe) < light.range_m
            })
    });
    let lamps = lamps.map(|light| {
        let lamp = Lamp {
            position: light.position,
            light: light.color * light.intensity * camera_ev100.exp2(),
            range_m: light.range_m,
        };
        (light.entity_id, lamp)
    });
    lamps.collect()
}

/// The light of the light probes, which captures show too.
#[derive(Clone, Copy, Debug)]
pub struct GiAround {
    /// The light probes know nothing yet.
    pub starts_over: bool,
    /// They hold all the light that they will get.
    pub is_settled: bool,
    pub frames_per_update: u32,
}

/// What a capture depends on besides the scene itself.
#[derive(Clone, Copy, Debug)]
pub struct AroundProbes {
    pub to_sun: Vec3,
    /// Counts how often the light of the sky was finished.
    pub sky_changes: u32,
    pub has_new_assets: bool,
    pub gi: Option<GiAround>,
}

/// What a probe saw when it was captured.
#[derive(Clone, Copy, Debug, PartialEq)]
struct Seen {
    position: WorldPosition,
    recapture_serial: u32,
    light_revision: u64,
}

#[derive(Clone, Copy, Debug)]
struct Capture {
    seen: Seen,
    /// Counted over all probes.
    number: u32,
    ev100: f32,
}

/// A place for the light of one probe.
#[derive(Clone, Copy, Debug, Default)]
struct Slot {
    entity_id: Option<u64>,
    capture: Option<Capture>,
}

/// A probe that lights the frame.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct ProbeInUse {
    /// In the scene.
    pub index: usize,
    pub slot: usize,
    /// The exposure for which its light was captured.
    pub captured_ev100: f32,
}

#[derive(Clone, Debug, PartialEq)]
pub struct ProbePlan {
    /// The probe to capture in this frame, by its index in the scene, and its slot.
    pub capture: Option<(usize, usize)>,
    pub in_use: Vec<ProbeInUse>,
}

#[derive(Default)]
pub struct ProbeSchedule {
    slots: [Slot; MAX_REFLECTION_PROBES],
    light: Option<LightAround>,
    lamps: LampWatch,
    light_revision: u64,
    quiet_frames: u32,
    gi_settle_step: u32,
    frames_since_capture: u32,
    captures_done: u32,
    /// Chosen a frame ahead, as the shadows of the lamps around a probe come before all else in its frame.
    next: Option<u64>,
}

impl ProbeSchedule {
    pub fn captures_done(&self) -> u32 {
        self.captures_done
    }

    /// Captures every probe again.
    pub fn recapture(&mut self) {
        self.light_revision += 1;
    }

    /// For when the captured light is lost.
    pub fn forget_captures(&mut self) {
        self.slots = Default::default();
    }

    /// The probe that the next `plan` captures.
    pub fn next<'a>(&self, probes: &'a [ReflectionProbe]) -> Option<&'a ReflectionProbe> {
        let next = self.next?;
        probes.iter().find(|probe| probe.entity_id == next)
    }

    /// Moves on by a frame.
    pub fn plan(&mut self, scene: &RenderScene, around: &AroundProbes) -> ProbePlan {
        let probes = &scene.reflection_probes;
        let is_measured = scene.left_out.is_some();
        if !is_measured {
            self.watch_light(scene, around);
        }
        let order = order_reflection_probes(probes, scene.camera.world_origin);
        let placed = self.place(probes, &order);
        let next = self.next.take_if(|_| !is_measured);
        let is_next = |&(index, _): &(usize, usize)| next == Some(probes[index].entity_id);
        let capture = placed.iter().copied().find(is_next);
        if let Some((index, slot)) = capture {
            self.captures_done += 1;
            self.frames_since_capture = 0;
            self.slots[slot].capture = Some(Capture {
                seen: self.seen_by(&probes[index]),
                number: self.captures_done,
                ev100: scene.post_process.camera_exposure_ev100,
            });
        }
        if !is_measured {
            self.choose_next(probes, &placed);
        }
        let in_use = placed.iter().filter_map(|&(index, slot)| {
            let captured_ev100 = self.slots[slot].capture?.ev100;
            Some(ProbeInUse {
                index,
                slot,
                captured_ev100,
            })
        });
        ProbePlan {
            capture,
            in_use: in_use.collect(),
        }
    }

    fn seen_by(&self, probe: &ReflectionProbe) -> Seen {
        Seen {
            position: probe.position,
            recapture_serial: probe.recapture_serial,
            light_revision: self.light_revision,
        }
    }

    fn watch_light(&mut self, scene: &RenderScene, around: &AroundProbes) {
        let environment = &scene.environment;
        let light = LightAround {
            to_sun: around.to_sun,
            sun_light: environment.sun_color * environment.sun_intensity,
            sky_intensity: environment.sky_intensity,
            cloud_cover_eighths: (environment.cloud_cover * 8.0).round() as u32,
            cloud_transmittance_sixteenths: (environment.cloud_transmittance * 16.0).round() as u32,
            sky_colors: [
                environment.sky_zenith_color,
                environment.sky_horizon_color,
                environment.ground_color,
            ],
            sky_changes: around.sky_changes,
            objects: scene.objects.len(),
            local_lights: scene.local_lights.len(),
            has_gi: around.gi.is_some(),
        };
        let starts_over = around.gi.is_some_and(|gi| gi.starts_over);
        let lamps_changed = self.lamps.have_changed(scene);
        if around.has_new_assets || starts_over || lamps_changed || self.light != Some(light) {
            self.light = Some(light);
            self.lamps.note(scene);
            self.light_revision += 1;
            self.quiet_frames = 0;
            self.gi_settle_step = 0;
            return;
        }
        self.quiet_frames += 1;
        // The light of the GI gathers over many frames, and captures follow it until it has settled.
        let step = around.gi.map_or(0, |gi| {
            if gi.is_settled {
                LAST_GI_SETTLE_STEP
            } else {
                gi_settle_step(self.quiet_frames, gi.frames_per_update)
            }
        });
        if step != self.gi_settle_step {
            self.gi_settle_step = step;
            self.light_revision += 1;
        }
    }

    /// A probe keeps its slot until another one needs it. Returns the index and the slot of each probe in the order.
    fn place(&mut self, probes: &[ReflectionProbe], order: &[usize]) -> Vec<(usize, usize)> {
        let is_wanted = |id: u64| order.iter().any(|&index| probes[index].entity_id == id);
        let mut placed = Vec::with_capacity(order.len());
        for &index in order {
            let id = probes[index].entity_id;
            let own = |slot: &Slot| slot.entity_id == Some(id);
            let free = |slot: &Slot| slot.entity_id.is_none_or(|id| !is_wanted(id));
            let found = self.slots.iter().position(own);
            let Some(place) = found.or_else(|| self.slots.iter().position(free)) else {
                continue;
            };
            if found.is_none() {
                self.slots[place] = Slot {
                    entity_id: Some(id),
                    capture: None,
                };
            }
            placed.push((index, place));
        }
        placed
    }

    /// At most one probe is captured in a frame: of those whose light is out of date, the one that has waited longest.
    fn choose_next(&mut self, probes: &[ReflectionProbe], placed: &[(usize, usize)]) {
        if self.quiet_frames < QUIET_FRAMES_BEFORE_CAPTURE
            && self.frames_since_capture < MOST_FRAMES_BETWEEN_CAPTURES
        {
            self.frames_since_capture += 1;
            return;
        }
        let outdated = placed.iter().filter_map(|&(index, slot)| {
            let probe = &probes[index];
            let capture = self.slots[slot].capture;
            let is_current = capture.is_some_and(|capture| capture.seen == self.seen_by(probe));
            let number = capture.map_or(0, |capture| capture.number);
            (!is_current).then_some((number, probe.entity_id))
        });
        self.next = outdated.min_by_key(|(number, _)| *number).map(|(_, id)| id);
        if self.next.is_none() {
            self.frames_since_capture =
                (self.frames_since_capture + 1).min(MOST_FRAMES_BETWEEN_CAPTURES);
        }
    }
}

const LAST_GI_SETTLE_STEP: u32 = 5;

/// Counts up while the light of the GI settles: after 8 updates of each of its probes, then after 16, 32, 64 and 128.
fn gi_settle_step(quiet_frames: u32, frames_per_update: u32) -> u32 {
    const UPDATES_OF_FIRST_STEP: u32 = 8;
    let rounds = quiet_frames / (UPDATES_OF_FIRST_STEP * frames_per_update.max(1));
    rounds.bit_width().min(LAST_GI_SETTLE_STEP)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn captures_follow_the_light_of_the_gi_in_ever_longer_steps() {
        let steps = [15, 16, 31, 32, 64, 128, 256, 10_000].map(|frames| gi_settle_step(frames, 2));
        assert_eq!(steps, [0, 1, 1, 2, 3, 4, 5, 5]);
    }

    #[test]
    fn a_probe_keeps_its_place_until_another_needs_it() {
        let probe = |entity_id| ReflectionProbe {
            entity_id,
            position: WorldPosition::default(),
            half_extents_m: Vec3::splat(1.0),
            blend_distance_m: 1.0,
            recapture_serial: 0,
        };
        let mut schedule = ProbeSchedule::default();
        let first = [probe(2), probe(3), probe(1)];
        assert_eq!(schedule.place(&first, &[0, 1, 2]), [(0, 0), (1, 1), (2, 2)]);
        let later = [probe(4), probe(3), probe(1)];
        assert_eq!(schedule.place(&later, &[0, 1, 2]), [(0, 0), (1, 1), (2, 2)]);
        assert_eq!(schedule.place(&later[2..], &[0]), [(0, 2)]);
        assert_eq!(schedule.place(&later, &[2, 1, 0]), [(2, 2), (1, 1), (0, 0)]);
    }
}

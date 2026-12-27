//! Where the GPU keeps the particles of each emitter from frame to frame, and which of them a step spawns.

use std::collections::HashMap;
use std::ops::Range;

use plana_core::bail;
use plana_core::error::Result;
use plana_core::math::{Vec3, WorldPosition, safe_normalize};
use plana_rhi::{Gpu, wgpu};

use crate::arena::Arena;
use crate::gpu_types::{GpuParticleSpawn, GpuParticleState};
use crate::scene::{ParticleEmitter, ParticleSpawn, ParticleStep};

const MOST_SLOTS: u64 = 1 << 22;

/// The particles of one emitter. The oldest one makes room when all slots are taken.
pub struct EmitterSlots {
    pub range: Range<u32>,
    /// Particles are at places relative to this one, so that they stay exact far from the origin of the world.
    pub anchor: WorldPosition,
    last_spawn_origin: Option<WorldPosition>,
    /// In the range, from 0.
    pub next_particle: u32,
    /// In the scene of this frame.
    emitter_index: u32,
}

impl EmitterSlots {
    pub fn count(&self) -> u32 {
        self.range.end - self.range.start
    }

    fn spawn(&mut self, spawn: &ParticleSpawn) -> GpuParticleSpawn {
        let count = spawn.count.min(self.count());
        let from_anchor = |place: WorldPosition| {
            let offset = place.offset_from(self.anchor).as_vec3();
            offset.extend(0.0).to_array()
        };
        let packed = GpuParticleSpawn {
            offset: from_anchor(spawn.origin),
            previous_offset: from_anchor(self.last_spawn_origin.unwrap_or(spawn.origin)),
            axis: safe_normalize(spawn.axis, Vec3::FORWARD)
                .extend(0.0)
                .to_array(),
            emitter_index: self.emitter_index,
            first_particle: self.next_particle,
            count,
            seed: spawn.seed,
        };
        self.last_spawn_origin = Some(spawn.origin);
        self.next_particle = (self.next_particle + count) % self.count();
        packed
    }
}

/// A step of the simulation, with its spawns in the list of the frame.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct GpuStep {
    pub delta_sec: f32,
    pub spawns: Range<u32>,
    /// By a single spawn.
    pub most_spawned: u32,
}

pub struct ParticleSlots {
    pub states: Arena<GpuParticleState>,
    by_emitter: HashMap<u64, EmitterSlots>,
}

impl ParticleSlots {
    pub fn new(gpu: &Gpu) -> Self {
        Self {
            states: Arena::new(gpu, "particle states", wgpu::BufferUsages::empty(), 1024),
            by_emitter: HashMap::new(),
        }
    }

    /// Gives slots to new emitters and takes those of gone ones. Returns the ranges that must be cleared.
    pub fn lay_out(&mut self, gpu: &Gpu, emitters: &[ParticleEmitter]) -> Result<Vec<Range<u32>>> {
        self.states.begin_frame();
        let wanted: HashMap<u64, u32> = emitters
            .iter()
            .map(|emitter| (emitter.key, emitter.max_particles.max(1)))
            .collect();
        let needed: u64 = wanted.values().map(|&count| u64::from(count)).sum();
        if needed > MOST_SLOTS {
            bail!("Particles need {needed} slots, but there are {MOST_SLOTS} at most.");
        }
        let states = &mut self.states;
        self.by_emitter.retain(|key, slots| {
            let stays = wanted.get(key) == Some(&slots.count());
            if !stays {
                states.free(slots.range.clone());
            }
            stays
        });
        let mut new_ranges = Vec::new();
        for (index, emitter) in (0..).zip(emitters) {
            if !self.by_emitter.contains_key(&emitter.key) {
                let range = self.states.allocate(gpu, wanted[&emitter.key])?;
                new_ranges.push(range.clone());
                let slots = EmitterSlots {
                    range,
                    anchor: emitter.origin,
                    last_spawn_origin: None,
                    next_particle: 0,
                    emitter_index: index,
                };
                self.by_emitter.insert(emitter.key, slots);
            }
            let slots = self.of_mut(emitter);
            slots.emitter_index = index;
            if emitter.moves_with_effect {
                slots.anchor = emitter.origin;
                if let Some(last) = &mut slots.last_spawn_origin {
                    *last = emitter.origin;
                }
            }
        }
        Ok(new_ranges)
    }

    /// Of an emitter of the last layout.
    pub fn of(&self, emitter: &ParticleEmitter) -> &EmitterSlots {
        &self.by_emitter[&emitter.key]
    }

    fn of_mut(&mut self, emitter: &ParticleEmitter) -> &mut EmitterSlots {
        self.by_emitter
            .get_mut(&emitter.key)
            .expect("the layout gave it slots")
    }

    pub fn spawn(&mut self, steps: &[ParticleStep]) -> (Vec<GpuStep>, Vec<GpuParticleSpawn>) {
        let mut spawns = Vec::new();
        let steps = steps.iter().map(|step| {
            let first = spawns.len() as u32;
            let mut most_spawned = 0;
            for spawn in step.spawns.iter().filter(|spawn| spawn.count > 0) {
                if let Some(slots) = self.by_emitter.get_mut(&spawn.emitter_key) {
                    let packed = slots.spawn(spawn);
                    most_spawned = most_spawned.max(packed.count);
                    spawns.push(packed);
                }
            }
            GpuStep {
                delta_sec: step.delta_sec.max(0.0),
                spawns: first..spawns.len() as u32,
                most_spawned,
            }
        });
        (steps.collect(), spawns)
    }
}

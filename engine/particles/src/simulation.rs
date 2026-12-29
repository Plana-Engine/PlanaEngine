//! Which effects play and how many particles each emitter spawns. The particles themselves live on the GPU.

use std::collections::{BTreeMap, BTreeSet, HashMap};
use std::sync::Arc;

use plana_core::asset_path::ParticleEffectPath;
use plana_core::error::Result;
use plana_core::files::Files;
use plana_core::hash::hash_string64;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Vec3, WorldPosition};
use plana_core::particle_playback::ParticlePlayback;
use plana_core::random::RandomStream;
use plana_core::uuid::Uuid;

use crate::effect::{Effect, EffectLibrary, Emitter, Spawn};

#[derive(Clone, Debug, Default, PartialEq)]
struct DelayedBursts {
    /// The age of the effect at which they come.
    at_sec: f32,
    count: u32,
}

#[derive(Clone, Debug, Default, PartialEq)]
pub struct EmitterState {
    /// Names the emitter's particles on the GPU.
    pub render_key: u64,
    pub since_spawn_sec: f32,
    pub spawned_total: u64,
    pub live_particles: u32,
    step_spawn_count: u32,
    spawn_carry: f32,
    next_burst_in_sec: f32,
    delayed_bursts: Vec<DelayedBursts>,
}

impl EmitterState {
    fn new(render_key: u64) -> Self {
        Self {
            render_key,
            ..Self::default()
        }
    }

    fn add_spawn(&mut self, count: u32) {
        self.step_spawn_count = self.step_spawn_count.saturating_add(count);
        self.spawned_total = self.spawned_total.saturating_add(count.into());
    }

    fn emit_requested_bursts(&mut self, spawn: &Spawn, requested: u32, emits: bool, age_sec: f32) {
        if requested > 0 {
            self.delayed_bursts.push(DelayedBursts {
                at_sec: age_sec + spawn.delay_sec,
                count: requested,
            });
        }
        let mut due = 0_u32;
        self.delayed_bursts.retain_mut(|bursts| {
            let is_due = age_sec >= bursts.at_sec;
            if is_due {
                due = due.saturating_add(bursts.count);
            }
            !is_due
        });
        if due > 0 && emits {
            self.add_spawn(due.saturating_mul(spawn.burst_count));
            self.next_burst_in_sec = spawn.burst_interval_sec;
        }
    }

    #[expect(clippy::cast_possible_truncation, reason = "back to the stored f32")]
    fn emit_repeated_bursts(&mut self, emitter: &Emitter, step_sec: f32) {
        if self.next_burst_in_sec <= 0.0 {
            let overdue_sec = -f64::from(self.next_burst_in_sec);
            let interval_sec = f64::from(emitter.spawn.burst_interval_sec);
            let due_bursts = (overdue_sec / interval_sec).floor() + 1.0;
            let due_particles = due_bursts * f64::from(emitter.spawn.burst_count);
            self.add_spawn(whole_particles(due_particles, emitter));
            self.next_burst_in_sec = (interval_sec - overdue_sec % interval_sec) as f32;
        }
        self.next_burst_in_sec -= step_sec;
    }

    fn emit_over_time(&mut self, emitter: &Emitter, emits: bool, step_sec: f32) {
        if !emits {
            self.spawn_carry = 0.0;
            self.next_burst_in_sec = 0.0;
            return;
        }
        if emitter.spawn.burst_interval_sec > 0.0 {
            self.emit_repeated_bursts(emitter, step_sec);
        }
        self.spawn_carry += emitter.spawn.rate_per_sec * step_sec;
        let whole = self.spawn_carry.floor();
        self.spawn_carry -= whole;
        self.add_spawn(whole_particles(whole.into(), emitter));
    }
}

#[expect(
    clippy::cast_possible_truncation,
    clippy::cast_sign_loss,
    reason = "a whole number from 0 to max_particles"
)]
fn whole_particles(count: f64, emitter: &Emitter) -> u32 {
    count.min(emitter.max_particles.into()) as u32
}

/// An effect that plays for an entity, or whose last particles outlive it.
#[derive(Clone, Debug)]
pub struct EffectInstance {
    pub entity: Uuid,
    pub effect_path: Option<ParticleEffectPath>,
    /// None until the file is read.
    pub effect: Option<Arc<Effect>>,
    /// One for each of the effect's emitters.
    pub states: Vec<EmitterState>,
    pub origin: WorldPosition,
    /// Where the last frame left it, so that a fast effect fills its path. As `origin` after a jump.
    previous_origin: WorldPosition,
    teleport_serial: u32,
    pub axis: Vec3,
    pub age_sec: f32,
    /// Since the entity is gone or no longer plays it.
    detached_for_sec: Option<f32>,
    pending_bursts: u32,
    emitting: bool,
    playback: ParticlePlayback,
}

impl EffectInstance {
    fn new(source: &Source) -> Self {
        Self {
            entity: source.entity,
            effect_path: source.effect_path.clone(),
            effect: None,
            states: Vec::new(),
            origin: source.origin,
            previous_origin: source.origin,
            teleport_serial: source.teleport_serial,
            axis: source.axis,
            age_sec: 0.0,
            detached_for_sec: None,
            pending_bursts: starting_bursts(source.playback),
            emitting: source.emitting,
            playback: source.playback,
        }
    }

    /// The entity is gone or no longer plays it.
    pub fn is_detached(&self) -> bool {
        self.detached_for_sec.is_some()
    }
    pub fn emitters(&self) -> &[Emitter] {
        self.effect.as_ref().map_or(&[], |effect| &effect.emitters)
    }
    pub fn live_particle_count(&self) -> u64 {
        let counts = self.states.iter().map(|state| state.live_particles);
        counts.map(u64::from).sum()
    }
    pub fn spawned_total(&self) -> u64 {
        self.states.iter().map(|state| state.spawned_total).sum()
    }
    pub fn longest_lifetime_sec(&self) -> f32 {
        let lifetimes = self.emitters().iter().map(Emitter::longest_lifetime_sec);
        lifetimes.fold(0.0, f32::max)
    }

    /// When an effect that plays once has emitted everything.
    fn emission_end_sec(&self) -> f32 {
        let ends = self.emitters().iter().map(|emitter| {
            let spawn = &emitter.spawn;
            let lasts_sec = if spawn.spawns_over_time() {
                spawn.duration_sec
            } else {
                0.0
            };
            spawn.delay_sec + lasts_sec
        });
        ends.fold(0.0, f32::max)
    }

    fn restart(&mut self) {
        self.age_sec = 0.0;
        self.pending_bursts = starting_bursts(self.playback);
        for state in &mut self.states {
            *state = EmitterState::new(state.render_key);
        }
    }

    fn advance(&mut self, step_sec: f32) {
        for state in &mut self.states {
            state.step_spawn_count = 0;
        }
        if step_sec <= 0.0 {
            return;
        }
        if let Some(effect) = &self.effect {
            let requested = std::mem::take(&mut self.pending_bursts);
            let is_followed = !self.is_detached();
            for (emitter, state) in effect.emitters.iter().zip(&mut self.states) {
                let spawn = &emitter.spawn;
                state.emit_requested_bursts(spawn, requested, self.emitting, self.age_sec);
                let emitted_sec = self.age_sec - spawn.delay_sec;
                let emits = self.emitting
                    && is_followed
                    && emitted_sec >= 0.0
                    && (self.playback == ParticlePlayback::Continuous
                        || emitted_sec < spawn.duration_sec);
                state.emit_over_time(emitter, emits, step_sec);
                state.since_spawn_sec = if state.step_spawn_count > 0 {
                    0.0
                } else {
                    state.since_spawn_sec + step_sec
                };
            }
        }
        self.age_sec += step_sec;
        if let Some(detached_for_sec) = &mut self.detached_for_sec {
            *detached_for_sec += step_sec;
        }
    }

    fn spawns(&self) -> impl Iterator<Item = SpawnBatch> {
        let states = self.emitters().iter().zip(&self.states);
        let spawning = states.filter(|(_, state)| state.step_spawn_count > 0);
        spawning.map(|(emitter, state)| SpawnBatch {
            render_key: state.render_key,
            count: state.step_spawn_count,
            seed: spawn_seed(self.entity, &emitter.name, state.spawned_total),
            origin: self.origin,
            previous_origin: if emitter.moves_with_effect {
                self.origin
            } else {
                self.previous_origin
            },
            axis: self.axis,
        })
    }

    fn inspect(&self) -> Json {
        let states = self.emitters().iter().zip(&self.states);
        let emitters: Vec<_> = states
            .map(|(emitter, state)| {
                json_object! {
                    "name": emitter.name.as_str(),
                    "live_particles": state.live_particles,
                    "spawned_total": state.spawned_total,
                }
            })
            .collect();
        json_object! {
            "entity_uuid": self.entity.to_string(),
            "effect_path": self.effect_path.as_deref(),
            "detached": self.is_detached(),
            "live_particles": self.live_particle_count(),
            "spawned_total": self.spawned_total(),
            "age_sec": self.age_sec,
            "emitters": emitters,
        }
    }
}

fn starting_bursts(playback: ParticlePlayback) -> u32 {
    u32::from(playback != ParticlePlayback::Continuous)
}

fn spawn_seed(entity: Uuid, emitter: &str, spawned_total: u64) -> u32 {
    let keys = [
        entity.high,
        entity.low,
        hash_string64(emitter),
        spawned_total,
    ];
    (RandomStream::from_keys(&keys).next_u64() >> 32) as u32
}

/// Particles that one emitter starts in one step.
#[derive(Clone, Debug, PartialEq)]
pub struct SpawnBatch {
    pub render_key: u64,
    pub count: u32,
    pub seed: u32,
    pub origin: WorldPosition,
    pub previous_origin: WorldPosition,
    pub axis: Vec3,
}

#[derive(Clone, Debug, Default, PartialEq)]
pub struct Step {
    pub delta_sec: f32,
    pub spawns: Vec<SpawnBatch>,
}

/// The effects that play in a world.
#[derive(Clone, Debug, Default)]
pub struct Instances {
    pub by_entity: BTreeMap<Uuid, EffectInstance>,
    /// Every step of the frame being built, oldest first. A replay that catches up runs many ticks per drawn frame.
    pub frame_steps: Vec<Step>,
    pub frame: u64,
}

impl Instances {
    pub fn live_particle_count(&self) -> u64 {
        let instances = self.by_entity.values();
        instances.map(EffectInstance::live_particle_count).sum()
    }
    pub fn longest_lifetime_sec(&self) -> f32 {
        let instances = self.by_entity.values();
        let lifetimes = instances.map(EffectInstance::longest_lifetime_sec);
        lifetimes.fold(0.0, f32::max)
    }

    /// Spawns what is due in this time, and ends the effects whose entity and last particles are gone.
    pub fn advance(&mut self, delta_sec: f32, frame: u64) {
        if self.frame != frame {
            self.frame = frame;
            self.frame_steps.clear();
        }
        let mut step = Step {
            delta_sec: delta_sec.max(0.0),
            spawns: Vec::new(),
        };
        self.by_entity.retain(|_, instance| {
            instance.advance(step.delta_sec);
            step.spawns.extend(instance.spawns());
            instance.previous_origin = instance.origin;
            instance
                .detached_for_sec
                .is_none_or(|for_sec| for_sec < instance.longest_lifetime_sec())
        });
        self.frame_steps.push(step);
    }

    /// Takes the counts the GPU reports by render key; what it does not report has none.
    pub fn set_live_particle_counts(&mut self, counts: &HashMap<u64, u32>) {
        for state in self.states_mut() {
            state.live_particles = counts.get(&state.render_key).copied().unwrap_or(0);
        }
    }

    pub fn clear(&mut self) {
        self.by_entity.clear();
        self.frame_steps.clear();
    }

    fn states_mut(&mut self) -> impl Iterator<Item = &mut EmitterState> {
        let instances = self.by_entity.values_mut();
        instances.flat_map(|instance| &mut instance.states)
    }
}

/// An entity that plays an effect, as it is in this tick.
#[derive(Clone, Debug)]
pub struct Source {
    pub entity: Uuid,
    pub effect_path: Option<ParticleEffectPath>,
    pub origin: WorldPosition,
    /// Changes when it jumps to a place without passing what lies between.
    pub teleport_serial: u32,
    pub axis: Vec3,
    pub emitting: bool,
    pub playback: ParticlePlayback,
    pub requested_bursts: u32,
    pub played_sec: f32,
}

impl Source {
    pub fn new(entity: Uuid) -> Self {
        Self {
            entity,
            effect_path: None,
            origin: WorldPosition::default(),
            teleport_serial: 0,
            axis: Vec3::NEG_Z,
            emitting: true,
            playback: ParticlePlayback::Continuous,
            requested_bursts: 0,
            played_sec: 0.0,
        }
    }
}

/// An effect with an end that is still going.
struct Playing {
    effect: Arc<Effect>,
    entity: Uuid,
    played_sec: f32,
}

#[derive(Default)]
pub struct Simulation {
    pub effects: EffectLibrary,
    render_key_total: u64,
    /// Those whose `max_instances` was reached, to say it only once.
    overfull_effects: BTreeSet<String>,
    /// Those that were to end and do not, likewise.
    endless_effects: BTreeSet<String>,
}

impl Simulation {
    /// Makes the instances follow their entities; an instance without one is detached. Returns the entities whose
    /// effect is over: it has played once, or too many play.
    pub fn step(
        &mut self,
        instances: &mut Instances,
        sources: &mut [Source],
        files: &dyn Files,
        tick_sec: f32,
        paused: bool,
    ) -> BTreeSet<Uuid> {
        let followed: BTreeSet<Uuid> = sources.iter().map(|source| source.entity).collect();
        for (entity, instance) in &mut instances.by_entity {
            if !followed.contains(entity) {
                instance.detached_for_sec.get_or_insert(0.0);
            }
        }
        let mut ended = BTreeSet::new();
        let mut playing = Vec::new();
        for source in sources {
            let instance = self.follow_source(instances, source, files);
            if source.playback == ParticlePlayback::Continuous || paused {
                continue;
            }
            let Some(effect) = instance.effect.clone() else {
                ended.insert(source.entity);
                continue;
            };
            let emission_end_sec = instance.emission_end_sec();
            if source.playback == ParticlePlayback::Repeat {
                if source.played_sec >= emission_end_sec + instance.longest_lifetime_sec() {
                    instance.restart();
                    source.played_sec = 0.0;
                }
            } else if source.played_sec >= emission_end_sec {
                ended.insert(source.entity);
                continue;
            }
            playing.push(Playing {
                effect,
                entity: source.entity,
                played_sec: source.played_sec,
            });
            source.played_sec += tick_sec;
        }
        ended.extend(self.oldest_of_too_many(playing));
        self.remove_oldest_fading(instances);
        ended
    }

    fn follow_source<'a>(
        &mut self,
        instances: &'a mut Instances,
        source: &mut Source,
        files: &dyn Files,
    ) -> &'a mut EffectInstance {
        let mut is_new = false;
        let instance = instances.by_entity.entry(source.entity).or_insert_with(|| {
            is_new = true;
            EffectInstance::new(source)
        });
        if instance.effect_path != source.effect_path {
            is_new = true;
            *instance = EffectInstance::new(source);
        }
        // Its last particles were still there when the entity began to play it again.
        let has_come_back = instance.detached_for_sec.take().is_some();
        if has_come_back || instance.teleport_serial != source.teleport_serial {
            instance.teleport_serial = source.teleport_serial;
            instance.previous_origin = source.origin;
        }
        instance.emitting = source.emitting;
        instance.playback = source.playback;
        instance.origin = source.origin;
        instance.axis = source.axis;
        if has_come_back && source.playback != ParticlePlayback::Continuous {
            is_new = true;
            instance.restart();
        }
        let has_restarted = self.use_current_effect(instance, files);
        if is_new || has_restarted {
            source.played_sec = 0.0;
            if let Some(effect) = &instance.effect
                && let Err(error) = effect.check_playback(source.playback)
                && self.endless_effects.insert(effect.path.clone())
            {
                log::warn!("{error}");
            }
        }
        if source.emitting && instance.effect.is_some() {
            instance.pending_bursts = instance
                .pending_bursts
                .saturating_add(source.requested_bursts);
        }
        instance
    }

    /// Whether the instance started over because its effect changed.
    fn use_current_effect(&mut self, instance: &mut EffectInstance, files: &dyn Files) -> bool {
        let path = instance.effect_path.as_ref();
        let Some(current) = path.and_then(|path| self.effects.get_or_load(path.as_str(), files))
        else {
            return false;
        };
        let has_changed = match &instance.effect {
            Some(old) if Arc::ptr_eq(old, &current) => return false,
            old => old.is_some(),
        };
        let states = current.emitters.iter();
        instance.states = states
            .map(|_| EmitterState::new(self.next_render_key()))
            .collect();
        instance.effect = Some(current);
        if has_changed {
            instance.restart();
        }
        has_changed
    }

    fn next_render_key(&mut self) -> u64 {
        self.render_key_total += 1;
        self.render_key_total
    }

    fn oldest_of_too_many(&mut self, mut playing: Vec<Playing>) -> Vec<Uuid> {
        let mut ended = Vec::new();
        playing.sort_by(|left, right| {
            let by_path = left.effect.path.cmp(&right.effect.path);
            let oldest_first = right.played_sec.total_cmp(&left.played_sec);
            let by_entity = left.entity.cmp(&right.entity);
            by_path.then(oldest_first).then(by_entity)
        });
        for same in playing.chunk_by(|left, right| left.effect.path == right.effect.path) {
            let effect = &same[0].effect;
            let too_many = same.len().saturating_sub(effect.max_instances as usize);
            ended.extend(same[..too_many].iter().map(|oldest| oldest.entity));
            if too_many > 0 {
                self.warn_of_too_many(effect);
            }
        }
        ended
    }

    /// Those that emitted all they have, such as every single burst, and whose last particles still fly.
    fn remove_oldest_fading(&mut self, instances: &mut Instances) {
        let mut by_effect: BTreeMap<&str, Vec<&EffectInstance>> = BTreeMap::new();
        for instance in instances.by_entity.values() {
            if let Some(effect) = &instance.effect
                && instance.is_detached()
                && instance.playback != ParticlePlayback::Continuous
            {
                by_effect.entry(&effect.path).or_default().push(instance);
            }
        }
        let mut removed = Vec::new();
        for mut same in by_effect.into_values() {
            let effect = same[0].effect.as_ref().expect("only those with one");
            let too_many = same.len().saturating_sub(effect.max_instances as usize);
            if too_many > 0 {
                self.warn_of_too_many(effect);
                same.sort_by(|left, right| right.age_sec.total_cmp(&left.age_sec));
                removed.extend(same[..too_many].iter().map(|oldest| oldest.entity));
            }
        }
        for entity in removed {
            instances.by_entity.remove(&entity);
        }
    }

    fn warn_of_too_many(&mut self, effect: &Effect) {
        if self.overfull_effects.insert(effect.path.clone()) {
            log::warn!(
                "{}: more than max_instances {} effects with an end at a time; the oldest end early",
                effect.path,
                effect.max_instances
            );
        }
    }

    /// Changes an effect while it plays: running instances keep their particles as long as the emitters stay the same
    /// ones, and start over otherwise. A changed file always starts over (`effects.set_json`).
    pub fn edit_effect(
        &mut self,
        instances: &mut Instances,
        path: &str,
        root: &Json,
    ) -> Result<()> {
        self.effects.set_json(path, root)?;
        let Some(current) = self.effects.find(path) else {
            return Ok(());
        };
        for instance in instances.by_entity.values_mut() {
            if instance
                .effect_path
                .as_ref()
                .is_some_and(|own| own.as_str() == path)
                && has_same_emitters(instance.emitters(), &current.emitters)
            {
                instance.effect = Some(current.clone());
            }
        }
        Ok(())
    }

    /// For instances put back from a snapshot: the particles on the GPU are from another moment, so none is kept.
    pub fn drop_drawn_particles(&mut self, instances: &mut Instances) {
        for state in instances.states_mut() {
            state.render_key = self.next_render_key();
            state.live_particles = 0;
        }
        instances.frame_steps.clear();
    }

    pub fn inspect(&self, instances: &Instances) -> Json {
        let playing = instances.by_entity.values().map(EffectInstance::inspect);
        let steps = instances.frame_steps.iter();
        json_object! {
            "live_particles": instances.live_particle_count(),
            "frame_delta_sec": steps.map(|step| step.delta_sec).sum::<f32>(),
            "instances": playing.collect::<Vec<_>>(),
            "effects": self.effects.inspect(),
        }
    }
}

/// Whether the emitters keep their particle slots on the GPU, so an edit does not have to start them over.
fn has_same_emitters(old: &[Emitter], new: &[Emitter]) -> bool {
    let slots = |emitter: &Emitter| (emitter.max_particles, emitter.render.kind());
    old.len() == new.len()
        && old
            .iter()
            .zip(new)
            .all(|(old, new)| old.name == new.name && slots(old) == slots(new))
}

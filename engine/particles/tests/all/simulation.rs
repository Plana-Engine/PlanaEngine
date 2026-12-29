use std::collections::HashMap;

use plana_core::files::MemoryFiles;
use plana_core::json::Json;
use plana_core::logging::capture;
use plana_core::math::{Vec3, WorldPosition};
use plana_core::particle_playback::ParticlePlayback;
use plana_core::uuid::Uuid;
use plana_particles::simulation::{EffectInstance, Source, SpawnBatch};
use plana_particles::{Instances, Simulation};

use crate::{json, one_emitter};

const TICK_SEC: f32 = 1.0 / 60.0;
const PATH: &str = "engine://particles/test.particle.json";

/// Plays effects for a few entities, as the systems of a world do.
#[derive(Default)]
struct Stage {
    simulation: Simulation,
    instances: Instances,
    sources: Vec<Source>,
    files: MemoryFiles,
    frame: u64,
}

impl Stage {
    fn playing(effect: &Json) -> Self {
        let mut stage = Self::default();
        stage.load(effect);
        stage
    }
    fn load(&mut self, effect: &Json) {
        let loaded = self.simulation.effects.set_json(PATH, effect);
        loaded.unwrap_or_else(|error| panic!("{}", error.message));
    }
    fn add(&mut self, playback: ParticlePlayback) -> Uuid {
        let entity = Uuid::new_random();
        self.sources.push(Source {
            effect_path: Some(plana_core::asset_path::ParticleEffectPath::from_text(PATH)),
            playback,
            ..Source::new(entity)
        });
        entity
    }
    fn is_alive(&self, entity: Uuid) -> bool {
        self.sources.iter().any(|source| source.entity == entity)
    }
    fn advance(&mut self, frames: u32) {
        self.advance_by(frames, TICK_SEC);
    }
    fn advance_by(&mut self, frames: u32, frame_sec: f32) {
        for _ in 0..frames {
            let ended = self.simulation.step(
                &mut self.instances,
                &mut self.sources,
                &self.files,
                frame_sec,
                frame_sec == 0.0,
            );
            self.sources
                .retain(|source| !ended.contains(&source.entity));
            for source in &mut self.sources {
                source.requested_bursts = 0;
            }
            self.frame += 1;
            self.instances.advance(frame_sec, self.frame);
        }
    }
    fn only(&self) -> &EffectInstance {
        assert_eq!(self.instances.by_entity.len(), 1);
        self.instances
            .by_entity
            .values()
            .next()
            .expect("one is there")
    }
    /// What the last step started.
    fn spawns(&self) -> &[SpawnBatch] {
        let step = self.instances.frame_steps.last();
        &step.expect("a step was taken").spawns
    }
    fn spawned_counts(&self) -> Vec<u64> {
        let states = self.only().states.iter();
        states.map(|state| state.spawned_total).collect()
    }
}

fn burst_only() -> Json {
    one_emitter(
        r#"{"spawn": {"burst_count": 12}, "init": [{"type": "Lifetime", "sec": 0.5}, {"type": "Size", "m": 0.2}]}"#,
    )
}

#[test]
fn continuous_emission_follows_the_rate_in_game_time() {
    let mut stage = Stage::playing(&one_emitter(
        r#"{"spawn": {"rate_per_sec": 30.0}, "init": [{"type": "Lifetime", "sec": 10.0}]}"#,
    ));
    stage.add(ParticlePlayback::Continuous);
    stage.advance(60);
    assert_eq!(stage.only().spawned_total(), 30);
    stage.advance_by(60, TICK_SEC * 0.5);
    assert_eq!(stage.only().spawned_total(), 45);
    stage.advance_by(10, 0.0);
    assert_eq!(stage.only().spawned_total(), 45);
    stage.sources[0].emitting = false;
    stage.advance(30);
    assert_eq!(stage.only().spawned_total(), 45);

    let key = stage.only().states[0].render_key;
    stage
        .instances
        .set_live_particle_counts(&HashMap::from([(key, 17), (key + 1, 4)]));
    assert_eq!(stage.instances.live_particle_count(), 17);
    let shown = stage.simulation.inspect(&stage.instances);
    let instance = &shown["instances"].elements()[0];
    assert_eq!(instance["live_particles"], Json::from(17));
    assert_eq!(instance["spawned_total"], Json::from(45));
    let effect = &shown["effects"].elements()[0];
    assert_eq!(effect["emitters"], json(r#"["burst"]"#));
    stage.instances.set_live_particle_counts(&HashMap::new());
    assert_eq!(stage.instances.live_particle_count(), 0);
}

#[test]
fn a_burst_interval_repeats_the_burst_while_the_effect_emits() {
    let mut stage = Stage::playing(&one_emitter(
        r#"{"spawn": {"burst_count": 5, "burst_interval_sec": 0.5, "duration_sec": 1.0},
            "init": [{"type": "Lifetime", "sec": 0.25}]}"#,
    ));
    stage.add(ParticlePlayback::Continuous);
    for (frames, expected) in [(1, 5), (1, 5), (4, 15)] {
        stage.advance_by(frames, 0.25);
        assert_eq!(stage.only().spawned_total(), expected);
    }
    stage.sources[0].emitting = false;
    stage.advance_by(4, 0.25);
    assert_eq!(stage.only().spawned_total(), 15);
    stage.sources.clear();
    stage.advance_by(1, 0.25);
    assert!(stage.instances.by_entity.is_empty());

    let once = stage.add(ParticlePlayback::Once);
    stage.advance_by(3, 0.25);
    assert_eq!(stage.only().spawned_total(), 10);
    stage.advance_by(2, 0.25);
    assert!(!stage.is_alive(once));
    assert_eq!(stage.instances.by_entity.len(), 1);
    stage.advance_by(1, 0.25);
    assert!(stage.instances.by_entity.is_empty());
}

#[test]
fn bursts_due_over_a_long_frame_start_at_once_at_most_the_emitters_capacity() {
    let init = r#""init": [{"type": "Lifetime", "sec": 0.25}]"#;
    let mut stage = Stage::playing(&one_emitter(&format!(
        r#"{{"spawn": {{"burst_count": 5, "burst_interval_sec": 0.5}}, {init}}}"#
    )));
    stage.add(ParticlePlayback::Continuous);
    stage.advance_by(1, 10.0);
    assert_eq!(stage.only().spawned_total(), 5);
    stage.advance_by(1, 10.0);
    assert_eq!(stage.only().spawned_total(), 105);

    let mut tiny = Stage::playing(&one_emitter(&format!(
        r#"{{"spawn": {{"burst_count": 1, "burst_interval_sec": 1e-9}}, {init}}}"#
    )));
    tiny.add(ParticlePlayback::Continuous);
    tiny.advance_by(1, 0.25);
    assert_eq!(tiny.only().spawned_total(), 1);
    tiny.advance_by(2, 0.25);
    assert_eq!(tiny.only().spawned_total(), 1 + 2 * 256);
}

#[test]
fn more_requested_particles_than_a_count_holds_do_not_wrap() {
    let mut stage = Stage::playing(&one_emitter(r#"{"spawn": {"burst_count": 4000000000}}"#));
    stage.add(ParticlePlayback::Continuous);
    stage.sources[0].requested_bursts = 3;
    stage.advance(1);
    assert_eq!(stage.spawns()[0].count, u32::MAX);
}

#[test]
fn a_once_effect_starts_at_its_entitys_place_along_its_forward() {
    let mut stage = Stage::playing(&burst_only());
    let once = stage.add(ParticlePlayback::Once);
    let origin = WorldPosition {
        x: 10.0,
        y: 2.0,
        z: -3.0,
    };
    stage.sources[0].origin = origin;
    stage.sources[0].axis = Vec3::new(1.0, 0.0, 0.0);
    stage.advance(1);
    let [spawn] = stage.spawns() else {
        panic!("one emitter spawned");
    };
    assert_eq!(spawn.count, 12);
    assert_eq!(spawn.origin, origin);
    assert_eq!(spawn.axis.x, 1.0);
    stage.advance(1);
    assert!(!stage.is_alive(once));
    assert_eq!(stage.spawns(), []);

    let missing = stage.add(ParticlePlayback::Once);
    stage.sources[0].effect_path = Some(plana_core::asset_path::ParticleEffectPath::from_text(
        "engine://particles/missing.particle.json",
    ));
    stage.advance(1);
    assert!(!stage.is_alive(missing));
    assert_eq!(stage.simulation.effects.inspect().elements().len(), 2);
    stage.advance(30);
    assert!(stage.instances.by_entity.is_empty());
}

#[test]
fn a_once_effect_emits_for_its_duration() {
    let mut stage = Stage::playing(&one_emitter(
        r#"{"spawn": {"rate_per_sec": 60.0, "duration_sec": 0.5}, "init": [{"type": "Lifetime", "sec": 0.25}]}"#,
    ));
    let once = stage.add(ParticlePlayback::Once);
    stage.advance(20);
    assert!(stage.is_alive(once));
    assert!(stage.only().spawned_total() >= 19);
    stage.advance(20); // past 0.5 s: no more spawns, the entity is gone, its particles finish
    assert!(!stage.is_alive(once));
    assert!((29..=31).contains(&stage.only().spawned_total()));
    stage.advance(20); // past 0.5 s + 0.25 s
    assert!(stage.instances.by_entity.is_empty());
}

#[test]
fn a_delayed_emitter_starts_later_and_keeps_its_once_effect_playing() {
    let mut stage = Stage::playing(&json(
        r#"{"schema_version": 1, "emitters": [
            {"name": "burst", "spawn": {"burst_count": 3},
             "init": [{"type": "Lifetime", "sec": 0.25}], "render": {"type": "Sprite"}},
            {"name": "late_burst", "spawn": {"burst_count": 5, "delay_sec": 0.5},
             "init": [{"type": "Lifetime", "sec": 0.25}], "render": {"type": "Sprite"}},
            {"name": "late_stream", "spawn": {"rate_per_sec": 60.0, "duration_sec": 0.25, "delay_sec": 0.5},
             "init": [{"type": "Lifetime", "sec": 0.25}], "render": {"type": "Sprite"}}]}"#,
    ));
    let once = stage.add(ParticlePlayback::Once);
    stage.advance(28);
    assert!(stage.is_alive(once));
    assert_eq!(stage.spawned_counts(), [3, 0, 0]);
    stage.advance(6);
    assert_eq!(stage.spawned_counts()[1], 5);
    assert!(stage.spawned_counts()[2] >= 2);
    stage.advance(18);
    assert!(!stage.is_alive(once));
    assert!((14..=16).contains(&stage.spawned_counts()[2]));
}

#[test]
fn one_once_effect_over_max_instances_ends_the_oldest() {
    let mut effect = one_emitter(
        r#"{"spawn": {"rate_per_sec": 60.0, "duration_sec": 1.0}, "init": [{"type": "Lifetime", "sec": 0.25}]}"#,
    );
    effect.set("max_instances", 2);
    let mut stage = Stage::playing(&effect);
    let first = stage.add(ParticlePlayback::Once);
    stage.advance(1);
    let second = stage.add(ParticlePlayback::Once);
    stage.advance(1);
    assert!(stage.is_alive(first));
    let third = stage.add(ParticlePlayback::Once);
    stage.advance(1);
    assert!(!stage.is_alive(first));
    assert!(stage.is_alive(second) && stage.is_alive(third));
    assert_eq!(stage.instances.by_entity.len(), 3);
    let kept = stage.add(ParticlePlayback::Continuous);
    stage.advance(1);
    assert!(stage.is_alive(second) && stage.is_alive(third) && stage.is_alive(kept));
}

#[test]
fn pauses_reloads_and_destroyed_effect_entities() {
    let mut effect = burst_only();
    let set = |effect: &mut Json, key: &str, value: Json| match &mut effect["emitters"] {
        Json::Array(emitters) => emitters[0].set(key, value),
        _ => panic!("a list"),
    };
    let mut stage = Stage::playing(&effect);
    stage.add(ParticlePlayback::Continuous);
    stage.sources[0].requested_bursts = 2;
    stage.advance(1);
    let first = stage.spawns()[0].clone();
    assert_eq!(first.count, 24);

    stage.sources[0].requested_bursts = 1;
    stage.advance_by(1, 0.0);
    assert_eq!(stage.spawns(), []);
    stage.advance(1);
    let second = stage.spawns()[0].clone();
    assert_eq!(second.count, 12);
    assert_ne!(second.seed, first.seed);

    set(
        &mut effect,
        "update",
        json(r#"[{"type": "Drag", "per_sec": 3.0}]"#),
    );
    stage.load(&effect);
    stage.advance(1);
    let reloaded = stage.only();
    assert_eq!(reloaded.emitters()[0].drag.per_sec, 3.0);
    let reloaded_key = reloaded.states[0].render_key;
    assert_ne!(reloaded_key, first.render_key);
    assert_eq!(reloaded.spawned_total(), 0);
    assert_eq!(reloaded.age_sec, TICK_SEC);
    set(&mut effect, "name", Json::from("renamed"));
    stage.load(&effect);
    stage.advance(1);
    assert_ne!(stage.only().states[0].render_key, reloaded_key);

    stage.sources.clear();
    stage.advance(1);
    assert!(stage.only().is_detached());
    stage.advance(40);
    assert!(stage.instances.by_entity.is_empty());
}

#[test]
fn an_edited_effect_keeps_its_particles_while_its_emitters_stay_the_same_ones() {
    let stream = |rate: u32, max: u32| {
        one_emitter(&format!(
            r#"{{"max_particles": {max}, "spawn": {{"rate_per_sec": {rate}}}}}"#
        ))
    };
    let mut stage = Stage::playing(&stream(60, 64));
    stage.add(ParticlePlayback::Continuous);
    stage.advance(5);
    let key = stage.only().states[0].render_key;
    let mut edit = |effect: &Json| {
        stage
            .simulation
            .edit_effect(&mut stage.instances, PATH, effect)
            .map(|()| {
                stage.advance(1);
                let instance = stage.only();
                (instance.states[0].render_key, instance.spawned_total())
            })
    };
    let (kept, spawned) = edit(&stream(120, 64)).expect("it is valid");
    assert_eq!((kept, spawned), (key, 7));
    assert!(edit(&stream(120, 0)).is_err());
    let (restarted, spawned) = edit(&stream(120, 32)).expect("it is valid");
    assert_ne!(restarted, key);
    assert_eq!(spawned, 2);
}

#[test]
fn a_frame_keeps_every_step_taken_for_it() {
    let mut stage = Stage::playing(&one_emitter(
        r#"{"spawn": {"rate_per_sec": 120.0}, "init": [{"type": "Lifetime", "sec": 0.5}]}"#,
    ));
    stage.add(ParticlePlayback::Continuous);
    stage.advance(1);
    let playing = &mut stage.instances;
    let frame = playing.frame + 1;
    for _ in 0..3 {
        playing.advance(TICK_SEC, frame);
    }
    assert_eq!(playing.frame_steps.len(), 3);
    let mut seeds = Vec::new();
    for step in &playing.frame_steps {
        assert_eq!(step.delta_sec, TICK_SEC);
        assert_eq!(step.spawns.len(), 1);
        assert_eq!(step.spawns[0].count, 2);
        seeds.push(step.spawns[0].seed);
    }
    seeds.sort_unstable();
    seeds.dedup();
    assert_eq!(seeds.len(), 3);
    playing.advance(TICK_SEC, frame + 1);
    assert_eq!(playing.frame_steps.len(), 1);
}

#[test]
fn instances_put_back_from_a_snapshot_leave_the_drawn_particles_behind() {
    let mut stage = Stage::playing(&one_emitter(
        r#"{"spawn": {"rate_per_sec": 100.0}, "init": [{"type": "Lifetime", "sec": 0.5}]}"#,
    ));
    stage.add(ParticlePlayback::Continuous);
    stage.advance(3);
    assert_eq!(stage.instances.longest_lifetime_sec(), 0.5);
    let before = stage.only().states[0].clone();
    let mut untouched = stage.instances.clone();
    stage.simulation.drop_drawn_particles(&mut stage.instances);
    assert_eq!(
        stage.instances.frame_steps,
        [] as [plana_particles::simulation::Step; 0]
    );
    let after = &stage.only().states[0];
    assert_ne!(after.render_key, before.render_key);
    assert_eq!(after.spawned_total, before.spawned_total);
    for frame in 10..20 {
        untouched.advance(TICK_SEC, frame);
        stage.instances.advance(TICK_SEC, frame);
        let count = |instances: &Instances| instances.frame_steps[0].spawns[0].count;
        assert_eq!(count(&stage.instances), count(&untouched));
    }
}

#[test]
fn an_effect_played_again_spawns_the_same_particles() {
    fn play(stage: &mut Stage) -> Vec<(u32, u32)> {
        let mut spawns = Vec::new();
        for _ in 0..6 {
            stage.advance(1);
            spawns.extend(stage.spawns().iter().map(|spawn| (spawn.count, spawn.seed)));
        }
        spawns
    }
    let effect = one_emitter(
        r#"{"spawn": {"rate_per_sec": 90.0}, "init": [{"type": "Lifetime", "sec": 0.5}]}"#,
    );
    let mut stage = Stage::playing(&effect);
    stage.add(ParticlePlayback::Continuous);
    let first = play(&mut stage);
    assert_eq!(first[0].0, 1);
    stage.load(&effect);
    assert_eq!(play(&mut stage), first);
    stage.instances.clear();
    assert_eq!(play(&mut stage), first);
}

#[test]
fn a_repeat_effect_plays_again_the_same_way_after_its_last_particle() {
    let mut stage = Stage::playing(&burst_only());
    let entity = stage.add(ParticlePlayback::Repeat);
    stage.advance(1);
    let first = stage.spawns().to_vec();
    assert_eq!(first[0].count, 12);
    let mut frames_to_repeat = 0;
    loop {
        stage.advance(1);
        frames_to_repeat += 1;
        assert!(stage.is_alive(entity));
        assert!(frames_to_repeat < 60);
        if !stage.spawns().is_empty() {
            break;
        }
    }
    assert!((30..=31).contains(&frames_to_repeat), "{frames_to_repeat}");
    assert_eq!(stage.spawns(), first);
}

#[test]
fn a_hidden_effect_emits_nothing_not_even_its_burst() {
    for playback in [ParticlePlayback::Once, ParticlePlayback::Repeat] {
        let mut stage = Stage::playing(&burst_only());
        stage.add(playback);
        stage.sources[0].emitting = false;
        stage.advance(1);
        assert_eq!(stage.only().spawned_total(), 0);
        stage.advance(20);
        assert_eq!(stage.only().spawned_total(), 0);
    }
}

#[test]
fn a_delayed_burst_that_repeats_comes_once_when_the_delay_is_over() {
    for delay_sec in [0.1, 0.15, 0.2, 0.25] {
        let mut stage = Stage::playing(&one_emitter(&format!(
            r#"{{"spawn": {{"burst_count": 5, "burst_interval_sec": 0.25, "duration_sec": 1.0, "delay_sec": {delay_sec}}},
                "init": [{{"type": "Lifetime", "sec": 2.0}}]}}"#
        )));
        stage.add(ParticlePlayback::Once);
        stage.advance(19);
        assert_eq!(stage.spawned_counts(), [5], "after {delay_sec} s");
    }
}

#[test]
fn a_once_effect_without_an_end_is_told() {
    let effect = one_emitter(
        r#"{"spawn": {"rate_per_sec": 30.0}, "init": [{"type": "Lifetime", "sec": 1.0}]}"#,
    );
    let warnings_of = |playback| {
        let ((), logs) = capture(|| {
            let mut stage = Stage::playing(&effect);
            stage.add(playback);
            stage.add(playback);
            stage.advance(30);
        });
        logs.into_iter()
            .filter(|(_, text)| text.contains(PATH) && text.contains("duration_sec"))
            .count()
    };
    assert_eq!(warnings_of(ParticlePlayback::Once), 1);
    assert_eq!(warnings_of(ParticlePlayback::Repeat), 1);
    assert_eq!(warnings_of(ParticlePlayback::Continuous), 0);
}

#[test]
fn particles_fill_the_path_of_an_effect_but_not_a_jump_or_a_way_without_them() {
    let mut stage = Stage::playing(&one_emitter(
        r#"{"spawn": {"rate_per_sec": 120.0}, "init": [{"type": "Lifetime", "sec": 5.0}]}"#,
    ));
    stage.add(ParticlePlayback::Continuous);
    let place = |x| WorldPosition::new(x, 0.0, 0.0);
    let way = |stage: &Stage| {
        let [spawn] = stage.spawns() else {
            panic!("{:?}", stage.spawns())
        };
        [spawn.previous_origin.x, spawn.origin.x]
    };
    stage.advance(2);
    stage.sources[0].origin = place(1.0);
    stage.advance(1);
    assert_eq!(way(&stage), [0.0, 1.0]);

    stage.sources[0].origin = place(10.0);
    stage.sources[0].teleport_serial += 1;
    stage.advance(1);
    assert_eq!(way(&stage), [10.0, 10.0]);

    stage.sources[0].emitting = false;
    stage.advance(1);
    stage.sources[0].origin = place(20.0);
    stage.advance(1);
    stage.sources[0].emitting = true;
    stage.advance(1);
    assert_eq!(way(&stage), [20.0, 20.0]);

    let source = stage.sources.remove(0);
    stage.advance(1);
    stage.sources.push(Source {
        origin: place(30.0),
        ..source
    });
    stage.advance(1);
    assert_eq!(way(&stage), [30.0, 30.0]);
}

#[test]
fn an_entity_can_play_an_effect_again_while_its_last_particles_are_still_there() {
    let mut stage = Stage::playing(&burst_only());
    let once = stage.add(ParticlePlayback::Once);
    let again = stage.sources[0].clone();
    stage.advance(2);
    assert!(!stage.is_alive(once));
    stage.advance(1);
    assert!(stage.only().is_detached());
    stage.sources.push(again);
    stage.advance(1);
    assert_eq!(stage.spawns()[0].count, 12);
}

#[test]
fn max_instances_counts_effects_that_are_one_burst() {
    let mut effect = one_emitter(
        r#"{"spawn": {"burst_count": 12}, "init": [{"type": "Lifetime", "sec": 0.5}]}"#,
    );
    effect.set("max_instances", 2);
    let mut stage = Stage::playing(&effect);
    for _ in 0..5 {
        stage.add(ParticlePlayback::Once);
        stage.advance(1);
    }
    let newest = stage.add(ParticlePlayback::Once);
    stage.advance(2);
    let shown = &stage.instances.by_entity;
    assert_eq!(shown.len(), 2);
    assert!(shown.contains_key(&newest));
}

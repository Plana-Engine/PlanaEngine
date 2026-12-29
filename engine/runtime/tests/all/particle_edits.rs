//! A particle effect that is open by itself: how it is shown, and what happens to changes that are not saved.

use plana_core::error::Result;
use plana_core::files::Files;
use plana_core::json::Json;
use plana_core::json_object;
use plana_particles::simulation::EffectInstance;
use plana_render_extract::ParticleInstances;
use plana_world::components::{GlobalTransform, ParticleEffect, ParticlePlayback, Transform};
use plana_world::entity::EntityId;
use plana_world::world_systems::choose_active_camera;

use crate::arena::{ARENA, ArenaGame, Disk, Play, write};
use crate::preview_stages::add_stage_prefabs;

const SPARKS: &str = "game://particles/sparks.particle.json";

fn list<const N: usize>(values: [Json; N]) -> Json {
    Json::from(values.to_vec())
}

/// Sparks that fly up in a cone, and smoke.
fn sparks(rate_per_sec: f64, half_angle_deg: f64) -> Json {
    let sparks = json_object! {
        "name": "sparks", "max_particles": 64,
        "spawn": json_object! { "rate_per_sec": rate_per_sec },
        "init": list([
            json_object! { "type": "Lifetime", "sec": 0.5 },
            json_object! { "type": "ConeVelocity", "half_angle_deg": half_angle_deg, "speed_mps": 2.0 },
            json_object! { "type": "Size", "m": 0.2 },
        ]),
        "update": list([json_object! {
            "type": "Acceleration",
            "mps2": list([Json::from(0.0), Json::from(-9.81), Json::from(0.0)]),
        }]),
        "render": json_object! { "type": "Sprite", "blend_mode": "Additive", "emissive_nits": 500.0 },
    };
    let smoke = json_object! {
        "name": "smoke",
        "spawn": json_object! { "rate_per_sec": 10.0 },
        "init": list([
            json_object! { "type": "Lifetime", "sec": 1.0 },
            json_object! { "type": "Size", "m": 0.3 },
        ]),
        "render": json_object! { "type": "Sprite" },
    };
    json_object! { "schema_version": 1, "emitters": list([sparks, smoke]) }
}

fn write_sparks(disk: &Disk, effect: &Json) {
    write(&disk.game(), "particles/sparks.particle.json", effect);
}
fn start() -> Play {
    let disk = Disk::new();
    add_stage_prefabs(&disk);
    write_sparks(&disk, &sparks(60.0, 20.0));
    let mut play = Play::on(disk, |config| config.hot_reload = true);
    play.load_scene(SPARKS).unwrap();
    play
}

impl Play {
    fn shown_effect(&self) -> EntityId {
        let effects = self.world.query::<(EntityId, &ParticleEffect)>();
        effects.first().expect("the stage plays the effect").0
    }
    fn playing(&self) -> &EffectInstance {
        let instances = self.world.resource::<ParticleInstances>().unwrap();
        let mut instances = instances.by_entity.values();
        let playing = instances.next().expect("the effect plays");
        assert!(instances.next().is_none());
        playing
    }
    fn rate(&self) -> f32 {
        self.playing().emitters()[0].spawn.rate_per_sec
    }
    fn patch_sparks(&mut self, change: Json) -> Result<()> {
        let emitters = json_object! { "sparks": change };
        self.patch_effect(SPARKS, &json_object! { "emitters": emitters })
    }
    fn set_rate(&mut self, rate_per_sec: f64) {
        self.patch_sparks(json_object! { "spawn": json_object! { "rate_per_sec": rate_per_sec } })
            .unwrap();
    }
    fn is_unsaved(&self) -> bool {
        self.read_effect(SPARKS).unwrap().is_unsaved
    }
    fn sparks_in_file(&self) -> Json {
        self.files().read_json(SPARKS).unwrap()
    }
}

/// Sparks with 120 particles a second, which the file does not have.
fn start_with_change() -> Play {
    let mut play = start();
    play.frames(5);
    play.set_rate(120.0);
    play.frames(1);
    play
}

#[test]
fn an_effect_opens_by_itself_and_plays_toward_up() {
    let mut play = start();
    assert_eq!(play.find_open_effect(), Some(SPARKS));
    assert_eq!(play.world.scene_name, "sparks");
    let shown = play.shown_effect();
    assert!(play.world.is_spawned_at_runtime(shown));
    let effect = play.world.expect::<ParticleEffect>(shown);
    assert_eq!(effect.playback, ParticlePlayback::Continuous);
    let up = play.world.expect::<GlobalTransform>(shown).forward().y;
    assert!((up - 1.0).abs() < 1e-5);
    let camera = choose_active_camera(&play.world).entity.unwrap();
    assert!(play.world.is_spawned_at_runtime(camera));
    play.frames(5);
    assert!(play.playing().spawned_total() > 0);
}

#[test]
fn what_is_thrown_up_starts_on_the_floor_and_what_falls_hangs_above_it() {
    let mut play = start();
    let mut height_with_cone = |half_angle_deg| {
        write_sparks(&play.disk, &sparks(60.0, half_angle_deg));
        play.load_scene(SPARKS).unwrap();
        let shown = play.shown_effect();
        play.world.expect::<Transform>(shown).position.y
    };
    assert_eq!(height_with_cone(20.0), 0.0);
    assert!(height_with_cone(180.0) > 1.0);
}

#[test]
fn a_broken_effect_is_refused_and_the_open_one_stays() {
    let mut play = start();
    write_sparks(&play.disk, &sparks(-1.0, 20.0));
    let refused = play.load_scene(SPARKS).unwrap_err();
    assert!(refused.message.contains("rate_per_sec"), "{refused:?}");
    assert_eq!(play.find_open_effect(), Some(SPARKS));
    play.frames(5);
    assert_eq!(play.rate(), 60.0);
}

#[test]
fn a_change_reaches_the_playing_effect_and_not_the_file() {
    let mut play = start();
    play.frames(5);
    let render_key = play.playing().states[0].render_key;
    let size = json_object! { "Size": json_object! { "m": 0.4 } };
    let spawn = json_object! { "rate_per_sec": 120.0 };
    play.patch_sparks(json_object! { "spawn": spawn, "init": size })
        .unwrap();
    let emitter = &play.playing().emitters()[0];
    assert_eq!(emitter.spawn.rate_per_sec, 120.0);
    assert_eq!(emitter.size.m.max, 0.4);
    assert_eq!(emitter.cone_velocity.speed_mps.max, 2.0);
    play.frames(1);
    assert_eq!(play.playing().states[0].render_key, render_key);
    assert_eq!(play.sparks_in_file(), sparks(60.0, 20.0));
    assert!(play.is_unsaved());
}

#[test]
fn taking_back_an_older_edit_keeps_the_newer_ones() {
    let mut play = start();
    let before = play.read_effect(SPARKS).unwrap().root;
    play.set_rate(120.0);
    let after = play.read_effect(SPARKS).unwrap().root;
    play.patch_sparks(json_object! { "max_particles": 32 })
        .unwrap();
    play.revert_effect_edit(SPARKS, &before, &after).unwrap();
    play.frames(1);
    assert_eq!(play.rate(), 60.0);
    assert_eq!(play.playing().emitters()[0].max_particles, 32);
}

#[test]
fn a_wrong_value_is_refused_and_changes_nothing() {
    let mut play = start_with_change();
    let refused = play.patch_sparks(json_object! { "max_particles": 0 });
    assert!(refused.unwrap_err().message.contains("max_particles"));
    let no_fog = json_object! { "emitters": json_object! { "fog": Json::Null } };
    let refused = play.patch_effect(SPARKS, &no_fog).unwrap_err();
    assert!(refused.message.contains("fog"));
    assert_eq!(play.playing().emitters()[0].max_particles, 64);
    assert_eq!(play.rate(), 120.0);
}

#[test]
fn unsaved_changes_outlive_stopping_a_fast_restart_and_a_game_swap() {
    let mut play = start_with_change();
    play.stop_play().unwrap();
    play.set_paused(false);
    play.frames(1);
    assert!(play.is_unsaved());
    assert_eq!(play.rate(), 120.0);

    let file = play.disk.folder.path().join("fast_restart.json");
    let file = file.to_str().unwrap();
    play.write_fast_restart(file).unwrap();
    play.reset_effect(SPARKS).unwrap();
    assert_eq!(play.load_fast_restart(file).unwrap(), [""; 0]);
    assert_eq!(play.find_open_effect(), Some(SPARKS));
    play.frames(1);
    assert_eq!(play.rate(), 120.0);
    assert!(play.is_unsaved());

    let dropped = play.swap_game(Some(Box::new(ArenaGame))).unwrap();
    assert!(dropped.is_empty(), "{dropped:?}");
    play.frames(1);
    assert_eq!(play.rate(), 120.0);
    assert!(play.is_unsaved());
}

#[test]
fn unsaved_changes_stay_when_the_effect_is_opened_again() {
    let mut play = start_with_change();
    for path in [SPARKS, ARENA, SPARKS] {
        play.load_scene(path).unwrap();
        play.frames(1);
        assert!(play.is_unsaved());
    }
    assert_eq!(play.rate(), 120.0);
}

#[test]
fn a_reset_plays_the_file_again() {
    let mut play = start_with_change();
    play.reset_effect(SPARKS).unwrap();
    play.frames(1);
    assert_eq!(play.rate(), 60.0);
    assert!(!play.is_unsaved());
}

#[test]
fn a_save_writes_the_file_and_the_effect_plays_on() {
    let mut play = start_with_change();
    let render_key = play.playing().states[0].render_key;
    play.save_scene(SPARKS).unwrap();
    let in_file = play.sparks_in_file();
    let rate = &in_file["emitters"].elements()[0]["spawn"]["rate_per_sec"];
    assert_eq!(rate.as_f64(), Some(120.0));
    play.frames(3);
    assert_eq!(play.playing().states[0].render_key, render_key);
    assert!(!play.is_unsaved());
}

#[test]
fn a_file_changed_meanwhile_is_neither_taken_nor_written_over() {
    let mut play = start_with_change();
    let other = sparks(7.0, 20.0);
    write_sparks(&play.disk, &other);
    play.frames(2);
    assert_eq!(play.rate(), 120.0);
    assert!(play.file_problems().contains_key(SPARKS));
    let refused = play.save_effect(SPARKS, SPARKS).unwrap_err();
    assert!(refused.message.contains("changed on disk"));
    assert_eq!(play.sparks_in_file(), other);

    let copy = "game://particles/copy.particle.json";
    play.save_effect(SPARKS, copy).unwrap();
    assert!(play.files().exists(copy));
    play.reset_effect(SPARKS).unwrap();
    play.frames(1);
    assert_eq!(play.rate(), 7.0);
}

#[test]
fn a_changed_file_reaches_the_playing_effect() {
    let mut play = start();
    play.frames(2);
    write_sparks(&play.disk, &sparks(7.0, 20.0));
    play.frames(2);
    assert_eq!(play.rate(), 7.0);
    assert_eq!(play.stats().files_reloaded, 1);
}

#[test]
fn a_created_effect_opens_and_plays() {
    let mut play = start();
    let fresh = "game://particles/fresh.particle.json";
    play.create_effect(fresh, SPARKS).unwrap();
    let refused = play.create_effect(fresh, SPARKS).unwrap_err();
    assert!(refused.message.contains("already exists"));
    let refused = play.create_effect("game://particles/fresh.json", SPARKS);
    assert!(refused.unwrap_err().message.contains(".particle.json"));
    play.load_scene(fresh).unwrap();
    play.frames(5);
    assert!(play.playing().spawned_total() > 0);
}

#[test]
fn chosen_emitters_are_shown_alone_without_a_change_to_the_effect() {
    let mut play = start();
    let sparks = ["sparks".to_owned()];
    play.hide_emitters(SPARKS, &sparks).unwrap();
    play.frames(2);
    let shown = play.playing().emitters();
    assert_eq!((shown.len(), shown[0].name.as_str()), (1, "smoke"));
    let effect = play.read_effect(SPARKS).unwrap();
    assert_eq!(effect.hidden_emitters, sparks);
    assert!(!effect.is_unsaved);
    assert_eq!(effect.root["emitters"].elements().len(), 2);
    let refused = play.hide_emitters(SPARKS, &["fog".to_owned()]).unwrap_err();
    assert!(refused.message.contains("fog"));

    play.hide_emitters(SPARKS, &[]).unwrap();
    play.frames(2);
    assert_eq!(play.playing().emitters().len(), 2);
}

#[test]
fn a_rewind_draws_none_of_the_particles_of_the_time_it_left() {
    let mut play = start();
    play.set_paused(false);
    play.frames(200);
    let render_key = play.playing().states[0].render_key;
    play.rewind(1.0);
    assert_ne!(play.playing().states[0].render_key, render_key);
}

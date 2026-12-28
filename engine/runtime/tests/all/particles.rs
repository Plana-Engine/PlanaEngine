//! Particles across rewinds and repeated pictures of a running game.

use plana_core::uuid::Uuid;
use plana_particles::simulation::{EffectInstance, EmitterState};
use plana_platform::platform::PlatformMode;
use plana_render::Picture;
use plana_render_extract::ParticleInstances;
use plana_world::components::{Camera, Transform};
use plana_world::entity::EntityId;

use crate::arena::{Disk, Play, TICK_SEC};
use crate::graphics::open;
use crate::preview_stages::add_stage_prefabs;

/// Smoke that lives for 5 to 7 seconds.
const SMOKE: &str = r#"{"SchemaVersion": 1, "Emitters": [{
  "Name": "smoke",
  "Spawn": {"RatePerSec": 20.0},
  "Init": [
    {"Type": "Lifetime", "Sec": {"Random": [5.0, 7.0]}},
    {"Type": "ConeVelocity", "HalfAngleDeg": 30.0, "SpeedMps": {"Random": [0.1, 0.4]}},
    {"Type": "Size", "M": 0.3}
  ],
  "Update": [{"Type": "ColorOverLife", "Color": {"Gradient": [[0.0, [1.0, 1.0, 1.0, 0.8]], [1.0, [1.0, 1.0, 1.0, 0.0]]]}}],
  "Render": {"Type": "Sprite", "Lighting": "Lit"}
}]}"#;

/// Boxes that burst out again and again.
const BOXES: &str = r#"{"SchemaVersion": 1, "Emitters": [{
  "Name": "boxes",
  "Spawn": {"BurstCount": 30, "BurstIntervalSec": 1.5},
  "Init": [
    {"Type": "Lifetime", "Sec": {"Random": [1.6, 2.2]}},
    {"Type": "ConeVelocity", "HalfAngleDeg": 25.0, "SpeedMps": {"Random": [2.0, 4.0]}},
    {"Type": "Size", "M": {"Random": [0.06, 0.15]}},
    {"Type": "Rotation", "AngleDeg": {"Random": [0.0, 360.0]}, "SpeedDegPerSec": 360.0}
  ],
  "Update": [{"Type": "Acceleration", "Mps2": [0.0, -6.0, 0.0]}],
  "Render": {"Type": "Mesh", "Mesh": "engine://primitives/box"}
}]}"#;

const RIBBON: &str = r#"{"SchemaVersion": 1, "Emitters": [{
  "Name": "ribbon",
  "Spawn": {"RatePerSec": 40.0},
  "Init": [
    {"Type": "Lifetime", "Sec": 1.3},
    {"Type": "ConeVelocity", "HalfAngleDeg": 0.0, "SpeedMps": 3.0},
    {"Type": "Size", "M": 0.14}
  ],
  "Update": [
    {"Type": "Acceleration", "Mps2": [1.0, -4.0, 0.0]},
    {"Type": "ColorOverLife", "Color": {"Gradient": [[0.0, [1.0, 1.0, 1.0, 0.8]], [1.0, [1.0, 1.0, 1.0, 0.0]]]}}
  ],
  "Render": {"Type": "Ribbon", "BlendMode": "Additive", "EmissiveNits": 3000.0}
}]}"#;

const SCENE: &str = "game://scenes/effects.scene.json";

/// The effects play side by side at night.
fn three_effects() -> Disk {
    let disk = Disk::new();
    add_stage_prefabs(&disk);
    let stage = |uuid: &str, prefab: &str, z: f64| {
        format!(
            r#"{{"Name": "{prefab}", "Uuid": "{uuid}", "Components": {{
              "Prefab": {{"Path": "engine://editor/prefabs/particle_preview/{prefab}.prefab.json"}},
              "Transform": {{"Position": [0.0, {}, {z}]}}}}}}"#,
            if z > 0.0 { 1.0 } else { 0.0 }
        )
    };
    let mut entities = vec![
        stage("00000000-0000-4000-8000-000000000001", "night_camera", 4.0),
        stage("00000000-0000-4000-8000-000000000002", "night_stage", 0.0),
    ];
    for (number, (name, text)) in [("smoke", SMOKE), ("boxes", BOXES), ("ribbon", RIBBON)]
        .into_iter()
        .enumerate()
    {
        disk.write(&format!("game/particles/{name}.particle.json"), text);
        let x = 1.2 * (number as f64 - 1.0);
        entities.push(format!(
            r#"{{"Name": "{name}", "Uuid": "00000000-0000-4000-8000-00000000001{number}", "Components": {{
              "ParticleEffect": {{"EffectPath": "game://particles/{name}.particle.json"}},
              "Transform": {{"Position": [{x}, 0.4, 0.0], "Rotation": [90.0, 0.0, 0.0]}}}}}}"#
        ));
    }
    let entities = entities.join(",");
    let scene =
        format!(r#"{{"SchemaVersion": 5, "SceneName": "effects", "Entities": [{entities}]}}"#);
    disk.write("game/scenes/effects.scene.json", &scene);
    disk
}

impl Play {
    fn spawned(&self) -> Vec<(Uuid, Vec<EmitterState>)> {
        let playing = self.world.resource::<ParticleInstances>().unwrap();
        let instances = playing.by_entity.values();
        instances
            .map(|instance| {
                let mut states = instance.states.clone();
                for state in &mut states {
                    state.render_key = 0; // Names the particles on the GPU anew after a rewind.
                }
                (instance.entity, states)
            })
            .collect()
    }
}

/// Of all colors of all pixels, as a share of the brightest there can be.
fn mean_difference(a: &Picture, b: &Picture) -> f64 {
    let colors = a.rgba8.iter().zip(&b.rgba8);
    let sum: u64 = colors.map(|(a, b)| u64::from(a.abs_diff(*b))).sum();
    sum as f64 / a.rgba8.len() as f64 / 255.0
}

#[test]
fn a_rewind_shows_the_particles_that_were_there_at_first() {
    const SHOWN_TICKS: u64 = 90;
    let Some(mut play) = open(three_effects(), PlatformMode::Headless) else {
        return;
    };
    play.load_scene(SCENE).unwrap();
    play.frames(SHOWN_TICKS);
    assert_eq!(play.spawned().len(), 3);
    let first = play.draw_settled_picture().unwrap();
    for _ in 0..2 {
        let again = play.draw_settled_picture().unwrap();
        assert!(again == first, "a second picture of the same moment");
    }
    play.frames(30);
    let later = play.draw_settled_picture().unwrap();
    let moved = mean_difference(&first, &later);
    assert!(moved > 0.002, "the particles move by {moved}");

    play.rewind(SHOWN_TICKS as f64 * TICK_SEC);
    let rewound = play.draw_settled_picture().unwrap();
    let difference = mean_difference(&first, &rewound);
    assert!(difference < 2.0e-4, "it differs by {difference}");
}

#[test]
fn each_effect_says_how_many_of_its_particles_live_on_the_gpu() {
    let Some(mut play) = open(three_effects(), PlatformMode::Headless) else {
        return;
    };
    play.load_scene(SCENE).unwrap();
    play.frames(60);
    // The GPU's counts arrive a few frames later.
    let effects = play.world.resource::<ParticleInstances>().unwrap();
    let live = effects.by_entity.values();
    let live: Vec<u64> = live.map(EffectInstance::live_particle_count).collect();
    assert_eq!(live.len(), 3);
    assert!(
        live.iter().all(|count| (10..=45).contains(count)),
        "{live:?}"
    );
}

#[test]
fn a_rewind_from_a_keyframe_spawns_what_was_spawned_at_first() {
    const SHOWN_TICKS: u64 = 600;
    const LONGEST_LIFETIME_SEC: f64 = 7.0;
    let mut play = Play::on(three_effects(), |_| {});
    play.load_scene(SCENE).unwrap();
    play.frames(SHOWN_TICKS);
    let first = play.spawned();
    assert_eq!(first.len(), 3);
    play.frames(30);
    assert_ne!(play.spawned(), first);

    let shown_sec = SHOWN_TICKS as f64 * TICK_SEC;
    let from_sec = play.rewind(shown_sec).from_keyframe_sec.unwrap();
    // Every particle that lives then is spawned again.
    let latest_sec = shown_sec - LONGEST_LIFETIME_SEC;
    assert!(from_sec > 0.0 && from_sec <= latest_sec, "{from_sec}");
    assert_eq!(play.spawned(), first);
}

#[test]
fn an_effect_far_from_the_camera_is_not_drawn() {
    let mut play = Play::on(three_effects(), |_| {});
    let near_only = SMOKE.replacen('{', "{\"CullDistanceM\": 150.0, ", 1);
    play.disk
        .write("game/particles/smoke.particle.json", near_only);
    play.load_scene(SCENE).unwrap();
    for name in ["boxes", "ribbon"] {
        let effect = play.world.find_by_name(name).unwrap();
        play.world.commands().despawn(effect);
    }
    let camera = play.world.query::<(EntityId, &Camera)>().first().unwrap().0;
    for (distance_m, shown) in [(140.0, 1), (160.0, 0)] {
        play.world
            .insert(camera, Transform::at(0.0, 0.4, distance_m));
        play.frames(30);
        let emitters = play.picture_scene().unwrap().particle_emitters;
        assert_eq!(emitters.len(), shown, "at {distance_m} m");
    }
}

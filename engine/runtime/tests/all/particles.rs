//! Particles across rewinds and repeated pictures of a running game.

use plana_core::json::Json;
use plana_core::json_object;
use plana_core::uuid::Uuid;
use plana_particles::simulation::{EffectInstance, EmitterState};
use plana_platform::platform::PlatformMode;
use plana_render::Picture;
use plana_render_extract::ParticleInstances;
use plana_world::components::{Camera, Transform};
use plana_world::entity::EntityId;

use crate::arena::{Disk, Play, TICK_SEC, write};
use crate::graphics::open;
use crate::preview_stages::add_stage_prefabs;

/// Smoke that lives for 5 to 7 seconds.
const SMOKE: &str = r#"{"schema_version": 1, "emitters": [{
  "name": "smoke",
  "spawn": {"rate_per_sec": 20.0},
  "init": [
    {"type": "Lifetime", "sec": {"random": [5.0, 7.0]}},
    {"type": "ConeVelocity", "half_angle_deg": 30.0, "speed_mps": {"random": [0.1, 0.4]}},
    {"type": "Size", "m": 0.3}
  ],
  "update": [{"type": "ColorOverLife", "color": {"gradient": [[0.0, [1.0, 1.0, 1.0, 0.8]], [1.0, [1.0, 1.0, 1.0, 0.0]]]}}],
  "render": {"type": "Sprite", "lighting": "Lit"}
}]}"#;

/// Boxes that burst out again and again.
const BOXES: &str = r#"{"schema_version": 1, "emitters": [{
  "name": "boxes",
  "spawn": {"burst_count": 30, "burst_interval_sec": 1.5},
  "init": [
    {"type": "Lifetime", "sec": {"random": [1.6, 2.2]}},
    {"type": "ConeVelocity", "half_angle_deg": 25.0, "speed_mps": {"random": [2.0, 4.0]}},
    {"type": "Size", "m": {"random": [0.06, 0.15]}},
    {"type": "Rotation", "angle_deg": {"random": [0.0, 360.0]}, "speed_deg_per_sec": 360.0}
  ],
  "update": [{"type": "Acceleration", "mps2": [0.0, -6.0, 0.0]}],
  "render": {"type": "Mesh", "mesh": "engine://primitives/box"}
}]}"#;

const RIBBON: &str = r#"{"schema_version": 1, "emitters": [{
  "name": "ribbon",
  "spawn": {"rate_per_sec": 40.0},
  "init": [
    {"type": "Lifetime", "sec": 1.3},
    {"type": "ConeVelocity", "half_angle_deg": 0.0, "speed_mps": 3.0},
    {"type": "Size", "m": 0.14}
  ],
  "update": [
    {"type": "Acceleration", "mps2": [1.0, -4.0, 0.0]},
    {"type": "ColorOverLife", "color": {"gradient": [[0.0, [1.0, 1.0, 1.0, 0.8]], [1.0, [1.0, 1.0, 1.0, 0.0]]]}}
  ],
  "render": {"type": "Ribbon", "blend_mode": "Additive", "emissive_nits": 3000.0}
}]}"#;

const SCENE: &str = "game://scenes/effects.scene.json";

/// The effects play side by side at night.
fn three_effects() -> Disk {
    let disk = Disk::new();
    add_stage_prefabs(&disk);
    let stage = |uuid: &str, prefab: &str, z: f64| {
        format!(
            r#"{{"name": "{prefab}", "uuid": "{uuid}", "components": {{
              "Prefab": {{"path": "engine://editor/prefabs/particle_preview/{prefab}.prefab.json"}},
              "Transform": {{"position": [0.0, {}, {z}]}}}}}}"#,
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
            r#"{{"name": "{name}", "uuid": "00000000-0000-4000-8000-00000000001{number}", "components": {{
              "ParticleEffect": {{"effect_path": "game://particles/{name}.particle.json"}},
              "Transform": {{"position": [{x}, 0.4, 0.0], "rotation": [90.0, 0.0, 0.0]}}}}}}"#
        ));
    }
    let entities = entities.join(",");
    let scene =
        format!(r#"{{"schema_version": 5, "scene_name": "effects", "entities": [{entities}]}}"#);
    let scene = Json::parse(scene.as_bytes()).unwrap();
    write(&disk.game(), "scenes/effects.scene.json", &scene);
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
    // A still picture with boxes among the particles waits for all light probes, which takes minutes on the CPU.
    let without_probes = json_object! { "gi": json_object! { "enabled": false } };
    play.patch_tuning("render", &without_probes).unwrap();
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
    let near_only = SMOKE.replacen('{', "{\"cull_distance_m\": 150.0, ", 1);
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

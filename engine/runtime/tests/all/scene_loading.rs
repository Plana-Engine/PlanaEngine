//! A game in real time plays a scene once its assets are there.

use std::time::{Duration, Instant};

use plana_asset::lease::LoadState;
use plana_asset::mesh::Mesh as MeshAsset;
use plana_core::asset_path::MeshPath;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::string_id::StringId;
use plana_gameplay::scene_loading::{SceneLoading, SceneReadyMessage};
use plana_runtime::config::{HeadlessClock, InputRecording, RuntimeConfig};
use plana_runtime::runtime::SceneStage;
use plana_world::components::{Mesh, Transform};
use plana_world::scene::SCHEMA_VERSION;

use crate::arena::{ARENA, Disk, Play, at, cook_model, engine_content, entity, file, write};

pub const LIBRARY: &str = "game://scenes/library.scene.json";
const LOADING_SCREEN: &str = "engine://ui/loading.ui.json";
const DEBRIS: &str = "game://models/explosion_debris.gltf";
pub const KIT: &str = "game://models/lookdev_kit.gltf";
/// Far more than a busy build machine needs to read a scene.
const TIME_LIMIT: Duration = Duration::from_secs(120);

/// A game whose library scene names a model as a whole, and has a prefab that names a mesh.
pub fn library() -> Disk {
    let disk = Disk::new();
    cook_model(&disk.game(), "explosion_debris", DEBRIS);
    cook_model(&disk.game(), "lookdev_kit", KIT);
    let drawn = |mesh: &str| {
        let mesh = json_object! { "mesh_asset_path": mesh };
        json_object! { "Transform": at(0.0), "Mesh": mesh }
    };
    let sphere = file(
        5,
        vec![entity(21, "Sphere", drawn(&format!("{KIT}/mesh_Pedestal")))],
    );
    write(&disk.game(), "prefabs/sphere.prefab.json", &sphere);
    let prefab = json_object! { "path": "game://prefabs/sphere.prefab.json" };
    let placed = json_object! { "Transform": at(0.0), "Prefab": prefab };
    let entities = vec![
        entity(20, "Sphere", placed),
        entity(22, "Debris", drawn(DEBRIS)),
    ];
    let scene = file(i64::from(SCHEMA_VERSION), entities);
    write(&disk.game(), "scenes/library.scene.json", &scene);
    disk
}

fn play(scene: &str, change: impl FnOnce(&mut RuntimeConfig)) -> Play {
    Play::on(library(), |config| {
        config.files.content_root = Some(engine_content());
        config.headless_clock = HeadlessClock::RealTime;
        config.scene = Some(scene.to_owned());
        change(config);
    })
}

impl Play {
    fn stage(&self) -> SceneStage {
        self.scene_load_progress().stage
    }
    #[track_caller]
    fn frames_while(&mut self, mut waits: impl FnMut(&mut Self) -> bool) {
        let started = Instant::now();
        while waits(self) {
            assert!(started.elapsed() < TIME_LIMIT, "it takes too long");
            self.frames(1);
            std::thread::sleep(Duration::from_millis(1));
        }
    }
    #[track_caller]
    pub fn frames_until_shown(&mut self) {
        self.frames_while(|play| play.stage() != SceneStage::Shown);
    }
    #[track_caller]
    fn run_ticks(&mut self, count: u64) {
        let end = self.tick() + count;
        self.frames_while(|play| play.tick() < end);
    }
    fn shows_loading_screen(&self) -> bool {
        self.ui().is_screen_open(LOADING_SCREEN)
    }
    fn shown_progress(&self) -> f32 {
        self.world.resource::<SceneLoading>().unwrap().progress
    }
    fn set_loading_screen(&mut self, values: &Json) {
        self.patch_tuning("loading_screen", values).unwrap();
    }
}

#[test]
fn no_tick_runs_until_everything_a_scene_names_has_loaded() {
    let mut play = play(LIBRARY, |_| {});
    let report = |play: &Play| play.inspect_part("runtime").unwrap();
    assert_eq!(&report(&play)["graphics_active"], &Json::Bool(false));
    let mut waited = 0;
    play.frames_while(|play| {
        let waits = play.stage() == SceneStage::AwaitsFirstTick;
        assert_eq!(play.tick(), u64::from(!waits));
        waited += u32::from(waits);
        waits
    });
    assert!(waited > 1);
    let progress = play.scene_load_progress();
    // A model stands for its meshes, their materials and textures.
    assert!(progress.assets > 5, "{progress:?}");
    assert_eq!(progress.assets, progress.loaded_assets);
    let loading = report(&play)["scene_loading"].clone();
    assert_eq!(loading["assets"].as_usize(), Some(progress.assets));
    let alive = play.assets().inspect();
    for kind in ["alive_meshes", "alive_materials", "alive_textures"] {
        assert!(alive[kind].as_usize().unwrap() > 0, "{kind}");
    }

    play.frames_until_shown();
    assert_eq!(play.tick(), 1);
    assert_eq!(play.assets().loading_count(), 0);

    play.run_ticks(2);
    play.load_scene(ARENA).unwrap();
    let before = play.tick();
    play.frames_until_shown();
    assert_eq!(play.tick(), before + 1);
}

#[test]
fn a_paused_scene_and_one_that_counts_time_in_ticks_are_not_held() {
    let mut paused = play(LIBRARY, |_| {});
    paused.set_paused(true);
    paused.frames_while(|play| play.tick() == 0);
    assert_eq!(paused.stage(), SceneStage::Shown);
    assert_eq!(paused.scene_load_progress().assets, 0);

    let clock = HeadlessClock::OneTickPerFrame;
    let mut counting = play(LIBRARY, |config| config.headless_clock = clock);
    counting.frames(1);
    assert_eq!((counting.tick(), counting.stage()), (1, SceneStage::Shown));
}

#[test]
fn an_asset_that_is_missing_does_not_hold_the_scene() {
    let mut play = play(ARENA, |_| {});
    let broken = play.world.spawn("Broken");
    play.world.insert(broken, Transform::default());
    let mesh = Mesh {
        mesh_asset_path: Some(MeshPath::new("game://models/none.glb/mesh_0")),
        ..Mesh::default()
    };
    play.world.insert(broken, mesh);
    play.frames_until_shown();
    assert_eq!(play.tick(), 1);
}

#[test]
fn the_loading_screen_shows_between_ticks_only() {
    const MIN_SHOWN_SEC: f32 = 0.2;
    let mut play = play(ARENA, |_| {});
    play.frames_until_shown();
    assert!(!play.shows_loading_screen());

    play.set_loading_screen(
        &json_object! { "show_after_sec": 0.0, "min_shown_sec": MIN_SHOWN_SEC },
    );
    play.load_scene(LIBRARY).unwrap();
    let loaded = Instant::now();
    play.frames(1);
    assert_eq!(play.stage(), SceneStage::AwaitsFirstTick);
    assert!(play.shows_loading_screen());
    assert!(play.shown_progress() < 1.0);

    play.frames_until_shown();
    assert!(loaded.elapsed().as_secs_f32() >= MIN_SHOWN_SEC);
    assert!(!play.shows_loading_screen());
    assert_eq!(play.shown_progress(), 1.0);
}

#[test]
fn a_game_without_a_loading_screen_keeps_its_last_picture() {
    for screen in ["", "game://ui/none.ui.json"] {
        let mut play = play(LIBRARY, |_| {});
        play.set_loading_screen(&json_object! { "show_after_sec": 0.0, "screen": screen });
        play.frames_while(|play| {
            assert_eq!(play.open_screens(), [""; 0]);
            play.stage() != SceneStage::Shown
        });
    }
}

#[test]
fn every_scene_says_once_that_it_is_ready_in_its_second_moving_tick() {
    let mut play = Play::new();
    let is_ready = |play: &mut Play| {
        play.frames(1);
        play.world.messages::<SceneReadyMessage>().len() == 1
    };
    play.set_paused(true);
    assert!((0..3).all(|_| !is_ready(&mut play)));
    play.set_paused(false);
    for _ in 0..2 {
        assert_eq!([(); 3].map(|()| is_ready(&mut play)), [false, true, false]);
        play.load_scene(ARENA).unwrap();
    }
}

#[test]
fn a_play_that_began_with_a_loading_screen_replays_to_the_same_end() {
    let mut play = play(LIBRARY, |config| {
        config.input_recording = InputRecording::Input;
    });
    play.set_loading_screen(&json_object! { "show_after_sec": 0.0 });
    play.load_scene(ARENA).unwrap();
    play.run_ticks(90);
    let recording = play.build_replay().unwrap();
    play.start_replay(&recording, None).unwrap();
    play.frames_while(|play| play.matches_recording().is_none());
    assert_eq!(play.matches_recording(), Some(true));
}

#[test]
fn a_new_scene_drops_the_assets_that_nothing_holds_once_it_is_shown() {
    let clock = HeadlessClock::OneTickPerFrame;
    let mut play = play(ARENA, |config| config.headless_clock = clock);
    play.frames(1);
    let load = |play: &Play, path: &str| play.assets().load_now::<MeshAsset>(path);
    let alive = |play: &Play| play.assets().inspect()["alive_meshes"].as_u64().unwrap();
    let before = alive(&play);
    let kept = load(&play, &format!("{KIT}/mesh_Pedestal"));
    let dropped = load(&play, &format!("{KIT}/mesh_GrayBall"));
    assert_eq!(dropped.state(), LoadState::Ready);
    drop(dropped);

    play.frames(1);
    assert_eq!(alive(&play), before + 2);
    play.load_scene(ARENA).unwrap();
    play.frames(1);
    assert_eq!(alive(&play), before + 1);
    assert_eq!(kept.state(), LoadState::Ready);
}

#[test]
fn a_frame_that_waits_for_a_scene_counts_no_tick() {
    let mut play = play(ARENA, |_| {});
    play.frames_until_shown();
    play.frames_while(|play| play.stats().last_frame_ticks == 0);
    play.load_scene(LIBRARY).unwrap();
    play.frames(1);
    assert_eq!(play.stage(), SceneStage::AwaitsFirstTick);
    assert_eq!(play.stats().last_frame_ticks, 0);
}

#[test]
fn the_gpu_gets_what_the_effects_of_a_scene_show_before_one_plays() {
    const MESH: &str = "game://models/explosion_debris.gltf/mesh_lump";
    const TEXTURE: &str = "game://models/explosion_debris.gltf/tex_0_albedo";
    let disk = library();
    let effect = format!(
        r#"{{"schema_version": 1, "emitters": [
          {{"name": "dust", "render": {{"type": "Sprite", "texture": "{TEXTURE}"}}}},
          {{"name": "crumbs", "render": {{"type": "Mesh", "mesh": "{MESH}"}}}}]}}"#
    );
    disk.write("game/particles/crumble.particle.json", &effect);
    let effect = json_object! { "effect_path": "game://particles/crumble.particle.json" };
    let hidden = json_object! { "value": "Hidden" };
    let parts =
        json_object! { "Transform": at(0.0), "ParticleEffect": effect, "Visibility": hidden };
    let scene = file(
        i64::from(SCHEMA_VERSION),
        vec![entity(23, "Crumble", parts)],
    );
    write(&disk.game(), "scenes/library.scene.json", &scene);

    let mut play = Play::on(disk, |config| {
        config.files.content_root = Some(engine_content());
        config.headless_clock = HeadlessClock::RealTime;
        config.scene = Some(LIBRARY.to_owned());
    });
    play.frames_until_shown();
    let scene = play.picture_scene().unwrap();
    assert!(scene.coming_textures.contains(&StringId::new(TEXTURE)));
    assert!(scene.coming_meshes.contains(&StringId::new(MESH)));
}

use plana_core::json_object;
use plana_gameplay::game::{Game, GameSystems, GameTypes};
use plana_gameplay::scene_loading::SceneReadyMessage;
use plana_world::components::Transform;
use plana_world::query::{Query, With};
use plana_world::system::SystemStage::Gameplay;
use plana_world::{Component, Reflect};

use crate::arena::{ArenaGame, CRATE, Disk, Hero, Play, TICK_SEC, write};
use crate::players::{FORWARD, RIGHT, ask_for_players, sticks};
use plana_world::time::PlayedTime;

const MENU: &str = "game://ui/menu.ui.json";

fn position(play: &Play) -> (u32, f64, f64) {
    let heroes = play.world.query::<(&Hero, &Transform)>();
    let (hero, place) = heroes.first().unwrap();
    (hero.steps, place.position.x, place.position.z)
}

#[test]
fn a_swapped_game_goes_on_as_if_nothing_happened() {
    let mut unbroken = Play::new();
    unbroken.walk(0, 100);

    let mut play = Play::new();
    play.edit_x(CRATE, 6.0);
    play.walk(0, 50);
    let edits = play.scene_edits().to_json();
    let dropped = play.swap_game(Some(Box::new(ArenaGame))).unwrap();
    assert!(dropped.is_empty(), "{dropped:?}");
    assert_eq!(play.tick(), 50);
    assert_eq!(play.scene_edits().to_json(), edits);
    play.walk(50, 50);
    assert_eq!(position(&play), position(&unbroken));
    assert_eq!(play.score(), unbroken.score());
    assert_eq!(play.count_players(), 1);

    // The recording begins at the swap and holds everything it needs.
    let recording = play.build_replay().unwrap();
    assert_eq!(recording["tick_count"].as_u64(), Some(50));
    play.start_replay(&recording, None).unwrap();
    play.watch();
    assert_eq!(play.matches_recording(), Some(true));
}

/// The next build of the arena: one more component, and heroes that a system lifts.
struct NextBuild;

/// Test component of the next build
#[derive(Clone, Debug, Reflect, Component)]
struct Shield {
    strength: f32,
}

fn lift(mut heroes: Query<&mut Transform, With<Hero>>) {
    for mut place in &mut heroes {
        place.edit(|place| place.position.y = 1.0);
    }
}
impl Game for NextBuild {
    fn name(&self) -> &'static str {
        "arena"
    }
    fn register_types(&self, types: &mut GameTypes) {
        ArenaGame.register_types(types);
        types.component::<Shield>();
    }
    fn add_systems(&self, systems: &mut GameSystems) {
        ArenaGame.add_systems(systems);
        systems.add(Gameplay, lift).after("arena.walk");
    }
}

#[test]
fn a_swapped_game_runs_the_new_code() {
    let mut play = Play::new();
    play.walk(0, 20);
    play.swap_game(Some(Box::new(NextBuild))).unwrap();
    play.walk(20, 1);
    let heroes = play.world.query::<(&Hero, &Transform)>();
    assert!((heroes.first().unwrap().1.position.y - 1.0).abs() < 1.0e-9);
    assert!(play.world.pool_by_name(Shield::NAME).is_some());
}

#[test]
fn unsaved_values_of_a_component_the_new_build_lacks_do_not_block_saving() {
    let mut play = Play::new();
    play.swap_game(Some(Box::new(NextBuild))).unwrap();
    let entity = play.entity(CRATE).unwrap();
    let (world, edits) = play.world_and_edits();
    world.insert(entity, Shield { strength: 2.0 });
    edits.record_fields(world, entity, Shield::NAME, &["strength"]);
    play.edit_x(CRATE, 6.0);

    let dropped = play.swap_game(Some(Box::new(ArenaGame))).unwrap();
    assert_eq!(dropped, ["Shield: no such component in this build"]);
    let edits = play.scene_edits().to_json().to_canonical_text();
    assert!(!edits.contains("Shield") && edits.contains("Transform"));
    let scene = play.scene_path().unwrap().to_owned();
    play.save_scene(&scene).unwrap();
}

/// Two systems in a circle.
struct BrokenBuild;
fn first(_: Query<&Hero>) {}
fn second(_: Query<&Hero>) {}
impl Game for BrokenBuild {
    fn name(&self) -> &'static str {
        "arena"
    }
    fn register_types(&self, types: &mut GameTypes) {
        ArenaGame.register_types(types);
    }
    fn add_systems(&self, systems: &mut GameSystems) {
        systems
            .add(Gameplay, first)
            .named("first")
            .after("arena.second");
        systems
            .add(Gameplay, second)
            .named("second")
            .after("arena.first");
    }
}

#[test]
fn a_build_that_does_not_start_leaves_the_game_running() {
    let mut play = Play::new();
    play.walk(0, 20);
    let hash = play.simulation_state_hash();
    let error = play.swap_game(Some(Box::new(BrokenBuild))).err().unwrap();
    assert!(error.message.contains("arena.first"), "{error}");
    assert_eq!(play.simulation_state_hash(), hash);
    play.walk(20, 5);
    assert_eq!(position(&play).0, 25);
}

#[test]
fn another_process_goes_on_with_the_play() {
    let mut before = Play::with(|config| config.random_seed = None);
    before.edit_x(CRATE, 6.0);
    before.set_speed(7.0);
    before
        .patch_tuning("hero", &json_object! { "show_path": true })
        .unwrap();
    before.walk(0, 30);
    before.write_fast_restart("save://restart.json").unwrap();
    let file = before.disk.folder.path().join("save/restart.json");
    let restart = std::fs::read_to_string(file).unwrap();

    let disk = Disk::new();
    std::fs::create_dir_all(disk.folder.path().join("save")).unwrap();
    std::fs::write(disk.folder.path().join("save/restart.json"), restart).unwrap();
    let mut after = Play::on(disk, |config| config.random_seed = None);
    let dropped = after.load_fast_restart("save://restart.json").unwrap();
    assert!(dropped.is_empty(), "{dropped:?}");
    assert_eq!(after.tick(), 30);
    assert_eq!(after.speed(), 7.0);
    assert_eq!(
        after.world.entities().seed(),
        before.world.entities().seed()
    );
    assert_eq!(after.scene_edits().len(), 1);
    before.walk(30, 30);
    after.walk(30, 30);
    assert_eq!(position(&after), position(&before));
    assert_eq!(after.score(), before.score());

    // Stopping goes back to the scene before the play, which began in the other process.
    after.stop_play().unwrap().unwrap();
    assert_eq!(after.tick(), 0);
    assert_eq!(after.count_named("Hero"), 0);
}

#[test]
fn a_restart_file_with_a_tick_past_the_last_one_is_refused() {
    let mut play = Play::new();
    play.walk(0, 20);
    let restart = play.fast_restart_to_json().unwrap();
    for key in ["tick", "play_start_tick"] {
        let mut damaged = restart.clone();
        damaged.set(key, u64::MAX);
        write(play.disk.folder.path(), "save/damaged.json", &damaged);
        let error = play
            .load_fast_restart("save://damaged.json")
            .expect_err(key);
        assert!(error.message.contains(key), "{error}");
        play.walk(20, 1);
    }
}

#[test]
fn a_swapped_game_goes_on_in_a_world_that_no_file_holds() {
    let mut play = Play::new();
    play.open_empty_scene("yard").unwrap();
    play.swap_game(Some(Box::new(NextBuild))).unwrap();
    assert_eq!(play.world.scene_name, "yard");
    assert_eq!(play.scene_path(), None);
    play.frames(1);
}

#[test]
fn another_process_goes_on_with_every_local_player() {
    let mut before = Play::new();
    ask_for_players(&mut before, 2);
    before.frames(2);
    let restart = before.fast_restart_to_json().unwrap();

    let disk = Disk::new();
    write(disk.folder.path(), "save/restart.json", &restart);
    let mut after = Play::on(disk, |_| {});
    after.load_fast_restart("save://restart.json").unwrap();
    sticks(&mut after, FORWARD, RIGHT);
    after.frames(1);
    assert_eq!(after.count_players(), 2);
    assert_eq!(after.moved(), FORWARD);
    assert_eq!(after.moved_by(1), RIGHT);
}

#[test]
fn open_screens_and_the_time_played_come_along_into_another_process() {
    // The arena has no actions for the menu of `with_menu`, so a plain one.
    let plain = r#"{"schema_version": 5, "screen": "menu", "entities": [{"name": "a", "components": {"Node": {}}}]}"#;
    let disk = || {
        let disk = Disk::with_menu();
        disk.write("game/ui/menu.ui.json", plain);
        disk
    };
    let mut before = Play::on(disk(), |_| {});
    before.walk(0, 5);
    before
        .send_recorded_request("OpenScreenRequest", &json_object! { "path": MENU })
        .unwrap();
    before.frames(2);
    assert_eq!(before.open_screens(), [MENU]);
    let restart = before.fast_restart_to_json().unwrap();

    let next = disk();
    write(next.folder.path(), "save/restart.json", &restart);
    let mut after = Play::on(next, |_| {});
    after.load_fast_restart("save://restart.json").unwrap();
    for _ in 0..3 {
        after.frames(1);
        assert!(after.world.messages::<SceneReadyMessage>().is_empty());
    }
    assert_eq!(after.open_screens(), [MENU]);
    let played = |play: &Play| play.world.resource::<PlayedTime>().unwrap().game_sec;
    assert!((played(&after) - played(&before) - 3.0 * TICK_SEC).abs() < 1.0e-9);
}

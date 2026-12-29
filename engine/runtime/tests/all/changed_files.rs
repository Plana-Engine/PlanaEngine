//! Files that someone changes, breaks or deletes while the engine runs, and what a save writes then.

use plana_core::asset_path::{PrefabPath, SCENE_SUFFIX, ScenePath};
use plana_core::error::ErrorCode;
use plana_core::files::Files;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::FieldFilter;
use plana_core::scene_files::read_scene;
use plana_runtime::runtime::Runtime;
use plana_world::components::{ChildOf, Name, Transform};
use plana_world::entity::EntityId;

use crate::arena::{
    ARENA, ArenaGame, CAVE, CRATE, Disk, POST, Play, at, entity, file, uuid, write, write_text,
};

const COPY: &str = "game://scenes/copy.scene.json";
const LAMP: &str = "game://prefabs/lamp.prefab.json";
const TALL_LAMP: &str = "game://prefabs/tall_lamp.prefab.json";
const LAMP_ROOT: u8 = 20;
const BULB: u8 = 21;
const SCHEMA: i64 = 5;

fn start() -> Play {
    Play::with(|config| config.hot_reload = true)
}

fn lamp(bulb_x: f64) -> Json {
    let mut bulb = json_object! { "Transform": at(bulb_x) };
    bulb.set(
        "ChildOf",
        json_object! { "parent": uuid(LAMP_ROOT).to_string() },
    );
    let root = json_object! { "Transform": Json::object() };
    file(
        SCHEMA,
        vec![entity(LAMP_ROOT, "Lamp", root), entity(BULB, "Bulb", bulb)],
    )
}
fn variant_of_lamp(bulb_x: Option<f64>) -> Json {
    let bulb = bulb_x.map(|x| {
        json_object! { "name": "Bulb", "components": json_object! { "Transform": at(x) } }
    });
    json_object! {
        "schema_version": SCHEMA, "base_prefab": LAMP,
        "entities": Json::from(bulb.into_iter().collect::<Vec<_>>()),
    }
}
/// The crate and the post of the arena, with other places and names.
fn arena_with(post_name: &str, crate_x: f64) -> Json {
    let placed = |last, name, x| entity(last, name, json_object! { "Transform": at(x) });
    let entities = vec![
        placed(CRATE, "Crate", crate_x),
        placed(POST, post_name, 8.0),
    ];
    file(SCHEMA, entities)
}

fn write_scene(play: &Play, json: &Json) {
    write(&play.disk.game(), "scenes/arena.scene.json", json);
}
fn write_lamp(play: &Play, json: &Json) {
    write(&play.disk.game(), "prefabs/lamp.prefab.json", json);
}
fn read(play: &Play, path: &str) -> Json {
    if path.ends_with(SCENE_SUFFIX) {
        return read_scene(play.files(), path).unwrap();
    }
    play.files().read_json(path).unwrap()
}
fn files_reloaded_in_a_frame(play: &mut Play) -> u64 {
    let before = play.stats().files_reloaded;
    play.frames(1);
    play.stats().files_reloaded - before
}
fn name_of(play: &Play, last: u8) -> String {
    let entity = play.entity(last).unwrap();
    play.world.expect::<Name>(entity).name.clone()
}
fn bulbs(play: &Play) -> Vec<EntityId> {
    let names = play.world.query::<(EntityId, &Name)>();
    let bulbs = names.iter().filter(|(_, name)| name.name == "Bulb");
    bulbs.map(|(bulb, _)| bulb).collect()
}
fn bulb_x(play: &Play) -> f64 {
    let bulb = bulbs(play)[0];
    play.world.expect::<Transform>(bulb).position.x
}
/// Moves the bulb of the placed lamp as the Editor does.
fn edit_bulb_x(play: &mut Play, x: f64) {
    let bulb = bulbs(play)[0];
    let (world, edits) = play.world_and_edits();
    let mut place = world.get_mut::<Transform>(bulb).unwrap();
    place.edit(|place| place.position.x = x);
    edits.record_fields(world, bulb, "Transform", &["position"]);
}

/// The arena with a lamp in it.
fn start_with_placed_lamp() -> Play {
    let disk = Disk::new();
    write(&disk.game(), "prefabs/lamp.prefab.json", &lamp(1.0));
    let mut scene = arena_with("Post", 5.0);
    let placed = json_object! { "Prefab": json_object! { "path": LAMP } };
    let Some(Json::Array(entities)) = scene.get_mut("entities") else {
        unreachable!("the scene has entities");
    };
    entities.push(entity(30, "PlacedLamp", placed));
    write(&disk.game(), "scenes/arena.scene.json", &scene);
    Play::on(disk, |config| config.hot_reload = true)
}

#[test]
fn a_changed_scene_file_and_tuning_file_reach_the_running_game() {
    let mut play = start();
    play.walk(0, 10);
    assert_eq!(files_reloaded_in_a_frame(&mut play), 0);

    let mut changed = arena_with("Lantern", 6.0);
    if let Some(Json::Array(entities)) = changed.get_mut("entities") {
        entities.push(entity(9, "Added", json_object! { "Transform": at(1.0) }));
    }
    write_scene(&play, &changed);
    let speed = json_object! { "schema_version": 1, "values": json_object! { "speed_mps": 7.0 } };
    write(&play.disk.game(), "tuning/hero.json", &speed);
    assert_eq!(files_reloaded_in_a_frame(&mut play), 1);
    assert_eq!(name_of(&play, POST), "Lantern");
    assert_eq!(play.x_of(CRATE), 6.0);
    assert_eq!(play.count_named("Added"), 1);
    // What the game made stays.
    assert_eq!(play.count_named("Hero"), 1);

    let recording = play.build_replay().unwrap().to_canonical_text();
    assert!(recording.contains("\"hot_reload\""));
}

#[test]
fn a_changed_tuning_file_keeps_the_unsaved_values() {
    let disk = Disk::new();
    let write_tuning = |values: Json| {
        let file = json_object! { "schema_version": 1, "values": values };
        write(&disk.game(), "tuning/hero.json", &file);
    };
    write_tuning(json_object! { "stagger_mps": 0.25 });
    let folder = disk.game();
    let mut play = Play::on(disk, |config| config.hot_reload = true);
    let stagger = |play: &Play| {
        let params = play.world.tuning_to_json("hero", FieldFilter::Saved);
        params["stagger_mps"].as_f64().unwrap()
    };
    play.set_speed(9.0);
    let file = json_object! {
        "schema_version": 1, "values": json_object! { "stagger_mps": 0.5 },
    };
    write(&folder, "tuning/hero.json", &file);
    assert_eq!(files_reloaded_in_a_frame(&mut play), 1);
    assert_eq!(stagger(&play), 0.5);
    assert_eq!(play.speed(), 9.0);

    // Saving is no change from outside.
    play.save_tuning("hero").unwrap();
    assert_eq!(files_reloaded_in_a_frame(&mut play), 0);

    std::fs::remove_file(folder.join("tuning/hero.json")).unwrap();
    play.frames(6);
    let defaults = crate::arena::HeroParams::default();
    assert_eq!(play.speed(), defaults.speed_mps);
    assert_eq!(stagger(&play), 0.1);
    assert!(play.file_problems().is_empty());
}

#[test]
fn a_tuning_file_broken_at_the_start_is_loaded_once_it_is_corrected() {
    let disk = Disk::new();
    std::fs::write(disk.game().join("tuning/hero.json"), "{ not json").unwrap();
    let mut play = Play::on(disk, |config| config.hot_reload = true);
    let speed = json_object! { "schema_version": 1, "values": json_object! { "speed_mps": 7.0 } };
    write(&play.disk.game(), "tuning/hero.json", &speed);
    assert_eq!(files_reloaded_in_a_frame(&mut play), 1);
    assert_eq!(play.speed(), 7.0);
}

#[test]
fn without_hot_reload_a_changed_file_waits_for_the_next_load() {
    let mut play = Play::new();
    write_scene(&play, &arena_with("Lantern", 6.0));
    assert_eq!(files_reloaded_in_a_frame(&mut play), 0);
    assert_eq!(name_of(&play, POST), "Post");
    play.load_scene(ARENA).unwrap();
    assert_eq!(name_of(&play, POST), "Lantern");
}

#[test]
fn asking_for_a_reload_of_all_files_says_how_many_it_took_in() {
    let mut play = start();
    write_scene(&play, &arena_with("Lantern", 6.0));
    play.reload_all_files();
    assert_eq!(play.take_full_reload_count(), None);
    play.frames(1);
    assert_eq!(play.take_full_reload_count(), Some(1));
    assert_eq!(play.take_full_reload_count(), None);
}

#[test]
fn a_scene_file_broken_from_outside_is_not_saved_over() {
    let mut play = start();
    assert!(play.file_problems().is_empty());
    let half_written = r#"{"schema_version": 5, "entities": ["#;
    write_text(&play, ARENA, half_written);
    play.frames(6);
    assert!(play.file_problems().contains_key(ARENA));
    assert_eq!(play.count_named("Crate"), 1);

    let refused = play.save_scene(ARENA).err().expect("must be refused");
    assert_eq!(refused.code, ErrorCode::Refused);
    assert!(
        refused.message.contains("save to another path"),
        "{refused}"
    );
    assert_eq!(play.files().read(ARENA).unwrap(), half_written.as_bytes());
    play.save_scene(COPY).unwrap();

    write_scene(&play, &arena_with("Table", 5.0));
    play.frames(6);
    assert!(play.file_problems().is_empty());
    assert_eq!(name_of(&play, POST), "Table");
}

#[test]
fn a_scene_file_that_is_gone_is_told_until_it_is_back() {
    let mut play = start();
    let place = play.disk.game().join("scenes/arena.scene.json");
    std::fs::remove_file(&place).unwrap();
    play.frames(6);
    assert!(play.file_problems()[ARENA].contains("gone"));
    play.save_scene(COPY).unwrap();
    write_scene(&play, &arena_with("Post", 5.0));
    play.frames(6);
    assert!(play.file_problems().is_empty());
}

#[test]
fn the_editor_starts_empty_when_its_first_scene_does_not_load() {
    let disk = Disk::new();
    std::fs::write(disk.game().join("scenes/arena.scene.json"), "{").unwrap();
    let mut config = disk.config();
    Runtime::new(config.clone(), Some(Box::new(ArenaGame)))
        .err()
        .expect("a game does not start");
    config.starts_empty_if_scene_is_broken = true;
    let mut editor = Runtime::new(config, Some(Box::new(ArenaGame))).unwrap();
    assert!(editor.file_problems().contains_key(ARENA));
    assert_eq!(editor.scene_path(), None);
    assert_eq!(editor.step_frames(2).unwrap(), 2);
}

#[test]
fn unsaved_edits_stay_over_a_scene_file_that_changed() {
    let mut play = start();
    play.edit_x(POST, 3.0);
    write_scene(&play, &arena_with("Lantern", 6.0));
    assert_eq!(files_reloaded_in_a_frame(&mut play), 1);
    assert_eq!(name_of(&play, POST), "Lantern");
    assert_eq!(play.x_of(POST), 3.0);
    assert_eq!(play.x_of(CRATE), 6.0);

    let saved = play.save_scene(ARENA).unwrap();
    assert_eq!(saved.skipped, []);
    assert!(play.scene_edits().is_empty());
    assert_eq!(files_reloaded_in_a_frame(&mut play), 0);
    play.load_scene(ARENA).unwrap();
    assert_eq!(play.x_of(POST), 3.0);
    assert_eq!(play.x_of(CRATE), 6.0);
}

#[test]
fn a_save_while_the_scene_file_cannot_be_read_keeps_the_edits() {
    let mut play = Play::new();
    play.edit_x(POST, 3.0);
    let place = play.disk.game().join("scenes/arena.scene.json");
    let aside = play.disk.folder.path().join("aside.json");
    std::fs::rename(&place, &aside).unwrap();
    let refused = play.save_scene(ARENA).err().expect("must be refused");
    assert_eq!(refused.code, ErrorCode::NotFound);
    assert!(
        refused.message.contains("can no longer be read"),
        "{refused}"
    );
    assert!(!place.exists());
    assert_eq!(play.scene_edits().len(), 1);

    // Under another name the whole scene is saved.
    play.save_scene(COPY).unwrap();
    std::fs::write(&place, "<<<<<<< HEAD").unwrap();
    let refused = play.save_scene(ARENA).err().expect("must be refused");
    assert!(
        refused.message.contains("cannot be used any more"),
        "{refused}"
    );
    play.save_scene(COPY).unwrap();

    std::fs::rename(&aside, &place).unwrap();
    play.save_scene(ARENA).unwrap();
    for scene in [ARENA, COPY] {
        play.load_scene(scene).unwrap();
        assert_eq!(play.x_of(POST), 3.0);
        assert_eq!(play.count_named("Crate"), 1);
    }
}

#[test]
fn a_save_that_cannot_be_written_says_why() {
    let mut play = Play::new();
    play.open_empty_scene("empty").unwrap();
    let taken = "game://scenes/taken.scene.json";
    std::fs::create_dir(play.disk.game().join("scenes/taken.scene.json")).unwrap();
    let error = play.save_scene(taken).err().unwrap();
    assert_eq!(error.code, ErrorCode::IoFailed);
    let error = play.save_scene(LAMP).err().unwrap();
    assert!(error.message.contains("has the wrong name"), "{error}");
}

#[test]
fn only_the_picked_entities_are_saved() {
    let mut play = Play::new();
    play.edit_x(POST, 3.0);
    play.edit_x(CRATE, 4.0);
    play.save_entities(ARENA, &[uuid(POST)]).unwrap();
    assert_eq!(play.scene_edits().len(), 1);
    let saved = play.read_saved_scene().unwrap();
    let x_in_file = |last| {
        let entity = saved.entities().find_by_uuid(uuid(last)).unwrap();
        saved.expect::<Transform>(entity).position.x
    };
    assert_eq!((x_in_file(POST), x_in_file(CRATE)), (3.0, 5.0));
}

#[test]
fn the_scene_as_saved_is_kept_until_a_file_is_written() {
    let mut play = Play::new();
    let crate_x = |play: &mut Play| {
        let saved = play.find_saved_scene().unwrap();
        let entity = saved.entities().find_by_uuid(uuid(CRATE)).unwrap();
        saved.expect::<Transform>(entity).position.x
    };
    play.edit_x(CRATE, 4.0);
    assert_eq!(crate_x(&mut play), 5.0);
    play.save_scene(ARENA).unwrap();
    assert_eq!(crate_x(&mut play), 4.0);
}

#[test]
fn changing_the_edits_moves_only_what_differs() {
    let mut play = Play::new();
    play.edit_x(POST, 3.0);
    let before = play.scene_edits().clone();
    play.edit_x(CRATE, 4.0);
    play.walk(0, 10);
    let hero = play.count_named("Hero");
    play.change_scene_edits_to(before).unwrap();
    assert_eq!((play.x_of(POST), play.x_of(CRATE)), (3.0, 5.0));
    assert_eq!(play.count_named("Hero"), hero);
    assert_eq!(play.scene_edits().len(), 1);
}

#[test]
fn both_scenes_with_unsaved_edits_are_listed() {
    let mut play = Play::new();
    play.edit_x(POST, 3.0);
    play.walk(0, 3);
    assert_eq!(play.unsaved_scenes().len(), 1);
    play.world
        .send_request(plana_gameplay::game_state::SceneLoadRequest {
            path: Some(ScenePath::from_text(CAVE)),
            ..Default::default()
        });
    play.walk(0, 2);
    play.edit_x(4, 1.0);
    let listed = play.unsaved_scenes();
    let paths: Vec<_> = listed.iter().map(|scene| scene.path).collect();
    assert_eq!(paths, [Some(ARENA), Some(CAVE)]);
}

#[test]
fn a_scene_saved_under_another_name_goes_on_there() {
    let mut play = start();
    play.edit_x(POST, 3.0);
    play.edit_x(CRATE, 4.0);
    play.save_entities(COPY, &[uuid(POST)]).unwrap();
    play.continue_scene_in(COPY, &[uuid(CRATE)]);
    assert_eq!(play.scene_path(), Some(COPY));
    assert_eq!(play.scene_edits().len(), 1);
    write_scene(&play, &arena_with("Lantern", 6.0));
    assert_eq!(files_reloaded_in_a_frame(&mut play), 0);
    write(
        &play.disk.game(),
        "scenes/copy.scene.json",
        &arena_with("Lantern", 6.0),
    );
    assert_eq!(files_reloaded_in_a_frame(&mut play), 1);
    assert_eq!(play.x_of(CRATE), 4.0);
}

#[test]
fn a_changed_prefab_file_reaches_its_instances_and_not_their_unsaved_edits() {
    let mut play = start_with_placed_lamp();
    play.frames(1);
    assert_eq!(bulb_x(&play), 1.0);
    write_lamp(&play, &lamp(2.0));
    assert_eq!(files_reloaded_in_a_frame(&mut play), 1);
    assert_eq!(bulb_x(&play), 2.0);

    edit_bulb_x(&mut play, 4.0);
    write_lamp(&play, &lamp(3.0));
    assert_eq!(files_reloaded_in_a_frame(&mut play), 1);
    assert_eq!(bulb_x(&play), 4.0);
}

#[test]
fn saving_a_scene_writes_the_prefab_whose_instance_was_edited() {
    let mut play = start_with_placed_lamp();
    play.frames(1);
    edit_bulb_x(&mut play, 4.0);
    let edits = play.scene_edits().clone();
    assert_eq!(
        play.prefab_files_of_save(edits),
        [PrefabPath::from_text(LAMP)]
    );
    let saved = play.save_scene(ARENA).unwrap();
    assert_eq!(saved.prefabs.len(), 1);
    assert_eq!(saved.prefabs[0].instance_count, 1);
    assert!(play.scene_edits().is_empty());
    assert_eq!(files_reloaded_in_a_frame(&mut play), 0);
    play.load_scene(ARENA).unwrap();
    assert_eq!(bulb_x(&play), 4.0);
}

#[test]
fn a_prefab_opens_by_itself_and_is_saved_as_one() {
    let mut play = start();
    write_lamp(&play, &lamp(1.0));
    play.load_scene(LAMP).unwrap();
    assert_eq!(play.find_open_prefab_root(), play.entity(LAMP_ROOT));
    play.edit_x(BULB, 1.5);
    let error = play.save_scene(COPY).err().unwrap();
    assert!(error.message.contains("has the wrong name"), "{error}");
    play.save_scene(LAMP).unwrap();
    assert!(play.scene_edits().is_empty());
    assert_eq!(read(&play, LAMP)["entities"].elements().len(), 2);

    // Two roots are no prefab.
    let mut two_roots = lamp(2.0);
    let entities = two_roots.get_mut("entities");
    if let Some(Json::Array(entities)) = entities {
        let components = entities[1].get_mut("components").unwrap();
        components.remove("ChildOf");
    }
    write_lamp(&play, &two_roots);
    assert_eq!(files_reloaded_in_a_frame(&mut play), 0);
    let bulb = play.entity(BULB).unwrap();
    assert!(play.world.has::<ChildOf>(bulb));
    play.load_scene(LAMP).unwrap_err();
    assert_eq!(play.x_of(BULB), 1.5);

    write_lamp(&play, &lamp(4.0));
    assert_eq!(files_reloaded_in_a_frame(&mut play), 1);
    assert_eq!(play.x_of(BULB), 4.0);

    play.load_scene(ARENA).unwrap();
    assert_eq!(play.find_open_prefab_root(), None);
}

#[test]
fn an_open_variant_shows_the_parts_of_its_base_and_saves_what_differs() {
    let mut play = start();
    write_lamp(&play, &lamp(1.0));
    let variant = variant_of_lamp(None);
    write(&play.disk.game(), "prefabs/tall_lamp.prefab.json", &variant);
    play.load_scene(TALL_LAMP).unwrap();
    assert_eq!(bulb_x(&play), 1.0);

    write_lamp(&play, &lamp(2.0));
    assert_eq!(files_reloaded_in_a_frame(&mut play), 1);
    assert_eq!(bulb_x(&play), 2.0);

    edit_bulb_x(&mut play, 3.0);
    play.save_scene(TALL_LAMP).unwrap();
    let expected = variant_of_lamp(Some(3.0));
    assert_eq!(&read(&play, TALL_LAMP)["entities"], &expected["entities"]);
    write_lamp(&play, &lamp(4.0));
    assert_eq!(files_reloaded_in_a_frame(&mut play), 1);
    assert_eq!(bulb_x(&play), 3.0);
}

#[test]
fn a_tuning_file_changed_during_a_replay_counts_after_it() {
    let disk = Disk::new();
    let game = disk.game();
    write(&game, "tuning/hero.json", &hero_speed(5.0));
    let mut play = Play::on(disk, |config| config.hot_reload = true);
    play.walk(0, 30);
    let recording = play.build_replay().unwrap();
    write(&game, "tuning/hero.json", &hero_speed(7.0));
    play.frames(1);
    assert_eq!(play.speed(), 7.0);

    play.start_replay(&recording, None).unwrap();
    play.frames(1);
    assert_eq!(play.speed(), 5.0);
    write(&game, "tuning/hero.json", &hero_speed(8.0));
    play.frames(1);
    assert!(play.is_replaying());
    play.stop_replay();
    assert_eq!(play.speed(), 8.0);
}
fn hero_speed(mps: f64) -> Json {
    json_object! { "schema_version": 1, "values": json_object! { "speed_mps": mps } }
}

#[cfg(unix)]
#[test]
fn the_error_of_a_source_that_is_deleted_goes_with_it() {
    use std::os::unix::fs::PermissionsExt as _;
    use std::time::{Duration, Instant};

    const BROKEN: &str = "game://textures/broken.png";
    let disk = Disk::new();
    let folder = disk.folder.path().to_owned();
    let image = disk.game().join("textures/broken.png");
    std::fs::create_dir_all(disk.game().join("textures")).unwrap();
    std::fs::create_dir_all(disk.game().join("cooked")).unwrap();
    std::fs::write(&image, "no image").unwrap();
    std::fs::write(disk.game().join("cooked/cooked_sources.json"), "{}").unwrap();
    // Reports what `plana_cooker` does: a source that never cooked is not in its record, so it is not "deleted".
    let report = folder.join("report.json");
    let write_report = |failed: &str| {
        let text = format!(r#"{{"cooked": [], "failed": {{{failed}}}, "deleted": []}}"#);
        std::fs::write(&report, text).unwrap();
    };
    write_report(&format!(r#""{BROKEN}": "not an image""#));
    let cooker = folder.join("cooker.sh");
    let runs = folder.join("runs");
    let script = format!(
        "#!/bin/sh\necho run >> '{}'\ncat '{}'\n",
        runs.display(),
        report.display()
    );
    std::fs::write(&cooker, script).unwrap();
    std::fs::set_permissions(&cooker, std::fs::Permissions::from_mode(0o755)).unwrap();

    let mut play = Play::on(disk, |config| {
        config.hot_reload = true;
        config.asset_cooker = Some(cooker);
    });
    let mut frames_until = |limit_sec: u64, is_done: &dyn Fn(&Play) -> bool| {
        let start = Instant::now();
        while !is_done(&play) && start.elapsed() < Duration::from_secs(limit_sec) {
            play.frames(1);
            std::thread::sleep(Duration::from_millis(10));
        }
        is_done(&play)
    };
    let is_told = |play: &Play| play.file_problems().contains_key(BROKEN);
    assert!(frames_until(60, &is_told));

    let run_count = || {
        std::fs::read_to_string(&runs)
            .unwrap_or_default()
            .lines()
            .count()
    };
    let runs_before = run_count();
    write_report("");
    std::fs::remove_file(&image).unwrap();
    assert!(frames_until(60, &|_| run_count() > runs_before));
    assert!(
        frames_until(5, &|play| !is_told(play)),
        "the file is gone, and its error is still told"
    );
}

const CRATE_FILE: &str = "game://scenes/arena.scene/Crate.entity.json";
const POST_FILE: &str = "game://scenes/arena.scene/Post.entity.json";

fn put_entity(play: &Play, last: u8, name: &str, x: f64) {
    let entity = entity(last, name, json_object! { "Transform": at(x) });
    let file = json_object! { "entities": Json::from(vec![entity]) };
    let path = format!("scenes/arena.scene/{name}.entity.json");
    write(&play.disk.game(), &path, &file);
}

#[test]
fn entity_files_that_others_add_change_and_delete_reach_the_running_game() {
    let mut play = start();
    play.frames(1);
    put_entity(&play, 9, "Barrel", 1.0);
    put_entity(&play, CRATE, "Crate", 6.0);
    // The scene is read once, with both files.
    assert_eq!(files_reloaded_in_a_frame(&mut play), 1);
    assert_eq!(play.x_of(9), 1.0);
    assert_eq!(play.x_of(CRATE), 6.0);

    put_entity(&play, 9, "Barrel", 2.0);
    assert_eq!(files_reloaded_in_a_frame(&mut play), 1);
    assert_eq!(play.x_of(9), 2.0);

    play.files().remove_file(POST_FILE).unwrap();
    play.frames(6);
    assert_eq!(play.entity(POST), None);
    assert!(play.file_problems().is_empty());
}

#[test]
fn an_entity_file_broken_from_outside_leaves_the_scene_as_it_is_until_it_is_right() {
    let mut play = start();
    write_text(&play, CRATE_FILE, "<<<<<<< HEAD");
    play.frames(6);
    let problem = &play.file_problems()[ARENA];
    assert!(problem.contains("Crate.entity.json"), "{problem}");
    assert_eq!(play.count_named("Crate"), 1);
    put_entity(&play, CRATE, "Crate", 6.0);
    play.frames(6);
    assert!(play.file_problems().is_empty());
    assert_eq!(play.x_of(CRATE), 6.0);
}

#[test]
fn a_save_writes_only_the_file_of_the_entity_that_was_edited() {
    let mut play = start();
    let header = play.files().read(ARENA).unwrap();
    // As someone else formats it: a save of another entity leaves it alone.
    let post = play.files().read(POST_FILE).unwrap();
    let post = String::from_utf8(post).unwrap() + "\n";
    write_text(&play, POST_FILE, &post);
    play.frames(1);
    play.edit_x(CRATE, 3.0);
    let writes = play.files().write_count();
    play.save_scene(ARENA).unwrap();
    let written = play.files().list_files_written_since(writes);
    assert_eq!(written.len(), 1, "{written:?}");
    assert!(written[0].ends_with("Crate.entity.json"));
    assert_eq!(play.files().read(ARENA).unwrap(), header);
    assert_eq!(files_reloaded_in_a_frame(&mut play), 0);
}

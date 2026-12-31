//! The second play of a large level begins from the file that the first one wrote, and is the same play.

use std::fs;
use std::path::PathBuf;

use plana_core::asset_path::PrefabPath;
use plana_core::files::Files as _;
use plana_core::json_object;
use plana_core::math::Quat;
use plana_core::string_id::StringId;
use plana_gameplay::save_game::{LoadGameRequest, SaveGameRequest};
use plana_platform::pak::{PakSource, write_pak};
use plana_runtime::config::InputRecording;
use plana_world::components::Transform;
use plana_world::entity::EntityId;
use plana_world::prefab::SpawnOptions;

use crate::arena::{ARENA, Disk, Play, wait_until};
use crate::streaming::{
    COLUMNS, CRATE, FAST_MPS, OTHER, ROWS, at, block_in_row, boxed, entity, find, frames_for,
    play_town, run, uuid, write_town,
};

fn index_files(disk: &Disk) -> Vec<PathBuf> {
    let folders = fs::read_dir(disk.game().join("cooked/levels"));
    let folders = folders.into_iter().flatten().flatten();
    let files = folders.map(|folder| folder.path().join("index.json"));
    files.filter(|file| file.exists()).collect()
}

pub fn play_on(disk: Disk) -> Play {
    let mut play = Play::on(disk, |config| {
        config.input_recording = InputRecording::InputAndKeyframes;
    });
    play.set_speed(FAST_MPS);
    play
}
pub fn began_from_file(play: &Play) -> bool {
    play.world.entities().parked_count() > 0
}
/// Everything in the world and out of it, with the places of all in the entity table.
fn all_of(play: &mut Play) -> (Vec<EntityId>, String) {
    let ids = play.world.entities().all_with_parked();
    let state = play.with_whole_level(|play| play.simulation_state_hash());
    (ids, state)
}
/// What every test plays.
fn drive(play: &mut Play) {
    run(play, 1.0, frames_for(900.0));
    run(play, -1.0, frames_for(500.0));
}

#[test]
fn a_play_from_the_file_is_the_same_play() {
    let lamp = json_object! {
        "Transform": at(20.0, 4.0, -1500.0), "PointLight": json_object! { "range_m": 30.0 },
    };
    let mut first = play_town(ROWS, vec![entity(uuid(OTHER, 1), "Lamp", lamp)]);
    assert!(!began_from_file(&first));
    first.frames(1);
    let started = all_of(&mut first);
    drive(&mut first);
    let hash = first.simulation_state_hash();
    let in_world = first.world.entities().count();
    let ended = all_of(&mut first);
    let recording = first.build_replay().unwrap();
    wait_until(|| !index_files(&first.disk).is_empty());

    let mut second = play_on(first.disk);
    assert!(began_from_file(&second));
    second.frames(1);
    assert!(all_of(&mut second) == started, "the first ticks differ");
    drive(&mut second);
    assert_eq!(second.simulation_state_hash(), hash);
    assert_eq!(second.world.entities().count(), in_world);
    assert!(all_of(&mut second) == ended, "the plays end differently");

    let length_sec = second.rewind_position().length_sec;
    for time_sec in [length_sec * 0.4, 0.0, length_sec] {
        second.rewind(time_sec);
    }
    assert_eq!(second.simulation_state_hash(), hash);
    for recording in [recording, second.build_replay().unwrap()] {
        assert!(recording["unreplayable_changes"].is_empty());
        second.start_replay(&recording, Some(0.0)).unwrap();
        second.watch();
        assert_eq!(second.matches_recording(), Some(true));
        assert_eq!(second.simulation_state_hash(), hash);
    }
}

#[test]
fn a_replay_begins_from_the_file_unless_the_scene_changed() {
    let mut play = play_on(disk_with_file(Vec::new()));
    drive(&mut play);
    let recording = play.build_replay().unwrap();
    let mut watcher = play_on(play.disk);
    watcher.set_paused(true);
    watcher.frames(1);
    watcher.start_replay(&recording, Some(0.0)).unwrap();
    assert!(began_from_file(&watcher));
    watcher.watch();
    assert_eq!(watcher.matches_recording(), Some(true));

    let mut scene = watcher.runtime.files().read_json(ARENA).unwrap();
    scene.set("scene_name", "Another town");
    let text = scene.to_canonical_text();
    watcher.runtime.files().write(ARENA, &text).unwrap();
    let refused = watcher.start_replay(&recording, None).err().unwrap();
    assert!(refused.message.contains("changed since"), "{refused}");
}

/// A town that has its file.
pub fn disk_with_file(others: Vec<plana_core::json::Json>) -> Disk {
    let mut play = play_town(ROWS, others);
    play.frames(1);
    wait_until(|| !index_files(&play.disk).is_empty());
    play.runtime.set_paused(true);
    play.disk
}

#[test]
fn what_the_game_changed_outlives_its_place_in_the_file() {
    let mut play = play_on(disk_with_file(Vec::new()));
    play.frames(5);
    let (moved, gone, near) = (uuid(1, 1), uuid(1, 2), uuid(1, 3));
    let entity = find(&play, moved).unwrap();
    let mut place = play.world.get_mut::<Transform>(entity).unwrap();
    place.edit(|place| place.position.y = 7.0);
    let destroyed = find(&play, gone).unwrap();
    play.world.despawn(destroyed);

    let unchanged = find(&play, near).unwrap();
    // Turned so little that it is 0 degrees to a person.
    let turned = find(&play, uuid(1, 4)).unwrap();
    let mut place = play.world.get_mut::<Transform>(turned).unwrap();
    place.edit(|place| place.rotation = Quat::from_rotation_y(1e-7));
    let barely_turned = play.world.expect::<Transform>(turned).rotation;
    let before = play.world.expect::<Transform>(unchanged).clone();
    for _ in 0..2 {
        run(&mut play, 1.0, frames_for(900.0));
        assert!(play.world.entities().is_parked(moved));
        let parked = play.with_whole_level(|play| play.simulation_state_hash());
        assert_eq!(
            parked,
            play.with_whole_level(|play| play.simulation_state_hash())
        );
        run(&mut play, -1.0, frames_for(900.0));
        assert_eq!(find(&play, moved), Some(entity));
        assert_eq!(play.world.expect::<Transform>(entity).position.y, 7.0);
        assert!(find(&play, gone).is_none() && !play.world.entities().is_parked(gone));
        assert_eq!(*play.world.expect::<Transform>(unchanged), before);
        let rotation = play.world.expect::<Transform>(turned).rotation;
        assert_eq!(rotation, barely_turned);
    }
}

#[test]
fn what_stayed_as_it_was_is_not_kept_in_memory_once_it_is_far_again() {
    let mut play = play_on(disk_with_file(Vec::new()));
    let kept = |play: &Play| {
        let world = &play.inspect_performance(1)["world"];
        world["parked_in_memory"].as_u64().unwrap()
    };
    play.frames(5);
    let near = uuid(1, 3);
    assert!(find(&play, near).is_some());
    run(&mut play, 1.0, frames_for(900.0));
    assert!(play.world.entities().is_parked(near));
    // The crates fell to the ground, one beside each block of many parts.
    let crates = (ROWS * COLUMNS) as u64;
    wait_until(|| {
        play.frames(1);
        kept(&play) <= crates
    });
}

#[test]
fn a_changed_scene_is_read_from_its_own_files() {
    let disk = disk_with_file(Vec::new());
    let post = json_object! { "Transform": at(4.0, 0.0, -2000.0), "Mesh": boxed() };
    write_town(&disk, ROWS, vec![entity(uuid(OTHER, 7), "Post", post)]);
    let mut play = play_on(disk);
    assert!(!began_from_file(&play));
    play.frames(1);
    assert!(play.world.entities().is_parked(uuid(OTHER, 7)));
    let index = index_files(&play.disk).remove(0);
    wait_until(|| {
        fs::read_to_string(&index)
            .unwrap()
            .contains(&uuid(OTHER, 7).to_string())
    });
    assert!(began_from_file(&play_on(play.disk)));
}

#[test]
fn a_changed_prefab_is_no_part_of_the_file() {
    let disk = disk_with_file(Vec::new());
    let path = disk.game().join("prefabs/block.prefab.json");
    let text = fs::read_to_string(&path).unwrap();
    fs::write(&path, text.replace("Part 5", "Portal 5")).unwrap();
    assert!(!began_from_file(&play_on(disk)));
}

#[test]
fn whoever_pauses_or_edits_before_the_first_tick_has_the_whole_level() {
    let mut play = play_on(disk_with_file(Vec::new()));
    assert!(began_from_file(&play));
    play.set_paused(true);
    assert_eq!(play.world.entities().parked_count(), 0);
    let far = uuid(CRATE, 200);
    let entity = find(&play, far).unwrap();
    let (world, edits) = play.runtime.world_and_edits();
    let mut place = world.get_mut::<Transform>(entity).unwrap();
    place.edit(|place| place.position.x = 3.0);
    edits.record_fields(world, entity, "Transform", &["position"]);
    play.set_paused(false);
    play.frames(1);
    play.with_whole_level(|play| {
        assert_eq!(play.world.expect::<Transform>(entity).position.x, 3.0);
    });
    let again = play_on(play.disk);
    assert!(began_from_file(&again), "an edit is no part of the file");
}

#[test]
fn a_stop_brings_the_whole_level() {
    let mut play = play_on(disk_with_file(Vec::new()));
    assert!(began_from_file(&play));
    run(&mut play, 1.0, frames_for(300.0));
    play.stop_play().unwrap();
    assert_eq!(play.world.entities().parked_count(), 0);
    assert!(find(&play, uuid(CRATE, 200)).is_some());
}

#[test]
fn what_the_game_asked_for_before_a_pause_is_still_made() {
    let mut play = play_on(disk_with_file(Vec::new()));
    assert!(began_from_file(&play));
    let block = PrefabPath::from_text("game://prefabs/block.prefab.json");
    let commands = play.world.commands();
    let [first, second] = [(); 2].map(|()| commands.spawn_prefab(&block, SpawnOptions::default()));
    play.set_paused(true);
    let third = play.world.commands();
    let third = third.spawn_prefab(&block, SpawnOptions::default());
    play.set_paused(false);
    play.frames(2);
    let entities = play.world.entities();
    let made = [first, second, third].map(|it| entities.resolve(&it).unwrap());
    assert!(made[0] != made[1] && made[1] != made[2]);
}

#[test]
fn a_level_that_is_near_as_a_whole_has_no_file() {
    let mut play = play_town(3, Vec::new());
    play.frames(120);
    assert_eq!(play.world.entities().parked_count(), 0);
    assert_eq!(index_files(&play.disk), [] as [PathBuf; 0]);
}

#[test]
fn a_save_finds_what_is_only_in_the_file() {
    let kept = uuid(OTHER, 1);
    let chest = json_object! {
        "Transform": at(0.0, 0.0, -2000.0), "Mesh": boxed(), "Saved": json_object! {},
    };
    let mut play = play_on(disk_with_file(vec![entity(kept, "Chest", chest)]));
    play.frames(5);
    let slot = StringId::new("one");
    play.world.send_request(SaveGameRequest { slot });
    play.frames(2);
    let save = fs::read_to_string(play.disk.folder.path().join("save/one.save.json")).unwrap();
    assert!(save.contains(&kept.to_string()));
    play.world.send_request(LoadGameRequest { slot });
    play.frames(5);
    assert!(play.world.entities().is_parked(kept));
    assert!(find(&play, block_in_row(0)).is_some());
}

#[test]
fn a_package_plays_the_level_from_its_file() {
    let disk = disk_with_file(Vec::new());
    let program = disk.folder.path().join("program");
    let source = PakSource {
        alias: "game".to_owned(),
        folder: disk.game(),
        ..PakSource::default()
    };
    write_pak(&program.join("Data/game.pak"), &[source]).unwrap();
    fs::remove_dir_all(disk.game()).unwrap();
    let mut play = Play::on(disk, |config| {
        config.files.game_content_root = None;
        config.files.executable_folder = program;
    });
    assert!(began_from_file(&play));
    play.set_speed(FAST_MPS);
    drive(&mut play);
    assert!(find(&play, block_in_row(6)).is_some());
}

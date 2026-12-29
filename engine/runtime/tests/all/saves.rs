use plana_core::files::Files;
use plana_core::json_object;
use plana_core::string_id::StringId;
use plana_gameplay::game_state::{GameStateChangeRequest, SceneLoadRequest};
use plana_gameplay::save_game::{
    DeleteSaveRequest, LoadGameRequest, SaveGameRequest, SaveSlotResultMessage, SaveSlots,
};
use plana_runtime::runtime::Runtime;
use plana_world::player_settings::{SoundSettings, SoundSettingsRequest};

use crate::arena::{ARENA, ArenaGame, CAVE, CRATE, Play};

fn id(text: &str) -> StringId {
    StringId::new(text)
}
fn save(play: &mut Play, slot: &str) {
    play.world.send_request(SaveGameRequest { slot: id(slot) });
    play.frames(1);
}
fn load(play: &mut Play, slot: &str) {
    play.world.send_request(LoadGameRequest { slot: id(slot) });
    play.frames(1);
}
fn slots(play: &Play) -> Vec<String> {
    let slots = play.world.resource::<SaveSlots>().unwrap();
    slots
        .slots
        .iter()
        .map(|item| item.slot.to_string())
        .collect()
}
/// The answers that the game reads in the next frame.
fn answers(play: &mut Play) -> Vec<String> {
    play.frames(1);
    let answers = play.world.messages::<SaveSlotResultMessage>();
    answers
        .iter()
        .map(|answer| answer.error.clone().unwrap_or_default())
        .collect()
}

#[test]
fn a_loaded_game_goes_on_where_it_was_saved() {
    let mut play = Play::new();
    play.walk(0, 40);
    play.world
        .send_request(GameStateChangeRequest { next: id("Second") });
    save(&mut play, "auto");
    assert_eq!(answers(&mut play), [""]);
    assert_eq!(slots(&play), ["auto"]);
    let (sparks, crate_x) = (play.score(), play.x_of(CRATE));
    let steps = |play: &Play| {
        let heroes = play.world.query::<&crate::arena::Hero>();
        heroes.iter().map(|hero| hero.steps).collect::<Vec<_>>()
    };
    let walked = steps(&play);
    assert_eq!(walked, [40]);

    play.walk(40, 40);
    play.world.send_request(SceneLoadRequest {
        path: Some(plana_core::asset_path::ScenePath::from_text(CAVE)),
        ..SceneLoadRequest::default()
    });
    play.frames(1);
    assert_eq!(play.scene_path(), Some(CAVE));
    load(&mut play, "auto");
    assert_eq!(play.scene_path(), Some(ARENA));
    assert_eq!((play.score(), play.x_of(CRATE)), (sparks, crate_x));
    assert_eq!(steps(&play), walked);
    assert_eq!(play.count_players(), 1);
    play.frames(1);
    assert_eq!(play.state(), "Second");
    // The player steers the hero of the save.
    play.walk(0, 5);
    assert_eq!(steps(&play), [45]);
}

#[test]
fn a_save_request_that_cannot_be_done_says_why() {
    let mut play = Play::new();
    play.walk(0, 5);
    load(&mut play, "none");
    assert!(answers(&mut play)[0].contains("none"));

    save(&mut play, "one");
    play.frames(1);
    play.world.send_request(SaveGameRequest { slot: id("one") });
    load(&mut play, "one");
    let problems = answers(&mut play);
    assert_eq!(problems.len(), 2);
    assert!(problems[0].contains("also loads the slot"), "{problems:?}");
    assert_eq!(problems[1], "");

    play.world
        .send_request(DeleteSaveRequest { slot: id("one") });
    play.frames(2);
    assert_eq!(slots(&play), [""; 0]);
    assert!(!play.files().exists("save://one.save.json"));

    play.open_empty_scene("empty").unwrap();
    save(&mut play, "two");
    assert!(answers(&mut play)[0].contains("no scene is loaded"));
}

#[test]
fn a_replay_repeats_the_answers_and_leaves_the_files_alone() {
    let mut play = Play::new();
    play.walk(0, 5);
    save(&mut play, "auto");
    play.walk(5, 5);
    let recording = play.build_replay().unwrap();
    play.files().remove_file("save://auto.save.json").unwrap();

    play.start_replay(&recording, None).unwrap();
    play.watch();
    assert_eq!(play.matches_recording(), Some(true));
    assert_eq!(slots(&play), ["auto"]);
    assert!(!play.files().exists("save://auto.save.json"));
    // Playing on looks at the files again.
    play.set_paused(false);
    play.frames(2);
    assert_eq!(slots(&play), [""; 0]);
}

#[test]
fn a_play_that_began_with_a_save_replays_from_it() {
    let mut play = Play::new();
    play.walk(0, 40);
    save(&mut play, "auto");
    load(&mut play, "auto");
    play.walk(0, 30);
    let recording = play.build_replay().unwrap();
    assert!(recording.contains("start_save"));
    play.start_replay(&recording, Some(0.0)).unwrap();
    play.watch();
    assert_eq!(play.matches_recording(), Some(true));
}

#[test]
fn the_settings_of_the_player_are_kept_for_the_next_start() {
    let mut play = Play::new();
    play.walk(0, 5);
    let recording = play.build_replay().unwrap();
    let volume = json_object! { "master_volume": 0.25 };
    play.send_recorded_request("SoundSettingsRequest", &volume)
        .unwrap();
    play.frames(2);
    let heard = |play: &Runtime| play.world.resource::<SoundSettings>().unwrap().clone();
    let chosen = heard(&play);
    assert_ne!(chosen, SoundSettings::default());
    let file = play.files().read_json("save://settings.json").unwrap();
    assert!(file.is_object());

    // They are no part of the play that a replay repeats.
    play.start_replay(&recording, None).unwrap();
    play.watch();
    assert_eq!(heard(&play), chosen);

    let next = Runtime::new(play.disk.config(), Some(Box::new(ArenaGame))).unwrap();
    assert_eq!(heard(&next), chosen);
}

#[test]
fn a_volume_asked_for_past_its_limit_does_not_lose_the_settings() {
    let mut play = Play::new();
    play.world.send_request(SoundSettingsRequest {
        music_volume: Some(0.5),
        ..SoundSettingsRequest::default()
    });
    play.frames(2);
    assert_eq!(sound_settings(&play).music_volume, 0.5);
    let quieter = 0.0 - 0.1;
    play.world.send_request(SoundSettingsRequest {
        master_volume: Some(quieter),
        ..SoundSettingsRequest::default()
    });
    play.frames(2);
    assert!(play.files().exists("save://settings.json"));

    let sound = sound_settings(&play);
    assert_eq!((sound.master_volume, sound.music_volume), (0.0, 0.5));
    // A request that is no number changes nothing.
    play.world.send_request(SoundSettingsRequest {
        ui_volume: Some(f32::NAN),
        ..SoundSettingsRequest::default()
    });
    play.frames(2);
    assert_eq!(sound_settings(&play).ui_volume, sound.ui_volume);

    let next = Runtime::new(play.disk.config(), Some(Box::new(ArenaGame))).unwrap();
    assert_eq!(
        sound_settings(&next).music_volume,
        0.5,
        "the next start threw all settings away"
    );
}
fn sound_settings(play: &Runtime) -> SoundSettings {
    play.world.resource::<SoundSettings>().unwrap().clone()
}

//! Pauses, saves and scene loads that a game asks for, in a whole engine with replays and rewinds.

use std::cell::Cell;
use std::fmt::Write as _;
use std::rc::Rc;

use plana_core::asset_path::ScenePath;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::Vec3;
use plana_core::reflect::{FieldFilter, NamedEnum};
use plana_core::string_id::StringId;
use plana_gameplay::game::{Game, GameSystems, GameTypes};
use plana_gameplay::game_state::{
    GamePauseRequest, GameStart, GameStateChangeRequest, SceneLoadRequest,
};
use plana_gameplay::kinematic_mover::MoverMoveRequest;
use plana_gameplay::save_game::{
    DeleteSaveRequest, LoadGameRequest, SaveGameRequest, SaveSlotOperation, SaveSlotResultMessage,
    SaveSlots,
};
use plana_platform::files::Files;
use plana_world::components::Transform;
use plana_world::entity::EntityId;
use plana_world::system::SystemStage::{Extract, Gameplay, Input};
use plana_world::time::{FixedTime, TimePause};
use plana_world::world::params::{Messages, Res, ResMut};
use plana_world::world::{Request, World};
use plana_world::{Reflect, Resource};

use crate::arena::{
    ARENA, ArenaGame, CAVE, CRATE, Disk, Pause, Play, Round, Score, at, entity, write,
};

/// What happened, in order; one text for the whole play
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Keep)]
struct Diary {
    text: String,
}

/// What a scene heard of its save slots
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
struct Answers {
    text: String,
    pause_ticks: u32,
}

/// The arena with a pause menu, whose game writes down what it hears.
struct FlowGame;
impl Game for FlowGame {
    fn name(&self) -> &'static str {
        "flow"
    }
    fn register_types(&self, types: &mut GameTypes) {
        ArenaGame.register_types(types);
        types.resource::<Diary>();
        types.resource::<Answers>();
    }
    fn add_systems(&self, systems: &mut GameSystems) {
        ArenaGame.add_systems(systems);
        systems.on_enter(Pause::Menu, enter_menu);
        systems.on_exit(Pause::Menu, leave_menu);
        systems.add(Gameplay, count_in_menu).only_in(Pause::Menu);
        systems.add(Gameplay, hear_answers).after(count_in_menu);
    }
}
fn enter_menu(mut diary: ResMut<Diary>) {
    diary.text += "+Menu";
}
fn leave_menu(mut diary: ResMut<Diary>) {
    diary.text += "-Menu";
}
fn count_in_menu(mut answers: ResMut<Answers>, time: Res<FixedTime>) {
    answers.pause_ticks += u32::from(time.pause == TimePause::ByGame);
}
fn hear_answers(heard: Messages<SaveSlotResultMessage>, mut answers: ResMut<Answers>) {
    for answer in heard.iter() {
        let outcome = if answer.succeeded() { "ok" } else { "failed" };
        let operation = match answer.operation {
            SaveSlotOperation::Save => "Save",
            SaveSlotOperation::Load => "Load",
            SaveSlotOperation::Delete => "Delete",
        };
        let _ = write!(answers.text, "{operation} {} {outcome};", answer.slot);
    }
}

fn id(text: &str) -> StringId {
    StringId::new(text)
}
fn flow() -> Play {
    let disk = Disk::new();
    let config = disk.config();
    Play::play_game(FlowGame, disk, config)
}

impl Play {
    /// From outside the game, so a replay asks again.
    fn ask<T: Request>(&mut self, request: T) {
        let fields = request.to_json(FieldFilter::Saved);
        self.send_recorded_request(T::NAME, &fields).unwrap();
    }
    fn save(&mut self, slot: &str) {
        self.ask(SaveGameRequest { slot: id(slot) });
    }
    fn load(&mut self, slot: &str) {
        self.ask(LoadGameRequest { slot: id(slot) });
    }
    fn restart_scene(&mut self) {
        self.ask(SceneLoadRequest::default());
        self.frames(1);
    }
    fn go_to(&mut self, state: impl NamedEnum) {
        self.ask(GameStateChangeRequest::to(state));
        self.frames(2);
    }
    fn open_menu(&mut self) {
        self.ask(GamePauseRequest::to(Pause::Menu));
        self.frames(2);
        assert!(self.is_paused_by_game());
    }
    fn close_menu(&mut self) {
        self.ask(GamePauseRequest::resume());
        self.frames(2);
        assert!(!self.is_paused_by_game());
    }
    fn diary(&self) -> &str {
        &self.world.resource::<Diary>().unwrap().text
    }
    fn write_diary(&mut self, text: &str) {
        self.world.resource_mut::<Diary>().unwrap().text = text.to_owned();
    }
    fn answers(&self) -> &str {
        &self.world.resource::<Answers>().unwrap().text
    }
    fn has_slot(&self, slot: &str) -> bool {
        let slots = self.world.resource::<SaveSlots>().unwrap();
        slots.find(id(slot)).is_some()
    }
    fn has_save_file(&self, slot: &str) -> bool {
        self.files().exists(&format!("save://{slot}.save.json"))
    }
    /// Repeats the recording, which must end as it was recorded.
    #[track_caller]
    fn repeat(&mut self, recording: &Json) {
        self.start_replay(recording, None).unwrap();
        self.watch();
        assert_eq!(self.matches_recording(), Some(true));
    }
    fn set_sparks(&mut self, sparks: u32) {
        self.world.resource_mut::<Score>().unwrap().sparks = sparks;
    }
}

#[test]
fn a_play_that_begins_in_a_pause_replays_from_that_pause() {
    for new_code in [false, true] {
        let mut play = flow();
        play.go_to(Round::First);
        play.open_menu();
        if new_code {
            play.swap_game(Some(Box::new(FlowGame))).unwrap();
            play.frames(1);
        } else {
            play.restart_scene();
            play.frames(3);
        }
        assert!(play.is_paused_by_game());
        assert_eq!(play.diary(), "+Menu");
        play.close_menu();
        assert_eq!(play.diary(), "+Menu-Menu");
        let recording = play.build_replay().unwrap();
        if !new_code {
            assert_eq!(recording.str_or("StartGamePause", ""), "Menu");
        }
        play.go_to(Round::Second);
        play.repeat(&recording);
        assert_eq!(play.diary(), "+Menu-Menu");
    }
}

#[test]
fn a_replay_pauses_where_the_game_did_whatever_state_it_starts_from() {
    let mut play = flow();
    play.go_to(Round::Second);
    play.restart_scene();
    play.frames(5);
    play.open_menu();
    play.frames(7);
    play.set_paused(true);
    play.frames(3);
    play.set_paused(false);
    play.close_menu();
    play.frames(5);
    let ticks = play.world.resource::<Answers>().unwrap().pause_ticks;
    assert!((8..=9).contains(&ticks), "{ticks}");
    let recording = play.build_replay().unwrap();
    assert_eq!(recording.str_or("StartGameState", ""), "Second");

    play.open_menu();
    play.repeat(&recording);
    assert!(!play.is_paused_by_game());
    let repeated = play.world.resource::<Answers>().unwrap().pause_ticks;
    assert_eq!(repeated, ticks);

    play.set_paused(false);
    play.open_menu();
    play.load_scene(ARENA).unwrap();
    assert!(!play.is_paused_by_game());
    play.frames(4);
    let fresh = play.build_replay().unwrap();
    assert_eq!(fresh.str_or("StartGameState", ""), "");
    play.go_to(Round::First);
    play.open_menu();
    play.repeat(&fresh);
    assert!(!play.is_paused_by_game());
}

#[test]
fn a_replay_repeats_every_answer_and_leaves_the_saves_alone() {
    let mut play = flow();
    play.load("run");
    play.frames(2);
    play.save("run");
    play.frames(2);
    play.ask(DeleteSaveRequest { slot: id("run") });
    play.save("kept");
    play.frames(3);
    let heard = "Load run failed;Save run ok;Delete run ok;Save kept ok;";
    assert_eq!(play.answers(), heard);
    let recording = play.build_replay().unwrap();

    play.files().write("save://run.save.json", "newer").unwrap();
    play.files().remove_file("save://kept.save.json").unwrap();
    play.repeat(&recording);
    assert_eq!(play.answers(), heard);
    assert_eq!(play.files().read("save://run.save.json").unwrap(), b"newer");
    assert!(!play.has_save_file("kept"));
    assert!(play.has_slot("kept"));
    let again = play.build_replay().unwrap();
    play.repeat(&again);

    // Playing on looks at the files again, and that replays too.
    play.set_paused(false);
    play.frames(2);
    assert!(play.has_slot("run") && !play.has_slot("kept"));
    let further = play.build_replay().unwrap();
    play.repeat(&further);
}

#[test]
fn a_rewind_to_the_moment_of_a_save_still_answers_it() {
    let mut play = flow();
    play.frames(5);
    play.save("run");
    play.frames(1);
    let saved_at_sec = play.rewind_position().current_sec;
    play.frames(20);
    play.files().remove_file("save://run.save.json").unwrap();
    play.rewind(saved_at_sec);
    assert_eq!(play.answers(), "");
    play.set_paused(false);
    play.frames(2);
    assert_eq!(play.answers(), "Save run ok;");
    assert!(!play.has_slot("run") && !play.has_save_file("run"));
}

/// The diary says "best" in the save "run" and "better" in the second scene of the play.
fn play_with_a_diary() -> Play {
    let mut play = flow();
    play.frames(1);
    play.write_diary("best");
    play.set_sparks(5);
    play.save("run");
    play.frames(1);
    play.write_diary("better");
    play.restart_scene();
    assert_eq!((play.diary(), play.score()), ("better", 0));
    play
}

#[test]
fn a_replay_starts_with_the_resources_the_game_keeps_across_scenes() {
    let mut play = play_with_a_diary();
    play.frames(3);
    let recording = play.build_replay().unwrap();
    let kept = recording.get("StartKeptResources");
    assert_eq!(kept.get("Diary").str_or("Text", ""), "better");
    assert!(!kept.contains("Score"));
    play.write_diary("changed later");
    play.repeat(&recording);
    assert_eq!(play.diary(), "better");
}

#[test]
fn a_kept_resource_ends_with_the_play() {
    let mut play = play_with_a_diary();
    play.swap_game(Some(Box::new(FlowGame))).unwrap();
    assert_eq!(play.diary(), "better");
    play.load("run");
    play.frames(1);
    assert_eq!(play.diary(), "best");
    play.stop_play().unwrap();
    assert_eq!(play.diary(), "");

    let mut play = play_with_a_diary();
    play.load_scene(ARENA).unwrap();
    assert_eq!(play.diary(), "");
}

#[test]
fn a_game_changes_its_scene_and_its_state_follows() {
    let mut play = flow();
    play.go_to(Round::Second);
    let spill = play.world.spawn("Spill");
    play.ask(SceneLoadRequest {
        next_state: Some(id("First")),
        ..SceneLoadRequest::default()
    });
    play.frames(1);
    assert!(!play.world.entities().is_alive(spill));
    assert_eq!(play.scene_path(), Some(ARENA));
    assert_eq!(play.state(), "Second");
    play.frames(1);
    assert_eq!(play.state(), "First");

    // One that cannot be loaded changes nothing.
    let missing = || SceneLoadRequest {
        path: Some(ScenePath::from_text("game://scenes/missing.scene.json")),
        next_state: Some(id("Second")),
    };
    let kept = play.world.spawn("Kept");
    play.ask(missing());
    play.frames(2);
    assert!(play.world.entities().is_alive(kept));
    assert_eq!(play.state(), "First");
    assert_eq!(play.scene_path(), Some(ARENA));

    // The last one of a tick counts.
    play.ask(missing());
    play.ask(SceneLoadRequest {
        path: Some(ScenePath::from_text(CAVE)),
        next_state: Some(id("Second")),
    });
    play.frames(2);
    assert_eq!(play.scene_path(), Some(CAVE));
    assert_eq!(play.state(), "Second");
}

#[test]
fn a_scene_opened_by_a_tool_starts_without_the_state_of_the_play() {
    let mut play = flow();
    play.go_to(Round::Second);
    play.load_scene(ARENA).unwrap();
    assert_eq!(play.state(), "");
    let start = play.world.spawn("GameStart");
    play.world.insert(start, GameStart::default());
    play.frames(1);
    assert_eq!(play.state(), "First");

    play.open_empty_scene("empty").unwrap();
    assert_eq!(play.state(), "");
    let lone = play.world.spawn("Lone");
    play.restart_scene();
    assert!(
        play.world.entities().is_alive(lone),
        "there is no file to load again"
    );
}

#[test]
fn the_player_joins_a_new_scene_when_it_first_plays() {
    let mut play = flow();
    play.set_paused(true);
    play.open_empty_scene("blank").unwrap();
    play.frames(3);
    assert_eq!(play.count_players(), 0);
    play.set_paused(false);
    play.frames(3);
    assert_eq!(play.count_players(), 1);
}

#[test]
fn a_scene_the_game_loads_is_drawn_after_its_first_tick() {
    let mut play = flow();
    let spawn = |world: &mut World| {
        if world.find_by_name("Late").is_none() {
            let late = world.spawn("Late");
            world.insert(late, Transform::default());
        }
    };
    play.systems().add(Input, spawn).named("test.spawn");
    let drawn = Rc::new(Cell::new((0, 0)));
    let count = drawn.clone();
    let draw = move |world: &mut World| {
        let (frames, without) = count.get();
        let is_missing = world.find_by_name("Late").is_none();
        count.set((frames + 1, without + u32::from(is_missing)));
    };
    play.systems().add(Extract, draw).named("test.draw");
    play.systems().build().unwrap();

    play.frames(2);
    play.restart_scene();
    assert_eq!(play.count_named("Late"), 0);
    assert_eq!(drawn.get(), (2, 0));
    play.frames(2);
    assert_eq!(drawn.get(), (4, 0));
}

#[test]
fn a_save_and_a_load_in_one_tick_load_the_save_that_was_there() {
    let mut play = flow();
    play.frames(1);
    play.set_sparks(2);
    play.save("auto");
    play.frames(1);
    for saved in ["auto", "other"] {
        play.set_sparks(9);
        play.save(saved);
        play.load("auto");
        play.frames(1);
        assert_eq!(play.score(), 2, "{saved}");
    }
    let other = play.files().read_json("save://other.save.json").unwrap();
    let score = other.get("GameResources").get("Score");
    assert_eq!(score.get("Sparks").as_u64(), Some(9));
}

#[test]
fn a_save_has_the_marked_entities_as_they_were_and_the_scene_has_the_rest() {
    let mut play = flow();
    play.walk(0, 5);
    let ember = play.world.spawn("Ember");
    let saved = json_object! {
        "Transform": at(7.0), "Saved": Json::object(),
    };
    play.world
        .patch_components_json(ember, &saved, FieldFilter::All)
        .unwrap();
    let hero = |play: &Play| play.world.find_by_name("Hero").unwrap();
    let place = |play: &Play, entity: EntityId| play.world.expect::<Transform>(entity).position;
    let hero_stood = place(&play, hero(&play));
    let gone = play.entity(CRATE).unwrap();
    play.world.despawn(gone);
    play.save("rooms");
    play.frames(1);
    let written = play.files().read_json("save://rooms.save.json").unwrap();
    assert_eq!(written.get("Entities").elements().len(), 2);
    assert_eq!(written.get("Players").elements().len(), 1);

    play.walk(5, 20);
    let ember = play.world.find_by_name("Ember").unwrap();
    play.world.despawn(ember);
    play.load("rooms");
    play.frames(1);
    assert!(play.entity(CRATE).is_none(), "it was gone when saved");
    assert_eq!(place(&play, hero(&play)), hero_stood);
    let ember = play.world.find_by_name("Ember").unwrap();
    assert_eq!(place(&play, ember).x, 7.0);
    play.frames(1);
    assert_eq!((play.count_players(), play.count_named("Hero")), (1, 1));

    // A save with a component that the game does not know changes nothing.
    let text = written
        .to_canonical_text()
        .replace("\"Hero\"", "\"Wobble\"");
    play.files()
        .write("save://foreign.save.json", &text)
        .unwrap();
    play.walk(0, 5);
    let hero_stands = place(&play, hero(&play));
    play.load("foreign");
    play.frames(1);
    assert_eq!(place(&play, hero(&play)), hero_stands);
    play.frames(1);
    assert!(play.answers().ends_with("Load foreign failed;"));
}

#[test]
fn a_door_saved_while_it_opens_opens_to_the_end_after_a_load() {
    const DOOR: u8 = 9;
    let disk = Disk::new();
    let door = json_object! {
        "Transform": at(0.0), "Saved": Json::object(),
        "KinematicMover": json_object! { "MoveDurationSec": 0.5 },
    };
    let path = disk.game().join("scenes/arena.scene.json");
    let mut scene = Json::parse(&std::fs::read(&path).unwrap()).unwrap();
    let mut entities = scene.get("Entities").elements().to_vec();
    entities.push(entity(DOOR, "Door", door));
    scene.set("Entities", Json::from(entities));
    write(&disk.game(), "scenes/arena.scene.json", &scene);
    let config = disk.config();
    let mut play = Play::play_game(FlowGame, disk, config);
    let move_to = |play: &mut Play, x: f32| {
        let mover = play.world.entities().make_ref(play.entity(DOOR).unwrap());
        play.ask(MoverMoveRequest {
            mover,
            offset_m: Vec3::new(x, 0.0, 0.0),
            ..MoverMoveRequest::default()
        });
    };
    let is_at = |play: &Play, x: f64| (play.x_of(DOOR) - x).abs() < 1e-6;
    play.frames(2);
    move_to(&mut play, 2.0);
    play.frames(10);
    play.save("door");
    play.frames(2);
    assert!((0.1..1.9).contains(&play.x_of(DOOR)));
    play.frames(60);
    play.load("door");
    play.frames(1);
    assert!((0.1..1.9).contains(&play.x_of(DOOR)));
    play.frames(120);
    assert!(is_at(&play, 2.0));

    play.save("door");
    play.frames(2);
    play.load("door");
    play.frames(5);
    move_to(&mut play, 2.0);
    play.frames(120);
    assert!(is_at(&play, 2.0), "its rest is where the scene put it");
    move_to(&mut play, 0.0);
    play.frames(120);
    assert!(is_at(&play, 0.0));
}

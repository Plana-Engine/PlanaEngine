//! Steps that would lose what no file has yet.

use plana_core::input::KeyCode;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::Reflect as _;
use plana_editor::play::PlayState;
use plana_gameplay::game_state::SceneLoadRequest;
use plana_world::components::PointLight;

use crate::yard::{FIRST_LAMP, POST, SECOND_LAMP, YARD, Yard, entity, scene, yard};

const ROOM: &str = "game://scenes/room.scene.json";
const CTRL: [KeyCode; 1] = [KeyCode::LeftControl];

fn yard_with_room() -> Yard {
    let post = json_object! { "Transform": Json::object(), "PointLight": Json::object() };
    let room = scene(vec![entity(POST, "Post", post)]);
    Yard::with_files(&[(YARD, &yard()), (ROOM, &room)], |_| {})
}

impl Yard {
    /// The game goes to its room while it plays, as through a door.
    fn play_into_room(&mut self) {
        self.commands.runtime_mut().set_paused(false);
        self.step(2);
        let request = json_object! { "path": ROOM };
        let runtime = self.commands.runtime_mut();
        runtime
            .send_recorded_request(SceneLoadRequest::NAME, &request)
            .unwrap();
        self.step(3);
        assert_eq!(self.scene_path(), Some(ROOM));
        self.commands.runtime_mut().set_paused(true);
        self.step(1);
    }
    pub fn scene_path(&self) -> Option<&str> {
        self.commands.runtime().scene_path()
    }
    /// The Editor is still open and a dialog waits for the person.
    #[track_caller]
    fn assert_asks(&mut self) {
        assert!(!self.is_closed());
        assert_eq!(self.dialog().title, "Save changes?");
    }
}

#[test]
fn closing_asks_first() {
    let mut yard = Yard::new();
    yard.move_to(POST, 1.0);
    yard.close_window();
    yard.assert_asks();
    yard.click("dialog_cancel");
    assert!(!yard.shows("dialog_box") && !yard.is_closed());
    assert!(yard.is_unsaved(POST));

    yard.close_window();
    yard.click("dialog_discard");
    assert!(yard.is_closed());
}

#[test]
fn save_writes_the_scene_and_then_closes() {
    let mut yard = Yard::new();
    yard.run("entity_despawn", json_object! { "uuid": FIRST_LAMP });
    yard.close_window();
    yard.click("dialog_confirm");
    assert!(yard.is_closed());
    assert!(yard.unsaved().is_empty());
    let written = std::fs::read_to_string(yard.file(YARD)).unwrap();
    assert!(!written.contains(FIRST_LAMP));
}

#[test]
fn a_new_scene_waits_for_the_answer() {
    let mut yard = Yard::new();
    yard.move_to(POST, 1.0);
    yard.run_by_name("empty scene");
    assert_eq!(yard.scene_path(), Some(YARD));
    yard.click("dialog_discard");
    assert_eq!(yard.scene_path(), None);
    yard.close_window();
    assert!(yard.is_closed());
}

#[test]
fn closing_asks_about_every_kind_of_unsaved_edit() {
    let ask = |mut yard: Yard, edit: fn(&mut Yard)| {
        edit(&mut yard);
        yard.close_window();
        yard.assert_asks();
    };
    ask(Yard::with_toon_kit(&yard()), |yard| {
        let params = json_object! {
            "path": "engine://models/toon_test_kit/toon_test_kit.gltf/mat_5",
            "patch": json_object! { "role": "Hair" },
        };
        yard.run("material_patch", params);
    });
    ask(Yard::new(), |yard| {
        let patch = json_object! { "exposure_adaptation_per_sec": 0.5 };
        let params = json_object! { "domain": "render", "patch": patch };
        yard.run_as_ai("tuning_patch", params).unwrap();
    });
    ask(yard_with_room(), |yard| {
        yard.move_to(POST, 3.0);
        yard.play_into_room();
    });
}

#[test]
fn leaving_the_other_scene_of_a_play_asks_about_the_edits_of_the_first() {
    let mut yard = yard_with_room();
    yard.move_to(POST, 3.0);
    yard.play_into_room();
    yard.run_by_name("empty scene");
    yard.assert_asks();
    assert_eq!(yard.scene_path(), Some(ROOM));
}

#[test]
fn stop_asks_about_the_edits_of_the_scene_that_the_game_went_to() {
    let mut yard = yard_with_room();
    yard.play_into_room();
    yard.move_to(POST, 3.0);
    yard.press(KeyCode::Escape, &[KeyCode::LeftShift]);
    yard.assert_asks();
    assert_eq!(yard.x_of(POST), 3.0);
}

#[test]
fn a_question_takes_the_mouse_in_the_full_view_and_over_a_window() {
    for (key, held, node) in [
        (KeyCode::Enter, &[KeyCode::LeftAlt][..], "immersive_image"),
        (KeyCode::F1, &[], "help_window"),
    ] {
        let mut yard = Yard::new();
        yard.move_to(POST, 3.0);
        yard.press(key, held);
        assert!(yard.shows(node));
        yard.close_window();
        yard.assert_asks();
        // Alt+Enter is no answer.
        yard.press(KeyCode::Enter, &[KeyCode::LeftAlt]);
        yard.assert_asks();
        yard.click("dialog_cancel");
        assert!(!yard.shows("dialog_box"), "{node}");
    }
}

#[test]
fn a_value_still_being_typed_is_part_of_a_save() {
    let type_range = || {
        let mut yard = yard_with_room();
        yard.open(ROOM);
        yard.select(&[POST]);
        yard.search_details("range_m");
        yard.click_at(yard.in_row("Range", 0.9), &[]);
        yard.type_text("3.5");
        yard
    };
    let range = |yard: &Yard| {
        let light = yard.world().get::<PointLight>(yard.find(POST));
        light.unwrap().range_m
    };
    let mut yard = type_range();
    yard.press(KeyCode::KeyS, &CTRL);
    assert_eq!(range(&yard), 3.5);
    let written = std::fs::read_to_string(yard.file(ROOM)).unwrap();
    assert!(written.contains("3.5"), "{written}");

    let mut yard = type_range();
    yard.close_window();
    yard.assert_asks();
    assert_eq!(range(&yard), 3.5);
}

#[test]
fn an_agent_does_not_drop_the_unsaved_edits_of_the_person() {
    let mut yard = yard_with_room();
    yard.move_to(POST, 3.0);
    for (command, params) in [
        ("scene_load", json_object! { "path": ROOM }),
        ("scene_reload", Json::object()),
        ("scene_new", Json::object()),
        ("engine_quit", Json::object()),
    ] {
        let answer = yard.run_as_ai(command, params);
        assert!(answer.is_err(), "{command}");
        assert!(!yard.is_closed(), "{command}");
        assert_eq!(yard.scene_path(), Some(YARD), "{command}");
        assert_eq!(yard.x_of(POST), 3.0, "{command}");
        assert!(yard.is_unsaved(POST), "{command}");
    }
}

#[test]
fn the_stop_button_and_its_key_keep_the_selection() {
    let mut yard = Yard::new();
    yard.select(&[SECOND_LAMP]);
    yard.click("play_pause");
    yard.step(4);
    yard.click("stop");
    yard.step(2);
    assert_eq!(yard.play_state(), PlayState::Editing);
    assert_eq!(yard.selected(), [SECOND_LAMP]);
    yard.click("play_pause");
    yard.step(4);
    yard.press(KeyCode::Escape, &[KeyCode::LeftShift]);
    assert_eq!(yard.play_state(), PlayState::Editing);
    assert_eq!(yard.selected(), [SECOND_LAMP]);
}

#[test]
fn a_play_a_rewind_and_a_stop_keep_the_selection() {
    let mut yard = Yard::new();
    yard.select(&[SECOND_LAMP]);
    let paused = |paused: bool| json_object! { "paused": paused };
    yard.run("sim_set_paused", paused(false));
    yard.step(4);
    assert_eq!(yard.selected(), [SECOND_LAMP]);
    yard.run("sim_set_paused", paused(true));
    yard.run("sim_rewind", json_object! { "time_sec": 0.0 });
    yard.step(3);
    assert_eq!(yard.selected(), [SECOND_LAMP]);
    yard.run("sim_stop", Json::object());
    yard.step(2);
    assert_eq!(yard.selected(), [SECOND_LAMP]);
    assert_eq!(yard.play_state(), PlayState::Editing);
}

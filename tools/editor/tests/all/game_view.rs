//! Who gets the mouse and the keys: the game in the 3D Viewport, or the Editor around it.

use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::Vec2;
use plana_core::string_id::StringId;
use plana_editor::play::PlayState;
use plana_gameplay::game::{Game, GameSystems, GameTypes};
use plana_gameplay::ui::UiActionMessage;
use plana_platform::input::KeyCode;
use plana_world::system::SystemStage::Gameplay;
use plana_world::world::params::{Messages, ResMut};
use plana_world::{Reflect, Resource};

use crate::yard::{POST, YARD, Yard, yard};

const START: &str = "game://ui/start.ui.json";
const SHIFT: [KeyCode; 1] = [KeyCode::LeftShift];

/// Test game resource: how often its button was pressed
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
struct Presses {
    count: u32,
}

fn count_presses(actions: Messages<UiActionMessage>, mut presses: ResMut<Presses>) {
    let start = StringId::new("menu.start");
    let pressed = actions.iter().filter(|action| action.action == start);
    presses.count += pressed.count() as u32;
}

struct ButtonGame;
impl Game for ButtonGame {
    fn name(&self) -> &'static str {
        "button_game"
    }
    fn register_types(&self, types: &mut GameTypes) {
        types.resource::<Presses>();
        types.ui_action("menu.start");
    }
    fn add_systems(&self, systems: &mut GameSystems) {
        systems.add(Gameplay, count_presses);
    }
}

/// Its button covers the left half of the game's picture.
fn start_screen() -> Json {
    let node = json_object! {
        "PositionType": "Absolute", "Left": "0px", "Top": "0px", "Width": "50%", "Height": "100%",
    };
    let button = json_object! {
        "Node": node,
        "Button": json_object! { "Style": "button" },
        "UiAction": json_object! { "Name": "menu.start" },
    };
    let entity = json_object! { "Name": "start", "Components": button };
    json_object! { "SchemaVersion": 5, "Screen": "start", "Entities": Json::Array(vec![entity]) }
}

impl Yard {
    fn is_view_focused(&self) -> bool {
        self.editor.borrow().desk().viewport_has_focus
    }
}

#[test]
fn the_buttons_of_the_game_take_clicks_in_the_viewport() {
    let files = [(YARD, &yard()), (START, &start_screen())];
    let mut yard = Yard::with_game(&files, Box::new(ButtonGame));
    yard.commands.runtime_mut().load_ui_screen(START).unwrap();
    yard.commands.runtime_mut().set_paused(false);
    yard.step(3);
    let view = yard.node("viewport_image");
    let at = |along| view.min_pixels + view.size_pixels * Vec2::new(along, 0.5);
    let count = |yard: &Yard| yard.world().resource::<Presses>().unwrap().count;
    yard.click_at(at(0.6), &[]);
    yard.step(2);
    assert_eq!(count(&yard), 0);
    yard.click_at(at(0.4), &[]);
    yard.step(2);
    assert_eq!(count(&yard), 1);

    // A dialog of the Editor over the view takes them.
    yard.move_to(POST, 1.0);
    yard.close_window();
    assert!(yard.shows("dialog_box"));
    yard.click_at(at(0.4), &[]);
    yard.step(2);
    assert_eq!(count(&yard), 1);
}

#[test]
fn the_input_of_an_agent_plays_the_game_and_leaves_the_editor_alone() {
    let mut yard = Yard::new();
    yard.select(&[POST]);
    let row = yard.outliner_row(1);
    let keys = |key: &str| Json::Array(vec![key.into()]);
    for input in [
        json_object! { "Keys": keys("Delete") },
        json_object! {
            "Keys": keys("MouseLeft"),
            "Pointer": Json::Array(vec![f64::from(row.x).into(), f64::from(row.y).into()]),
        },
        json_object! { "Keys": keys("F8") },
    ] {
        let params = json_object! { "Frames": 2, "Inputs": Json::Array(vec![input]) };
        yard.run_as_ai("sim_step", params).unwrap();
        yard.find(POST);
        assert_eq!(yard.selected(), [POST]);
        assert_ne!(yard.play_state(), PlayState::Playing);
    }
}

#[test]
fn keys_that_a_text_field_does_not_use_work_while_typing() {
    let mut yard = Yard::new();
    let undo = |yard: &mut Yard| yard.press(KeyCode::KeyZ, &[KeyCode::LeftControl]);
    yard.move_to(POST, 3.0);
    yard.select(&[POST]);
    yard.click("outliner_search");
    yard.press(KeyCode::Delete, &[]);
    yard.find(POST);
    yard.type_text("hello");
    undo(&mut yard);
    assert_eq!(yard.x_of(POST), 3.0);
    yard.press(KeyCode::F8, &[]);
    assert_eq!(yard.play_state(), PlayState::Playing);

    let mut yard = Yard::new();
    yard.move_to(POST, 3.0);
    yard.click("outliner_search");
    undo(&mut yard);
    assert_eq!(yard.x_of(POST), 0.0);
}

#[test]
fn the_game_takes_every_key_until_the_person_leaves_the_viewport() {
    let mut yard = Yard::new();
    yard.commands.runtime_mut().set_paused(false);
    yard.step(2);
    yard.click("viewport_image");
    assert!(yard.is_view_focused());
    for key in [KeyCode::F8, KeyCode::Escape] {
        yard.press(key, &[]);
        assert_eq!(yard.play_state(), PlayState::Playing, "{key:?}");
        assert!(yard.is_view_focused());
    }
    for expected in [PlayState::Paused, PlayState::Playing] {
        yard.press(KeyCode::F8, &SHIFT);
        assert_eq!(yard.play_state(), expected);
        assert!(yard.is_view_focused());
    }
    yard.press(KeyCode::F1, &SHIFT);
    assert!(!yard.is_view_focused());
    yard.press(KeyCode::F8, &[]);
    assert_eq!(yard.play_state(), PlayState::Paused);

    yard.press(KeyCode::F8, &[]);
    yard.click("viewport_image");
    yard.press(KeyCode::Escape, &SHIFT);
    yard.step(1);
    assert_eq!(yard.play_state(), PlayState::Editing);
    assert!(!yard.is_view_focused());
}

#[test]
fn alt_enter_fills_the_window_with_the_view_and_brings_the_editor_back() {
    let mut yard = Yard::new();
    let alt = [KeyCode::LeftAlt];
    yard.press(KeyCode::Enter, &alt);
    let view = yard.node("immersive_image");
    assert_eq!(view.min_pixels, Vec2::ZERO);
    assert_eq!(view.size_pixels, Vec2::new(1280.0, 720.0));
    yard.press(KeyCode::Enter, &alt);
    assert!(yard.shows("viewport_image") && !yard.shows("immersive_image"));
}

#[test]
fn every_scene_opens_paused_until_play() {
    let mut yard = Yard::new();
    assert_eq!(yard.play_state(), PlayState::Editing);
    yard.press(KeyCode::F8, &[]);
    assert_eq!(yard.play_state(), PlayState::Playing);
    let mut editor = yard.editor.borrow_mut();
    let loaded = editor.act(&mut yard.commands, |cx, _| cx.load_scene(YARD));
    drop(editor);
    loaded.unwrap();
    yard.step(1);
    assert_eq!(yard.play_state(), PlayState::Editing);
}

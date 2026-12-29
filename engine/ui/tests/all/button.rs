//! Clicks, focus and what buttons look like.

use plana_core::asset_path::SoundCuePath;
use plana_core::json::Json;
use plana_core::math::Vec2;
use plana_ui::components::{InteractionRuntime, Panel, Text, UiInteraction};
use plana_ui::resources::{UiDirection, UiInput};
use plana_ui::style::UiStyles;

use crate::support::{TestUi, asked, at, id, json};

const MENU: &str = r#"{"schema_version": 5, "screen": "menu", "input_mode": "menu", "cancel_action": "menu.resume",
  "entities": [
    {"name": "resume", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "100px", "width": "400px", "height": "100px"},
      "Panel": {}, "Button": {"style": "button"}, "UiAction": {"name": "menu.resume"}}},
    {"name": "resume_label", "components": {
      "Node": {}, "Text": {"key": "menu.resume"}, "ChildOf": {"parent": "resume"}}},
    {"name": "quit", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "300px", "width": "400px", "height": "100px"},
      "Panel": {}, "Button": {"style": "button"}, "UiAction": {"name": "menu.quit"}}},
    {"name": "locked", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "500px", "width": "400px", "height": "100px"},
      "Panel": {}, "Button": {"style": "button", "disabled": true}, "UiAction": {"name": "menu.quit"}}}]}"#;

const ON_RESUME: Vec2 = Vec2::new(300.0, 150.0);
const ON_QUIT: Vec2 = Vec2::new(300.0, 350.0);
const ON_LOCKED: Vec2 = Vec2::new(300.0, 550.0);
const ON_NOTHING: Vec2 = Vec2::new(1500.0, 900.0);

fn open_menu() -> TestUi {
    open_menu_in(TestUi::new())
}
fn open_menu_in(mut test: TestUi) -> TestUi {
    test.allow_actions(&["menu.resume", "menu.quit"]);
    test.load(MENU);
    test.update();
    test
}
fn interaction(test: &TestUi, name: &str) -> UiInteraction {
    test.of::<InteractionRuntime>(name).value
}
#[track_caller]
fn assert_panel(test: &mut TestUi, name: &str, style: &str) {
    test.update();
    assert_eq!(test.of::<Panel>(name).style, id(style));
}
fn tap(pixels: Vec2) -> UiInput {
    UiInput {
        pointer_pixels: Some(pixels),
        pointer_pressed: true,
        pointer_released: true,
        ..UiInput::default()
    }
}

#[test]
fn a_screen_names_only_actions_that_the_game_handles_and_styles_that_exist() {
    let mut test = TestUi::new();
    for allowed in [&[][..], &["menu.resume"]] {
        test.allow_actions(allowed);
        let error = test.load_error(MENU);
        assert!(error.contains("UI action"), "{error}");
    }
    test.allow_actions(&["menu.quit", "menu.resume"]);
    test.load(MENU);
    let error = test.load_error(
        r#"{"schema_version": 5, "screen": "menu", "entities": [
            {"name": "a", "components": {"Node": {}, "Button": {"style": "no_such_style"}}}]}"#,
    );
    assert!(error.contains("no_such_style"), "{error}");
}

#[test]
fn a_click_is_a_press_and_a_release_on_the_same_button() {
    let mut test = open_menu();
    assert_eq!(interaction(&test, "resume"), UiInteraction::None);
    let pointed = test.point(ON_RESUME);
    assert!(!pointed.pointer_used && pointed.pointer_over_ui);
    assert_eq!(interaction(&test, "resume"), UiInteraction::Hovered);
    assert_panel(&mut test, "resume", "button_hovered");
    assert_panel(&mut test, "quit", "button");

    let pressed = test.press(ON_RESUME);
    assert!(pressed.pointer_used);
    assert_eq!(pressed.actions, []);
    assert_eq!(interaction(&test, "resume"), UiInteraction::Pressed);
    assert_panel(&mut test, "resume", "button_pressed");

    let released = test.release(ON_RESUME);
    assert!(released.pointer_used);
    assert_eq!(released.actions, [asked("menu.resume")]);
    assert_eq!(released.sounds, []);
    assert_eq!(interaction(&test, "resume"), UiInteraction::Hovered);
    assert_eq!(test.focused(), None);
    test.point(ON_NOTHING);
    assert_panel(&mut test, "resume", "button");

    // Let go over another button.
    assert!(test.press(ON_RESUME).pointer_used);
    let moved = test.release(ON_QUIT);
    assert!(moved.pointer_used);
    assert_eq!(moved.actions, []);

    assert!(!test.press(ON_NOTHING).pointer_used);
    assert!(!test.release(ON_NOTHING).pointer_used);

    assert!(test.press(ON_LOCKED).pointer_used);
    assert_eq!(interaction(&test, "locked"), UiInteraction::None);
    assert_eq!(test.release(ON_LOCKED).actions, []);
    assert_panel(&mut test, "locked", "button_disabled");
}

#[test]
fn a_press_and_a_release_in_one_frame_click_with_the_sound_of_the_style() {
    let mut test = open_menu();
    let sound = SoundCuePath::new("engine://audio/blip.soundcue.json");
    let styles = test.world().resource_mut::<UiStyles>().unwrap();
    let style = styles.buttons.get_mut(&id("button")).unwrap();
    style.click_sound = Some(sound.clone());
    let clicked = test.input(tap(ON_QUIT));
    assert!(clicked.pointer_used);
    assert_eq!(clicked.actions, [asked("menu.quit")]);
    assert_eq!(clicked.sounds, [sound]);
}

#[test]
fn the_pointer_is_over_the_ui_on_a_button_and_anywhere_under_a_menu() {
    let mut test = open_menu();
    assert!(test.point(ON_NOTHING).pointer_over_ui);

    test.ui.clear_screens();
    let mut over_game = json(MENU);
    over_game.remove("input_mode");
    over_game.remove("cancel_action");
    test.load_json(&over_game);
    test.update();
    assert!(test.point(ON_RESUME).pointer_over_ui);
    assert!(!test.point(ON_NOTHING).pointer_over_ui);
}

#[test]
fn a_menu_always_has_a_focused_button_while_a_gamepad_is_in_use() {
    let mut test = open_menu();
    let gamepad = UiInput {
        gamepad_in_use: true,
        ..UiInput::default()
    };
    assert!(!test.input(gamepad.clone()).navigation_used);
    assert_eq!(test.focused().unwrap(), "resume");
    test.input(UiInput {
        pressed_direction: Some(UiDirection::Down),
        ..gamepad.clone()
    });
    test.input(gamepad.clone());
    assert_eq!(test.focused().unwrap(), "quit");
    let confirmed = test.input(UiInput {
        confirm_pressed: true,
        ..gamepad
    });
    assert_eq!(confirmed.actions, [asked("menu.quit")]);
}

#[test]
fn keys_move_the_focus_and_confirm_presses_the_focused_button() {
    let mut test = open_menu();
    let unfocused = test.key(|it| it.confirm_pressed = true);
    assert!(!unfocused.navigation_used && unfocused.all_input_used);
    assert_eq!(unfocused.actions, []);

    assert!(
        test.key(|it| it.pressed_direction = Some(UiDirection::Down))
            .navigation_used
    );
    assert_eq!(test.focused().unwrap(), "resume");
    assert_panel(&mut test, "resume", "button_hovered");
    test.key(|it| it.pressed_direction = Some(UiDirection::Down));
    assert_eq!(test.focused().unwrap(), "quit");
    assert!(
        test.key(|it| it.pressed_direction = Some(UiDirection::Down))
            .navigation_used
    );
    assert_eq!(test.focused().unwrap(), "quit");

    let confirmed = test.key(|it| it.confirm_pressed = true);
    assert!(confirmed.navigation_used);
    assert_eq!(confirmed.actions, [asked("menu.quit")]);
    let cancelled = test.key(|it| it.cancel_pressed = true);
    assert_eq!(cancelled.actions, [asked("menu.resume")]);
}

#[test]
fn the_pointer_takes_the_focus_away_only_once_it_is_on_a_button() {
    let mut test = open_menu();
    test.key(|it| it.pressed_direction = Some(UiDirection::Up));
    test.point(ON_NOTHING);
    assert_eq!(test.focused().unwrap(), "resume");
    test.point(ON_QUIT);
    assert_eq!(test.focused(), None);
    assert_panel(&mut test, "resume", "button");
    assert_panel(&mut test, "quit", "button_hovered");

    test.key(|it| it.pressed_direction = Some(UiDirection::Up));
    assert_eq!(test.focused().unwrap(), "resume");
    test.press(ON_QUIT);
    assert_eq!(test.focused(), None);
}

#[test]
fn a_text_in_a_button_shows_the_style_of_the_look_unless_it_names_its_own() {
    let mut test = open_menu_in(TestUi::with_styles(
        r#"{"button_styles": {"button": {
            "normal": {"panel": "button", "text": "button"}, "hovered": {"panel": "button_hovered", "text": "title"},
            "pressed": {"panel": "button_pressed", "text": "button"},
            "disabled": {"panel": "button_disabled", "text": "button"}}}}"#,
    ));
    let label = test.entity("resume_label");
    test.update();
    assert_eq!(test.text(label).style, Some(id("button")));
    test.point(ON_RESUME);
    test.update();
    assert_eq!(test.text(label).style, Some(id("title")));

    test.world().get_mut::<Text>(label).unwrap().style = Some(id("body"));
    test.update();
    assert_eq!(test.text(label).style, Some(id("body")));
    test.point(ON_NOTHING);
    test.update();
    assert_eq!(test.text(label).style, Some(id("body")));
}

#[test]
fn of_two_nodes_at_one_place_the_later_one_in_the_file_is_on_top_also_after_a_reload() {
    let mut test = open_menu();
    let mut overlapping = json(MENU);
    let entities = &mut overlapping["entities"];
    let node = |entity: &Json| entity["components"]["Node"].clone();
    let first = node(&entities[0]);
    entities[2]["components"].set("Node", first);
    test.load_json(&overlapping);
    test.update();
    let click = tap(at(200.0, 150.0));
    let clicked = test.input(click.clone());
    assert_eq!(clicked.actions, [asked("menu.quit")]);

    let entities = &mut overlapping["entities"];
    let (resume, quit) = (entities[0].clone(), entities[2].clone());
    entities[0] = quit;
    entities[2] = resume;
    let path = "game://ui/test.ui.json";
    test.ui.reload_screen(path, &overlapping, None).unwrap();
    test.update();
    assert_eq!(test.input(click).actions, [asked("menu.resume")]);
}

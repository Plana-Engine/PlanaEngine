//! Menus with a gamepad, as on a console.

use plana_core::input::KeyCode;
use plana_core::math::Vec2;
use plana_core::ui_control::{UiControlValue, UiTextEdit};
use plana_ui::components::{
    Button, InteractionRuntime, NodeRuntime, ScrollPosition, Slider, Tabs, TextInputRuntime,
    UiInteraction,
};
use plana_ui::resources::{UiDirection, UiInput, UiInputResult};

use crate::support::{TestUi, asked, asked_with, id};

fn node(name: &str, [x, y, width, height]: [i32; 4], components: &str) -> String {
    format!(
        r#"{{"name": "{name}", "components": {{"Node": {{"position_type": "Absolute", "left": "{x}px", "top": "{y}px",
            "width": "{width}px", "height": "{height}px"}}, {components}}}}}"#
    )
}
fn button(name: &str, place: [i32; 4], more: &str) -> String {
    node(
        name,
        place,
        &format!(r#""Button": {{"style": "button"}}{more}"#),
    )
}
fn inside(parent: &str) -> String {
    format!(r#", "ChildOf": {{"parent": "{parent}"}}"#)
}
fn screen(input_mode: &str, entities: &[String]) -> String {
    let entities = entities.join(",");
    format!(
        r#"{{"schema_version": 5, "screen": "menu", "input_mode": "{input_mode}", "entities": [{entities}]}}"#
    )
}
fn open(entities: &[String]) -> TestUi {
    open_as("menu", entities)
}
fn open_as(input_mode: &str, entities: &[String]) -> TestUi {
    let mut test = TestUi::new();
    test.allow_actions(&["menu.use", "menu.next"]);
    test.load(&screen(input_mode, entities));
    test.update();
    test
}

fn pad(test: &mut TestUi, press: impl FnOnce(&mut UiInput)) -> UiInputResult {
    let mut input = UiInput {
        gamepad_in_use: true,
        ..UiInput::default()
    };
    press(&mut input);
    let result = test.input(input);
    test.update();
    result
}
fn go(test: &mut TestUi, direction: UiDirection) -> String {
    pad(test, |it| {
        it.pressed_direction = Some(direction);
        it.held_direction = Some(direction);
    });
    test.focused().unwrap()
}
/// Holds the direction for this many frames of a 60th of a second.
fn hold(test: &mut TestUi, direction: UiDirection, frames: usize) -> String {
    for _ in 0..frames {
        pad(test, |it| it.held_direction = Some(direction));
    }
    test.focused().unwrap()
}

fn column(count: i32) -> Vec<String> {
    let mut entities = vec![node("column", [100, 0, 400, 1000], r#""UiOpacity": {}"#)];
    entities.extend((0..count).map(|row| {
        let place = [0, row * 60, 400, 50];
        button(&format!("row_{row}"), place, &inside("column"))
    }));
    entities
}

#[test]
fn a_held_direction_goes_on_after_a_while_and_stops_at_the_end() {
    let mut test = open(&column(5));
    pad(&mut test, |_| {});
    assert_eq!(test.focused().unwrap(), "row_0");
    assert_eq!(go(&mut test, UiDirection::Down), "row_1");
    assert_eq!(hold(&mut test, UiDirection::Down, 20), "row_1");
    assert_eq!(hold(&mut test, UiDirection::Down, 8), "row_2");
    assert_eq!(hold(&mut test, UiDirection::Down, 7), "row_3");
    assert_eq!(hold(&mut test, UiDirection::Down, 60), "row_4");
}

#[test]
fn a_direction_held_before_the_menu_opened_does_not_move_in_it() {
    let mut test = open_as("game", &column(3));
    for _ in 0..60 {
        pad(&mut test, |it| it.held_direction = Some(UiDirection::Down));
    }
    test.load(&screen("menu", &column(3)));
    test.update();
    assert_eq!(hold(&mut test, UiDirection::Down, 60), "row_0");
}

#[test]
fn a_new_press_at_the_end_of_a_group_goes_to_its_other_end() {
    let mut test = open(&column(3));
    pad(&mut test, |_| {});
    assert_eq!(go(&mut test, UiDirection::Up), "row_2");
    assert_eq!(go(&mut test, UiDirection::Down), "row_0");
    assert_eq!(go(&mut test, UiDirection::Left), "row_0");
}

#[test]
fn a_direction_goes_to_what_is_straight_ahead_however_large_the_buttons_are() {
    let mut test = open(&[
        button("short", [100, 100, 200, 60], ""),
        // Its middle is lower than that of its neighbor, but it is not below it.
        button("tall", [320, 100, 200, 90], ""),
        button("wide", [100, 700, 1600, 60], ""),
        button("aside", [600, 300, 200, 60], ""),
    ]);
    pad(&mut test, |_| {});
    assert_eq!(test.focused().unwrap(), "short");
    assert_eq!(go(&mut test, UiDirection::Right), "tall");
    assert_eq!(go(&mut test, UiDirection::Left), "short");
    assert_eq!(go(&mut test, UiDirection::Down), "wide");
    assert_eq!(go(&mut test, UiDirection::Up), "aside");
    assert_eq!(go(&mut test, UiDirection::Up), "tall");
}

#[test]
fn a_grid_with_gaps_is_walked_along_its_rows_and_columns() {
    let cell = |name: &str, column: i32, row: i32| {
        button(name, [100 + column * 130, 100 + row * 130, 110, 110], "")
    };
    let mut test = open(&[
        cell("first", 0, 0),
        cell("above_gap", 1, 1),
        cell("last_of_column", 0, 2),
        cell("last_of_row", 3, 2),
        // Nothing of the grid is beside it, and it is much lower than the first row.
        button("bar", [0, 900, 60, 40], ""),
    ]);
    pad(&mut test, |_| {});
    assert_eq!(go(&mut test, UiDirection::Left), "first");
    assert_eq!(go(&mut test, UiDirection::Down), "last_of_column");
    assert_eq!(go(&mut test, UiDirection::Right), "last_of_row");
    assert_eq!(go(&mut test, UiDirection::Left), "last_of_column");
    assert_eq!(go(&mut test, UiDirection::Down), "bar");
}

#[test]
fn the_focus_goes_to_the_nearest_button_when_its_own_disappears() {
    let mut test = open(&column(4));
    pad(&mut test, |_| {});
    for _ in 0..3 {
        go(&mut test, UiDirection::Down);
    }
    let last = test.entity("row_3");
    test.world().get_mut::<Button>(last).unwrap().disabled = true;
    pad(&mut test, |_| {});
    assert_eq!(test.focused().unwrap(), "row_2");
}

#[test]
fn a_gamepad_goes_on_where_the_mouse_was_and_shows_only_its_focus() {
    let mut test = open(&column(4));
    let on_second = Vec2::new(300.0, 85.0);
    test.point(on_second);
    let with_resting_mouse = |it: &mut UiInput| it.pointer_pixels = Some(on_second);
    pad(&mut test, with_resting_mouse);
    assert_eq!(test.focused().unwrap(), "row_1");
    pad(&mut test, |it| {
        with_resting_mouse(it);
        it.pressed_direction = Some(UiDirection::Down);
    });
    assert_eq!(test.focused().unwrap(), "row_2");
    let shown = |name| test.of::<InteractionRuntime>(name).value;
    assert_eq!(shown("row_1"), UiInteraction::None);
    assert_eq!(shown("row_2"), UiInteraction::Hovered);
}

#[test]
fn confirm_presses_only_what_was_shown_as_focused() {
    let use_it = r#", "UiAction": {"name": "menu.use"}"#;
    let mut test = open(&[button("only", [100, 100, 200, 60], use_it)]);
    let confirm = |it: &mut UiInput| it.confirm_pressed = true;
    assert_eq!(pad(&mut test, confirm).actions, []);
    assert_eq!(pad(&mut test, confirm).actions, [asked("menu.use")]);
}

#[test]
fn a_menu_that_fades_in_gets_the_focus_and_not_a_bar_over_it() {
    let faded = button(
        "start",
        [100, 500, 200, 60],
        r#", "UiOpacity": {"value": 0}"#,
    );
    let mut test = open(&[faded]);
    let bar = screen("game", &[button("back", [100, 0, 200, 60], "")]);
    let bar = crate::support::json(&bar);
    test.ui
        .open_screen("game://ui/bar.ui.json", &bar, None)
        .unwrap();
    test.update();
    pad(&mut test, |_| {});
    assert_eq!(test.focused(), None);
    let start = test.entity("start");
    test.set(start, r#"{"UiOpacity": {"value": 1}}"#);
    test.update();
    pad(&mut test, |_| {});
    assert_eq!(test.focused().unwrap(), "start");
    assert_eq!(go(&mut test, UiDirection::Up), "back");
}

fn page(name: &str) -> String {
    let place = [0, 100, 800, 600];
    let page = format!(r#""TabPage": {{"name": "{name}"}}{}"#, inside("tabs"));
    node(&format!("page_{name}"), place, &page)
}

#[test]
fn the_shoulder_buttons_turn_the_tabs_and_the_focus_goes_into_the_page() {
    let tab = |name: &str, x| {
        let more = format!(r#", "TabButton": {{"page": "{name}"}}{}"#, inside("tabs"));
        button(&format!("tab_{name}"), [x, 0, 100, 50], &more)
    };
    let mut test = open(&[
        node(
            "tabs",
            [100, 100, 800, 700],
            r#""Tabs": {"selected": "sound"}"#,
        ),
        tab("sound", 0),
        tab("picture", 120),
        tab("keys", 240),
        page("sound"),
        page("picture"),
        page("keys"),
        button("volume", [0, 0, 400, 50], &inside("page_sound")),
        button("brightness", [0, 0, 400, 50], &inside("page_picture")),
    ]);
    let selected = |test: &TestUi| test.of::<Tabs>("tabs").selected;
    pad(&mut test, |_| {});
    assert_eq!(test.focused().unwrap(), "volume");
    assert!(pad(&mut test, |it| it.next_tab_pressed = true).navigation_used);
    assert_eq!(selected(&test), id("picture"));
    pad(&mut test, |_| {});
    assert_eq!(test.focused().unwrap(), "brightness");

    assert_eq!(go(&mut test, UiDirection::Up), "tab_picture");
    pad(&mut test, |it| it.next_tab_pressed = true);
    assert_eq!(selected(&test), id("keys"));
    assert_eq!(test.focused().unwrap(), "tab_keys");
    pad(&mut test, |it| it.next_tab_pressed = true);
    assert_eq!(selected(&test), id("sound"));
    pad(&mut test, |it| it.previous_tab_pressed = true);
    assert_eq!(selected(&test), id("keys"));
}

fn scrolling(name: &str, place: [i32; 4]) -> String {
    let scrolls = node(name, place, r#""ScrollPosition": {}"#);
    scrolls.replacen(r#""Node": {"#, r#""Node": {"overflow_y": "Scroll", "#, 1)
}

#[test]
fn the_right_stick_scrolls_a_text_without_buttons() {
    let mut test = open(&[
        scrolling("terms", [100, 100, 400, 300]),
        node(
            "text",
            [0, 0, 400, 2000],
            &format!(r#""UiOpacity": {{}}{}"#, inside("terms")),
        ),
        button("agree", [100, 500, 400, 60], ""),
    ]);
    let offset = |test: &TestUi| test.of::<ScrollPosition>("terms").offset_pixels.y;
    for _ in 0..30 {
        assert!(pad(&mut test, |it| it.scroll_speed = 1.0).navigation_used);
    }
    let half_a_second = offset(&test);
    assert!((500.0..1000.0).contains(&half_a_second), "{half_a_second}");
    assert_eq!(test.focused().unwrap(), "agree");
    pad(&mut test, |it| it.scroll_speed = -0.5);
    assert!(offset(&test) < half_a_second);
}

#[test]
fn rows_that_are_scrolled_away_are_reached_only_from_their_own_list() {
    let mut entities = vec![
        scrolling("list", [100, 100, 400, 200]),
        button("save", [100, 320, 400, 60], ""),
    ];
    entities.extend((0..10).map(|row| {
        let place = [0, row * 60, 400, 50];
        button(&format!("row_{row}"), place, &inside("list"))
    }));
    let mut test = open(&entities);
    pad(&mut test, |_| {});
    for _ in 0..9 {
        go(&mut test, UiDirection::Down);
    }
    assert_eq!(test.focused().unwrap(), "row_9");
    assert_eq!(go(&mut test, UiDirection::Down), "save");
    let list = test.entity("list");
    test.set(list, r#"{"ScrollPosition": {"offset_pixels": [0, 0]}}"#);
    test.update();
    assert_eq!(go(&mut test, UiDirection::Up), "row_3");
}

#[test]
fn a_held_direction_moves_a_slider_on() {
    let slider = r#", "Slider": {"max": 100, "step": 5, "style": "slider"}, "UiAction": {"name": "menu.use"}"#;
    let mut test = open(&[button("volume", [100, 100, 400, 60], slider)]);
    pad(&mut test, |_| {});
    go(&mut test, UiDirection::Right);
    assert_eq!(test.of::<Slider>("volume").value, 5.0);
    hold(&mut test, UiDirection::Right, 60);
    assert!(test.of::<Slider>("volume").value >= 30.0);
}

#[test]
fn a_shortcut_presses_its_button_wherever_the_focus_is_and_over_a_game() {
    let shortcut =
        r#", "UiAction": {"name": "menu.next"}, "ButtonShortcut": {"action": "next_page"}"#;
    let entities = [
        button("other", [100, 100, 400, 60], ""),
        button("next", [100, 300, 400, 60], shortcut),
    ];
    for input_mode in ["menu", "game"] {
        let mut test = open_as(input_mode, &entities);
        let press = |it: &mut UiInput| it.pressed_actions = vec![id("jump"), id("next_page")];
        let pressed = pad(&mut test, press);
        assert_eq!(pressed.actions, [asked("menu.next")]);
        assert_eq!(pressed.shortcut_used, Some(id("next_page")));

        let next = test.entity("next");
        test.world().get_mut::<Button>(next).unwrap().disabled = true;
        let pressed = pad(&mut test, press);
        assert_eq!((pressed.actions, pressed.shortcut_used), (vec![], None));
    }
}

#[test]
fn a_gamepad_leaves_a_text_field_that_it_entered() {
    let field = r#", "UiAction": {"name": "menu.use"}, "ScrollPosition": {},
        "TextInput": {"style": "text_input"}"#;
    let field = button("name", [100, 100, 400, 60], field);
    let field = field.replacen(r#""Node": {"#, r#""Node": {"overflow_x": "Scroll", "#, 1);
    let text = r#"{"name": "text", "components": {"Node": {"flex_shrink_factor": 0},
        "Text": {"key": "name.placeholder", "style": "body"}, "TextLayout": {"line_break": "NoWrap"},
        "ChildOf": {"parent": "name"}}}"#;
    let mut test = open(&[field, text.to_owned()]);
    let is_editing = |test: &TestUi| test.of::<TextInputRuntime>("name").editing;
    for end in [true, false] {
        pad(&mut test, |_| {});
        pad(&mut test, |it| it.confirm_pressed = true);
        assert!(is_editing(&test));
        let left = pad(&mut test, |it| {
            it.confirm_pressed = end;
            it.cancel_pressed = !end;
        });
        assert!(!is_editing(&test));
        let submitted = asked_with("menu.use", UiControlValue::TextEdit(UiTextEdit::Submitted));
        assert_eq!(left.actions.contains(&submitted), end, "{:?}", left.actions);
    }
}

#[test]
fn a_key_button_waits_for_the_next_key() {
    let mut test = open(&[
        button(
            "jump",
            [100, 100, 400, 80],
            r#", "KeyButton": {"action": "jump"}"#,
        ),
        node(
            "hint",
            [0, 0, 400, 80],
            &format!(r#""KeyWaitHint": {{}}{}"#, inside("jump")),
        ),
        button("other", [100, 200, 400, 80], ""),
    ]);
    let hint_is_shown = |test: &TestUi| test.of::<NodeRuntime>("hint").shown;
    let press = |test: &mut TestUi, key| pad(test, |it| it.pressed_key = Some(key));
    let confirm = |test: &mut TestUi| {
        pad(test, |it| {
            it.confirm_pressed = true;
            it.pressed_key = Some(KeyCode::GamepadSouth);
        })
    };
    pad(&mut test, |_| {});
    assert!(!hint_is_shown(&test));

    assert_eq!(confirm(&mut test).chosen_key, None);
    assert!(hint_is_shown(&test));
    let taken = pad(&mut test, |it| {
        it.pressed_direction = Some(UiDirection::Down);
        it.pressed_key = Some(KeyCode::GamepadDpadDown);
    });
    assert_eq!(
        taken.chosen_key,
        Some((id("jump"), KeyCode::GamepadDpadDown))
    );
    assert!(taken.all_input_used);
    assert_eq!(test.focused().unwrap(), "jump");
    assert!(!hint_is_shown(&test));
    assert_eq!(press(&mut test, KeyCode::KeyF).chosen_key, None);

    confirm(&mut test);
    assert_eq!(press(&mut test, KeyCode::GamepadStart).chosen_key, None);
    assert!(!hint_is_shown(&test));
}

//! Checkboxes and sliders.

use plana_core::math::Vec2;
use plana_core::reflect::Reflect;
use plana_core::ui_control::UiControlValue;
use plana_ui::components::{Checkbox, Slider};
use plana_ui::resources::UiRequestedAction;
use plana_ui::style::{UiSliderStyle, UiStyles};
use plana_world::Resource;

use crate::support::{TestUi, asked_with, assert_near, assert_vec_near, at, id};

#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
struct Settings {
    vsync: bool,
    volume: f32,
}

const SETTINGS: &str = r#"{"SchemaVersion": 5, "Screen": "settings", "InputMode": "menu", "Entities": [
    {"Name": "vsync", "Components": {
      "Node": {"PositionType": "Absolute", "Left": "100px", "Top": "100px", "Width": "400px", "Height": "60px"},
      "Panel": {}, "Button": {"Style": "row"}, "Checkbox": {"Style": "checkbox"},
      "UiAction": {"Name": "settings.vsync"}}},
    {"Name": "volume", "Components": {
      "Node": {"PositionType": "Absolute", "Left": "100px", "Top": "300px", "Width": "400px", "Height": "60px"},
      "Panel": {}, "Button": {"Style": "row"},
      "Slider": {"Min": 0, "Max": 100, "Step": 10, "Value": 50, "Style": "slider"},
      "UiAction": {"Name": "settings.volume"}}}]}"#;

const ON_VSYNC: Vec2 = Vec2::new(300.0, 130.0);

/// Where the thumb of the slider is at this part of its way.
fn on_slider(part: f32) -> Vec2 {
    at(112.0 + 376.0 * part, 330.0)
}

fn open(screen: &str) -> TestUi {
    let settings = Settings {
        vsync: false,
        volume: 50.0,
    };
    let mut test = TestUi::new().with_game(settings);
    test.allow_actions(&["settings.volume", "settings.vsync"]);
    test.load(screen);
    test.update();
    test
}
fn is_checked(test: &TestUi) -> bool {
    test.of::<Checkbox>("vsync").checked
}
fn volume(test: &TestUi) -> f32 {
    test.of::<Slider>("volume").value
}
fn asked_vsync(checked: bool) -> UiRequestedAction {
    let value = UiControlValue {
        checked: Some(checked),
        ..UiControlValue::default()
    };
    asked_with("settings.vsync", value)
}
fn asked_volume(volume: f32) -> UiRequestedAction {
    let value = UiControlValue {
        slider: Some(volume),
        ..UiControlValue::default()
    };
    asked_with("settings.volume", value)
}

#[test]
fn a_checkbox_flips_on_a_click_and_on_confirm() {
    let mut test = open(SETTINGS);
    assert_eq!(test.press(ON_VSYNC).actions, []);
    assert!(!is_checked(&test));
    assert_eq!(test.release(ON_VSYNC).actions, [asked_vsync(true)]);
    assert!(is_checked(&test));

    test.key(|it| it.down_pressed = true);
    let confirmed = test.key(|it| it.confirm_pressed = true);
    assert_eq!(confirmed.actions, [asked_vsync(false)]);
    assert!(!is_checked(&test));
}

#[test]
fn a_slider_follows_the_pointer_on_its_steps() {
    let mut test = open(SETTINGS);
    let pressed = test.press(on_slider(0.78));
    assert!(pressed.pointer_used);
    assert_eq!(pressed.actions, [asked_volume(80.0)]);
    assert_eq!(volume(&test), 80.0);

    let low = test.drag(at(0.0, 900.0));
    assert_eq!(low.actions, [asked_volume(0.0)]);
    assert_eq!(test.drag(at(10.0, 900.0)).actions, []);
    let high = test.drag(at(1900.0, 900.0));
    assert_eq!(high.actions, [asked_volume(100.0)]);

    assert_eq!(test.release(at(1900.0, 900.0)).actions, []);
    assert_eq!(test.point(on_slider(0.0)).actions, []);
    assert_eq!(volume(&test), 100.0);
}

#[test]
fn a_slider_taken_by_its_thumb_keeps_its_value_until_the_pointer_moves() {
    let mut test = open(SETTINGS);
    // A click on the track here would give the next step.
    let grip = on_slider(0.5) + at(9.0, 0.0);
    assert_eq!(test.press(grip).actions, []);
    assert_eq!(volume(&test), 50.0);
    let moved = |part: f32| grip + at(376.0 * part, 0.0);
    assert_eq!(test.drag(moved(0.035)).actions, []);
    test.drag(moved(0.3));
    assert_eq!(volume(&test), 80.0);
}

#[test]
fn an_endless_slider_starts_from_its_middle_and_goes_on_past_its_ends() {
    let mut test = open(SETTINGS);
    let slider = test.entity("volume");
    test.set(slider, r#"{"Slider": {"Endless": true}}"#);
    let start = on_slider(0.0);
    assert_eq!(test.press(start).actions, []);
    let moved = test.drag(start + at(40.0, 0.0));
    assert_eq!(moved.actions, [asked_volume(70.0)]);
    let moved = test.drag(start + at(400.0, 0.0));
    assert_eq!(moved.actions, [asked_volume(250.0)]);
}

#[test]
fn left_and_right_step_a_focused_slider_and_up_and_down_leave_it() {
    let mut test = open(SETTINGS);
    test.key(|it| it.down_pressed = true);
    test.key(|it| it.down_pressed = true);
    assert_eq!(test.focused().unwrap(), "volume");
    let right = test.key(|it| it.right_pressed = true);
    assert!(right.navigation_used);
    assert_eq!(right.actions, [asked_volume(60.0)]);
    let left = test.key(|it| it.left_pressed = true);
    assert_eq!(left.actions, [asked_volume(50.0)]);
    assert_eq!(test.key(|it| it.confirm_pressed = true).actions, []);
    test.key(|it| it.up_pressed = true);
    assert_eq!(test.focused().unwrap(), "vsync");
}

#[test]
fn bound_controls_show_the_values_of_the_game_whatever_was_asked() {
    let bound = SETTINGS
        .replace(
            r#""UiAction": {"Name": "settings.vsync"}"#,
            r#""UiBind": {"Bindings": [{"To": "Checkbox.Checked", "From": "Settings.Vsync"}]}"#,
        )
        .replace(
            r#""UiAction": {"Name": "settings.volume"}"#,
            r#""UiBind": {"Bindings": [{"To": "Slider.Value", "From": "Settings.Volume"}]}"#,
        );
    let mut test = open(&bound);
    assert!(!is_checked(&test));
    assert_eq!(volume(&test), 50.0);

    let settings = test.game_mut::<Settings>();
    settings.vsync = true;
    settings.volume = 33.0;
    test.update();
    assert!(is_checked(&test));
    assert_eq!(volume(&test), 30.0);
    test.game_mut::<Settings>().volume = 250.0;
    test.update();
    assert_eq!(volume(&test), 100.0);

    test.press(on_slider(0.0));
    assert_eq!(volume(&test), 0.0);
    test.update();
    assert_eq!(volume(&test), 100.0);
}

#[test]
fn the_styles_draw_a_box_with_its_check_and_a_track_with_its_thumb() {
    let mut test = open(SETTINGS);
    assert_eq!(test.commands().len(), 4);
    let part = |test: &TestUi, command| {
        let rect = test.rect(command);
        [rect.min.x, rect.min.y, rect.size.x, rect.size.y]
    };
    assert_eq!(part(&test, 0), [100.0, 114.0, 32.0, 32.0]);
    assert_eq!(part(&test, 1), [100.0, 326.0, 400.0, 8.0]);
    assert_near(test.rect(2).size.x, 200.0);
    assert_vec_near(test.rect(3).min, at(288.0, 318.0));
    assert_eq!(test.rect(3).size, at(24.0, 24.0));

    test.click(ON_VSYNC);
    assert_eq!(test.commands().len(), 6);
    assert_eq!(part(&test, 0), [100.0, 100.0, 400.0, 60.0]);
    assert_eq!(part(&test, 2), [107.0, 121.0, 18.0, 18.0]);
}

const SCALED: &str = r#"{"SchemaVersion": 5, "Screen": "scaled", "InputMode": "menu", "Entities": [
    {"Name": "vsync", "Components": {
      "Node": {"PositionType": "Absolute", "Left": "100px", "Top": "100px", "Width": "400px", "Height": "60px",
               "BorderPixels": 4},
      "UiTransform": {"Scale": [2, 2]},
      "Button": {"Style": "row"}, "Checkbox": {"Style": "checkbox", "Checked": true},
      "UiAction": {"Name": "settings.vsync"}}},
    {"Name": "volume", "Components": {
      "Node": {"PositionType": "Absolute", "Left": "100px", "Top": "300px", "Width": "400px", "Height": "60px",
               "BorderPixels": 5, "Padding.Left": "10px", "Padding.Right": "10px"},
      "Button": {"Style": "row"}, "Slider": {"Min": 10, "Max": 110, "Value": 60, "Style": "slider"},
      "UiAction": {"Name": "settings.volume"}}}]}"#;

#[test]
fn the_parts_of_controls_follow_the_display_the_border_the_padding_and_the_transform() {
    let mut test = open(SCALED);
    let update = |test: &mut TestUi| test.update_at(3840, 2160);
    update(&mut test);
    assert_eq!(test.commands().len(), 5);
    let assert_part = |test: &TestUi, command: usize, [left, top, width, height]: [f32; 4]| {
        assert_vec_near(test.rect(command).min, at(left, top));
        assert_vec_near(test.rect(command).size, at(width, height));
    };
    assert_part(&test, 0, [-184.0, 196.0, 128.0, 128.0]);
    assert_eq!(test.rect(0).corner_radii.x, 24.0);
    assert_eq!(test.rect(0).border_width, 8.0);
    assert_part(&test, 1, [-156.0, 224.0, 72.0, 72.0]);
    assert_eq!(test.rect(1).corner_radii.x, 0.0);
    assert_part(&test, 2, [230.0, 652.0, 740.0, 16.0]);
    assert_eq!(test.rect(2).corner_radii.x, 24.0);
    assert_vec_near(test.rect(3).size, at(370.0, 16.0));
    assert_part(&test, 4, [576.0, 636.0, 48.0, 48.0]);

    let pressed = test.press(at(254.0 + 692.0 * 0.25, 660.0));
    assert_eq!(pressed.actions, [asked_volume(35.0)]);
    test.release(at(427.0, 660.0));
    test.key(|it| it.down_pressed = true);
    test.key(|it| it.down_pressed = true);
    let stepped = test.key(|it| it.right_pressed = true);
    assert_eq!(stepped.actions, [asked_volume(45.0)]);
}

fn slider_style(test: &mut TestUi) -> &mut UiSliderStyle {
    let styles = test.world().resource_mut::<UiStyles>().unwrap();
    styles.sliders.get_mut(&id("slider")).unwrap()
}

#[test]
fn a_thumb_as_wide_as_the_slider_stands_still_and_a_track_without_height_is_not_drawn() {
    let mut test = open(SCALED);
    slider_style(&mut test).thumb_size_pixels = at(400.0, 24.0);
    test.update();
    let pressed = test.press(at(450.0, 330.0));
    assert_eq!(pressed.actions, [asked_volume(10.0)]);

    slider_style(&mut test).track_thickness_pixels = 0.0;
    test.update();
    assert_eq!(test.commands().len(), 3);
    assert_vec_near(test.rect(2).size, at(400.0, 24.0));
}

#[test]
fn controls_need_a_button_their_style_and_a_range() {
    let mut test = open(SETTINGS);
    let screen = |components: &str| {
        format!(
            r#"{{"SchemaVersion": 5, "Screen": "one", "Entities": [
                {{"Name": "one", "Components": {{"Node": {{}}, {components}}}}}]}}"#
        )
    };
    test.load(&screen(
        r#""Button": {"Style": "row"}, "Checkbox": {"Style": "checkbox"}"#,
    ));
    for (components, reason) in [
        (r#""Checkbox": {"Style": "checkbox"}"#, "Button"),
        (
            r#""Button": {"Style": "row"}, "Checkbox": {"Style": "slider"}"#,
            "'slider'",
        ),
        (
            r#""Button": {"Style": "row"}, "Slider": {"Min": 5, "Max": 5, "Style": "slider"}"#,
            "above its min",
        ),
        (
            r#""Button": {"Style": "row"}, "Checkbox": {"Style": "checkbox"}, "Slider": {"Style": "slider"}"#,
            "Slider",
        ),
        (
            r#""Button": {"Style": "row"}, "Slider": {"Style": "slider"},
               "UiBind": {"Bindings": [{"To": "Slider.Value", "From": "Settings.Vsync"}]}"#,
            "Slider.Value",
        ),
    ] {
        let error = test.load_error(&screen(components));
        assert!(error.contains(reason), "{components}: {error}");
    }
}

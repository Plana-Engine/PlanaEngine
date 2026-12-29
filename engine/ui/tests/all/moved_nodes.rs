//! A node that is moved after layout is drawn, clipped and clicked at the same place.

use plana_core::ui_draw::UiShape;
use plana_ui::components::{NodeRuntime, Slider};
use plana_ui::resources::UiDirection;

use crate::support::{TestUi, asked, at};

/// Whether the middle of the last drawn rect lies in its scissor.
fn last_rect_shows(test: &TestUi) -> bool {
    let command = test.commands().last().unwrap();
    let UiShape::Rect(rect) = &command.shape else {
        panic!("{:?} is no rect", command.shape);
    };
    let middle = rect.min + rect.size * 0.5;
    let left = command.scissor.x as f32;
    let top = command.scissor.y as f32;
    middle.x >= left
        && middle.x < left + command.scissor.width as f32
        && middle.y >= top
        && middle.y < top + command.scissor.height as f32
}

#[test]
fn what_a_moved_panel_clips_moves_with_it() {
    let mut test = TestUi::new();
    let root = test.spawn(r#"{"Node": {"width": "100%", "height": "100%"}}"#);
    let panel = test.spawn_in(
        root,
        r#"{"Node": {"position_type": "Absolute", "left": "0px", "top": "0px", "width": "200px", "height": "200px",
                    "overflow_x": "Clip", "overflow_y": "Clip"},
            "UiTransform": {"translation_pixels": [500, 0]}}"#,
    );
    test.spawn_in(
        panel,
        r#"{"Node": {"width": "100px", "height": "100px"}, "Panel": {"style": "panel"}}"#,
    );
    test.update();
    assert_eq!(test.commands().len(), 1);
    assert_eq!(test.rect(0).min.x, 500.0);
    assert!(last_rect_shows(&test), "cut away: {:?}", test.commands()[0]);
}

#[test]
fn a_node_dragged_out_of_a_scrolled_list_stays_in_sight() {
    let mut test = TestUi::new();
    test.load(
        r#"{"schema_version": 5, "screen": "bag", "input_mode": "menu", "entities": [
        {"name": "bag", "components": {
          "Node": {"position_type": "Absolute", "left": "0px", "top": "0px", "width": "200px", "height": "200px",
                   "overflow_x": "Clip", "overflow_y": "Scroll"}, "ScrollPosition": {}}},
        {"name": "thing", "components": {
          "Node": {"width": "100px", "height": "100px"}, "Panel": {}, "Button": {"style": "button"},
          "DragSource": {"payload": "thing"}, "ChildOf": {"parent": "bag"}}}]}"#,
    );
    test.update();
    test.press(at(50.0, 50.0));
    test.update();
    test.drag(at(650.0, 50.0));
    test.update();
    assert_eq!(test.of::<NodeRuntime>("thing").draw_center_pixels.x, 650.0);
    assert!(last_rect_shows(&test), "{:?}", test.commands().last());
}

/// A button at 100, 100 of 200 x 60 pixels.
fn open_button(components: &str) -> TestUi {
    let mut test = TestUi::new();
    test.allow_actions(&["moved.pick"]);
    test.load(&format!(
        r#"{{"schema_version": 5, "screen": "a", "input_mode": "menu", "entities": [
        {{"name": "button", "components": {{
          "Node": {{"position_type": "Absolute", "left": "100px", "top": "100px", "width": "200px", "height": "60px"}},
          "Panel": {{}}, "Button": {{"style": "button"}}, "UiAction": {{"name": "moved.pick"}}, {components}}}}}]}}"#
    ));
    test.update();
    test
}

#[test]
fn a_moved_button_is_clicked_where_it_is_drawn() {
    let mut test = open_button(r#""UiTransform": {"translation_pixels": [0, 200]}"#);
    let drawn = test.of::<NodeRuntime>("button").draw_center_pixels;
    assert_eq!(drawn, at(200.0, 330.0));
    assert_eq!(test.click(drawn).actions, [asked("moved.pick")]);
    assert_eq!(test.click(at(200.0, 130.0)).actions, []);
}

#[test]
fn a_turned_and_scaled_button_is_clicked_where_it_is_drawn() {
    // Upright now, and 60 x 400 pixels large.
    let mut test = open_button(
        r#""UiTransform": {"scale": [2, 1], "rotation": 90, "translation_pixels": [0, 300]}"#,
    );
    assert_eq!(test.click(at(200.0, 250.0)).actions, [asked("moved.pick")]);
    assert_eq!(test.click(at(250.0, 430.0)).actions, []);
}

#[test]
fn a_button_that_is_faded_out_is_neither_clicked_nor_focused() {
    let mut test = open_button(r#""UiOpacity": {"value": 0}"#);
    assert_eq!(test.click_on("button").actions, []);
    test.key(|input| input.pressed_direction = Some(UiDirection::Down));
    assert_eq!(test.focused(), None);
}

#[test]
fn a_scaled_slider_goes_to_the_pointer() {
    let mut test = TestUi::new();
    test.load(
        r#"{"schema_version": 5, "screen": "a", "input_mode": "menu", "entities": [
        {"name": "slider", "components": {
          "Node": {"position_type": "Absolute", "left": "800px", "top": "500px", "width": "200px", "height": "40px"},
          "Button": {"style": "button"}, "Slider": {"style": "slider", "max": 1},
          "UiTransform": {"scale": [2, 2]}}}]}"#,
    );
    test.update();
    // Drawn from 700 to 1100.
    test.press(at(1099.0, 520.0));
    assert_eq!(test.of::<Slider>("slider").value, 1.0);
    test.drag(at(900.0, 520.0));
    assert!((test.of::<Slider>("slider").value - 0.5).abs() < 0.01);
}

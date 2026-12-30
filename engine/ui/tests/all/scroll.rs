use std::fmt::Write as _;

use plana_core::math::{Vec2, Vec4};
use plana_core::ui_draw::UiShape;
use plana_ui::UiFrame;
use plana_ui::UiImageScale;
use plana_ui::components::ScrollPosition;
use plana_ui::resources::UiInput;
use plana_ui::style::UiStyles;
use plana_world::entity::EntityId;

use crate::support::{FRAME, ICON, TestUi, at, frame, id, json, pointer};

const STYLES: &str = r#"{
  "palette": {"gray": [0.5, 0.5, 0.5, 1], "dark": [0.1, 0.1, 0.1, 1]},
  "panel_styles": {
    "gray": {"background_color": "gray"},
    "framed": {"background_color": "dark", "image": "game://ui/frame.png", "slice_pixels": [12, 12, 12, 12]}}
}"#;

struct ScrollList {
    test: TestUi,
    list: EntityId,
    rows: Vec<EntityId>,
}

/// Ten rows of 50 pixels in a box that shows 280.
fn make_list(overflow: &str) -> ScrollList {
    let mut test = TestUi::with_styles(STYLES);
    let root = test.spawn(
        r#"{"Node": {"width": "100%", "height": "100%", "padding.left": "100px", "padding.top": "100px",
            "align_items": "FlexStart"}}"#,
    );
    let list = test.spawn_in(
        root,
        &format!(
            r#"{{"Node": {{"width": "200px", "height": "300px", "flex_shrink_factor": 0, "flex_direction": "Column",
                "border_pixels": 10, "overflow_y": "{overflow}"}}}}"#
        ),
    );
    let row = r#"{"Node": {"width": "180px", "height": "50px", "flex_shrink_factor": 0}, "Panel": {"style": "gray"}}"#;
    let rows = (0..10).map(|_| test.spawn_in(list, row)).collect();
    ScrollList { test, list, rows }
}

impl ScrollList {
    fn scroll_to(&mut self, x: f32, y: f32) {
        let position = format!(r#"{{"ScrollPosition": {{"offset_pixels": [{x}, {y}]}}}}"#);
        self.test.set(self.list, &position);
        self.test.update();
    }
    fn offset(&self) -> Vec2 {
        self.test.placed(self.list).scroll_offset_pixels
    }
}

#[test]
fn a_scrolling_node_moves_its_children_and_stays_inside_their_extent() {
    let mut list = make_list("Scroll");
    list.test.update();
    assert_eq!(list.test.placed(list.list).content_size_pixels.y, 500.0);
    assert_eq!(list.offset().y, 0.0);
    assert_eq!(list.test.area(list.rows[0])[1], 110.0);

    list.scroll_to(30.0, 120.0);
    assert_eq!(list.offset(), at(0.0, 120.0));
    assert_eq!(list.test.area(list.rows[0])[..2], [110.0, -10.0]);
    assert_eq!(list.test.area(list.rows[3])[1], 140.0);

    list.scroll_to(0.0, 9000.0);
    assert_eq!(list.offset().y, 220.0);
    assert_eq!(list.test.area(list.rows[9])[1] + 50.0, 390.0);
    let kept: &ScrollPosition = list.test.get(list.list);
    assert_eq!(kept.offset_pixels.y, 9000.0);

    list.scroll_to(0.0, -5.0);
    assert_eq!(list.offset().y, 0.0);
}

#[test]
fn the_wheel_scrolls_a_list_only_when_no_button_outside_of_it_covers_it() {
    let mut test = TestUi::new();
    test.load(
        r#"{"schema_version": 5, "screen": "covered", "input_mode": "menu", "entities": [
        {"name": "list", "components": {
          "Node": {"position_type": "Absolute", "left": "0px", "top": "0px", "width": "200px", "height": "100px",
                   "flex_direction": "Column", "overflow_y": "Scroll"},
          "ScrollPosition": {}}},
        {"name": "row", "components": {
          "Node": {"width": "200px", "height": "900px", "flex_shrink_factor": 0.0},
          "Button": {"style": "row"},
          "ChildOf": {"parent": "list"}}},
        {"name": "dialog", "components": {
          "Node": {"position_type": "Absolute", "left": "0px", "top": "0px", "width": "100%", "height": "100%",
                   "display": "None"},
          "Button": {"style": "row"},
          "GlobalZIndex": {"value": 1}}}]}"#,
    );
    let wheel_down = UiInput {
        wheel_steps: -1.0,
        ..pointer(at(50.0, 50.0))
    };
    test.update();
    assert!(test.input(wheel_down.clone()).wheel_used);
    let offset = |test: &TestUi| test.of::<ScrollPosition>("list").offset_pixels.y;
    let scrolled = offset(&test);
    assert!(scrolled > 0.0);

    let dialog = test.entity("dialog");
    test.set(dialog, r#"{"Node": {"display": "Flex"}}"#);
    test.update();
    assert!(!test.input(wheel_down).wheel_used);
    assert_eq!(offset(&test), scrolled);
}

#[test]
fn children_are_cut_to_the_box_inside_the_border_and_skipped_outside_of_it() {
    let mut list = make_list("Scroll");
    list.scroll_to(0.0, 75.0);
    let row = list.test.placed(list.rows[0]);
    assert_eq!(row.clip_min_pixels, at(0.0, 110.0));
    assert_eq!(row.clip_max_pixels, at(1920.0, 390.0));
    let own = list.test.placed(list.list);
    assert_eq!(own.clip_max_pixels, at(1920.0, 1080.0));
    assert_eq!(list.test.commands().len(), 7);
    for command in list.test.commands() {
        let scissor = command.scissor;
        assert_eq!(
            (scissor.x, scissor.y, scissor.width, scissor.height),
            (0, 110, 1920, 280)
        );
    }
}

#[test]
fn visible_overflow_neither_clips_nor_scrolls() {
    let mut list = make_list("Visible");
    list.scroll_to(0.0, 75.0);
    assert_eq!(list.offset().y, 0.0);
    let last = list.test.placed(list.rows[9]);
    assert_eq!(last.clip_max_pixels, at(1920.0, 1080.0));
    assert_eq!(list.test.commands().len(), 10);
}

#[test]
fn clipped_overflow_is_cut_without_scrolling_on_its_axis_alone() {
    let mut list = make_list("Clip");
    list.scroll_to(0.0, 75.0);
    assert_eq!(list.offset().y, 0.0);
    let row = list.test.placed(list.rows[0]);
    assert_eq!(row.clip_min_pixels, at(0.0, 110.0));
    assert_eq!(row.clip_max_pixels, at(1920.0, 390.0));
    assert_eq!(list.test.commands().len(), 6);
}

#[test]
fn nested_clips_leave_what_both_boxes_show() {
    let mut list = make_list("Clip");
    let row = list.rows[0];
    list.test.set(
        row,
        r#"{"Node": {"width": "300px", "height": "30px", "overflow_x": "Clip", "overflow_y": "Clip"}}"#,
    );
    let leaf = r#"{"Node": {"width": "400px", "height": "100px", "flex_shrink_factor": 0}}"#;
    let leaf = list.test.spawn_in(row, leaf);
    list.test.update();
    let leaf = list.test.placed(leaf);
    assert_eq!(leaf.clip_min_pixels, at(110.0, 110.0));
    assert_eq!(leaf.clip_max_pixels, at(410.0, 140.0));
}

fn image_node(path: &str) -> String {
    format!(
        r#"{{"Node": {{"width": "64px", "height": "64px"}}, "ImageNode": {{"image": "game://ui/{path}"}}}}"#
    )
}

#[test]
fn an_image_is_drawn_over_the_box_once_it_is_loaded() {
    let mut test = TestUi::new();
    test.spawn(&image_node("icon.png"));
    test.spawn(&image_node("missing.png"));
    test.update();
    assert_eq!(test.commands().len(), 1);
    assert_eq!(test.commands()[0].texture, ICON.texture);
    assert_eq!(test.rect(0).size, at(64.0, 64.0));

    test.update();
    let asked = test.asked_images.borrow();
    let count = |path: &str| asked.iter().filter(|(asked, _)| *asked == path).count();
    assert_eq!(count("game://ui/icon.png"), 1);
    assert_eq!(count("game://ui/missing.png"), 2);
    assert_eq!(test.ui.inspect()["images"].as_u64(), Some(1));
}

#[test]
fn a_new_image_revision_looks_the_images_up_again() {
    let mut test = TestUi::new();
    test.spawn(&image_node("icon.png"));
    test.update();
    for _ in 0..2 {
        test.update_with(&UiFrame {
            image_revision: 1,
            ..frame()
        });
        assert_eq!(test.asked_images.borrow().len(), 2);
    }
}

#[test]
fn a_vector_image_is_asked_for_in_every_frame_at_the_size_it_is_shown_at() {
    let mut test = TestUi::with_styles(STYLES);
    let icon = test.spawn(&image_node("icon.svg"));
    let mut asked_at = |scale: [f32; 2]| {
        let [x, y] = scale;
        test.set(
            icon,
            &format!(r#"{{"UiTransform": {{"scale": [{x}, {y}]}}}}"#),
        );
        test.update();
        let mut asked = test.asked_images.borrow_mut();
        let [(_, scale)] = asked[..] else {
            panic!("{asked:?}");
        };
        asked.clear();
        scale
    };
    let box_of = |side| UiImageScale::FillsBox(at(side, side));
    assert_eq!(asked_at([1.0, 1.0]), box_of(64.0));
    assert_eq!(asked_at([1.0, 1.0]), box_of(64.0));
    // An animation changes the size in few steps only.
    assert_eq!(asked_at([0.3, 0.3]), box_of(64.0));
    assert_eq!(asked_at([1.1, 0.5]), box_of(128.0));
    assert_eq!(asked_at([-1.9, 1.0]), box_of(128.0));
    assert_eq!(asked_at([2.5, 2.5]), box_of(256.0));
}

#[test]
fn a_panel_image_is_drawn_in_nine_slices_over_the_fill() {
    let mut test = TestUi::with_styles(STYLES);
    test.spawn(r#"{"Node": {"width": "300px", "height": "120px"}, "Panel": {"style": "framed"}}"#);
    test.update();
    assert_eq!(test.commands().len(), 2);
    assert!(matches!(test.commands()[0].shape, UiShape::Rect(_)));
    let frame = test.commands()[1];
    assert_eq!(frame.shape, UiShape::Triangles);
    assert_eq!(frame.texture, FRAME.texture);
    assert_eq!(frame.index_count, 9 * 6);
}

#[test]
fn a_panel_style_reads_its_image() {
    let read = |panel: &str| {
        let mut file = String::from(r#"{"palette": {"gold": [1, 0.8, 0, 1]}, "panel_styles": "#);
        write!(file, r#"{{"framed": {panel}}}}}"#).unwrap();
        UiStyles::read(&[json(&file)], &UiStyles::default())
    };
    let (styles, problems) = read(
        r#"{"image": "game://ui/frame.png", "slice_pixels": [4, 5, 6, 7], "image_color": "gold"}"#,
    );
    assert_eq!(problems, []);
    let image = styles.panels[&id("framed")].image.as_ref().unwrap();
    assert_eq!(image.path, "game://ui/frame.png");
    assert_eq!(image.slice_pixels, Vec4::new(4.0, 5.0, 6.0, 7.0));
    assert_eq!(image.color, Vec4::new(1.0, 0.8, 0.0, 1.0));
    for wrong in [
        r#"{"image": "game://ui/frame.png", "slice_pixels": [4, -1, 6, 7]}"#,
        r#"{"slice_pixels": [4, 4, 4, 4]}"#,
        r#"{"image": "game://ui/frame.png", "image_color": "silver"}"#,
    ] {
        assert_eq!(read(wrong).1.len(), 1, "{wrong}");
    }
}

#[test]
fn only_the_nodes_in_view_are_drawn() {
    let mut test = TestUi::new();
    let list = test.spawn(
        r#"{"Node": {"width": "600px", "height": "800px", "flex_direction": "Column", "overflow_y": "Scroll"},
            "ScrollPosition": {"offset_pixels": [0, 4000]}}"#,
    );
    for _ in 0..999 {
        let row =
            r#"{"Node": {"height": "40px", "flex_shrink_factor": 0}, "Panel": {"style": "panel"}}"#;
        test.spawn_in(list, row);
    }
    test.update();
    let count = test.commands().len();
    assert!((20..=22).contains(&count), "{count}");
}

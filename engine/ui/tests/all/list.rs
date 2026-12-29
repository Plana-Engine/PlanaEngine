//! Lists, long lists that make only the rows in view, and trees.

use plana_core::json::Json;
use plana_core::math::Vec2;
use plana_core::reflect::Reflect;
use plana_core::ui_control::{UiControlValue, UiTextEdit};
use plana_ui::components::{Checkbox, ScrollPosition, Text, UiListRuntime, UiTreeRuntime};
use plana_ui::resources::{UiDirection, UiEditKey, UiInput, UiRequestedAction};
use plana_world::ViewModel;
use plana_world::components::{Name, Visibility, VisibilityMode};
use plana_world::entity::EntityId;

use crate::support::{TestUi, Watched, assert_near, at, json, pointer, read_labels, replaced};

#[derive(Clone, Debug, Reflect, ViewModel)]
struct ContentViewModel {
    files: Vec<String>,
}

const BROWSER: &str = r#"{"schema_version": 5, "screen": "browser", "input_mode": "menu", "entities": [
    {"name": "list", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "100px", "width": "600px", "height": "400px",
               "flex_direction": "Column", "overflow_y": "Scroll"},
      "ScrollPosition": {"bar": "scroll_bar"},
      "UiList": {"from": "ContentViewModel.files", "template": "game://ui/row.ui.json"}}}]}"#;

const FILE_ROW: &str = r#"{"schema_version": 5, "screen": "row", "entities": [
    {"name": "row", "components": {"Node": {"height": "40px"}, "Button": {"style": "row"}}},
    {"name": "label", "components": {
      "Node": {},
      "Text": {"key": "file", "style": "body"},
      "UiBind": {"bindings": [{"to": "Text.args.name", "from": "item"}]},
      "ChildOf": {"parent": "row"}}}]}"#;

const OVER_LIST: Vec2 = Vec2::new(200.0, 150.0);

fn open_list(mut test: TestUi, screen: &str) -> TestUi {
    test.load(screen);
    test.update();
    test.update();
    test
}
fn make_browser(screen: &str, row: &str) -> TestUi {
    let files = (0..1000).map(|file| format!("file_{file}")).collect();
    let test =
        TestUi::with_files(&[("game://ui/row.ui.json", row)]).with_game(ContentViewModel { files });
    open_list(test, screen)
}

fn rows(test: &TestUi) -> &UiListRuntime {
    test.of("list")
}
fn row_of(test: &TestUi, item: u32) -> EntityId {
    let row = rows(test).rows.iter().find(|row| row.item == item);
    let entities = test.ui.world().entities();
    entities.resolve(&row.unwrap().entity).unwrap()
}
/// The items that have a row.
fn row_items(test: &TestUi) -> Vec<u32> {
    rows(test).rows.iter().map(|row| row.item).collect()
}
fn in_row(test: &TestUi, item: u32, name: &str) -> EntityId {
    let row = row_of(test, item);
    let world = test.ui.world();
    let named = world.query::<(EntityId, &Name)>();
    let mut found = named.iter().filter(|(_, it)| it.name == name);
    found
        .find(|(entity, _)| world.parent_of(*entity) == Some(row))
        .unwrap()
        .0
}
fn label(test: &TestUi, item: u32) -> Json {
    let text: &Text = test.get(in_row(test, item, "label"));
    text.args.0["name"].clone()
}
fn offset(test: &TestUi) -> f32 {
    test.of::<ScrollPosition>("list").offset_pixels.y
}
fn scroll(test: &mut TestUi, pixels: Vec2, wheel_steps: f32) -> bool {
    let input = UiInput {
        wheel_steps,
        ..pointer(pixels)
    };
    let used = test.input(input).wheel_used;
    test.update();
    used
}

#[test]
fn a_long_list_makes_only_the_rows_in_view() {
    let test = make_browser(BROWSER, FILE_ROW);
    // Ten rows of 40 pixels, and one more for the focus to move onto.
    assert_eq!(rows(&test).shown_item_count, 1000);
    assert!(row_items(&test).into_iter().eq(0..=10));
    assert_eq!(label(&test, 3), "file_3".into());
    let list = test.placed(test.entity("list"));
    assert_eq!(list.content_size_pixels.y, 1000.0 * 40.0);
    assert_eq!(test.area(row_of(&test, 3)), [100.0, 220.0, 590.0, 40.0]);
}

#[test]
fn the_rows_follow_the_wheel() {
    let mut test = make_browser(BROWSER, FILE_ROW);
    let gone = row_of(&test, 5);
    assert!(scroll(&mut test, OVER_LIST, -5.0));
    assert_eq!(offset(&test), 480.0);
    test.update();
    assert!(row_items(&test).into_iter().eq(11..=22));
    assert!(!test.ui.world().entities().is_alive(gone));
    assert_eq!(label(&test, 12), "file_12".into());
    assert_eq!(test.area(row_of(&test, 12))[1], 100.0);

    assert!(!scroll(&mut test, at(1500.0, 900.0), -3.0));
    assert_eq!(offset(&test), 480.0);

    scroll(&mut test, OVER_LIST, 100.0);
    assert_eq!(offset(&test), 0.0);
    scroll(&mut test, OVER_LIST, -1000.0);
    assert_eq!(offset(&test), 1000.0 * 40.0 - 400.0);
    test.update();
    assert_eq!(row_items(&test).last(), Some(&999));
    assert_eq!(label(&test, 999), "file_999".into());
}

#[test]
fn a_scroll_bar_is_drawn_while_the_rows_overflow_and_the_rows_always_leave_it_room() {
    // The bar has the last 10 pixels, 690 to 700.
    let draws_bar = |test: &TestUi| {
        let mut vertices = test.ui.draw_list().vertices.iter();
        vertices.any(|vertex| vertex.position.x > 689.0 && vertex.position.x < 701.0)
    };
    let row_width = |test: &TestUi| test.area(row_of(test, 0))[2];
    let mut test = make_browser(BROWSER, FILE_ROW);
    assert!(draws_bar(&test));
    assert_eq!(row_width(&test), 590.0);

    test.game_mut::<ContentViewModel>().files.truncate(3);
    test.update();
    test.update();
    assert!(!draws_bar(&test));
    assert_eq!(row_width(&test), 590.0);
}

#[test]
fn the_thumb_of_the_scroll_bar_drags_the_list_and_a_press_on_the_track_jumps_there() {
    // The smallest thumb of the style is 32 pixels high, so it travels 368 pixels for all of the scrolling.
    let scrolled = |thumb_top: f32| thumb_top / 368.0 * (1000.0 * 40.0 - 400.0);
    let on_bar = |y: f32| at(695.0, y);
    let mut test = make_browser(BROWSER, FILE_ROW);

    let pressed = test.press(on_bar(480.0));
    assert!(pressed.pointer_used);
    assert_eq!(pressed.actions, []);
    assert_near(offset(&test), scrolled(480.0 - 16.0 - 100.0));
    test.update();
    test.drag(on_bar(300.0));
    assert_near(offset(&test), scrolled(184.0));
    test.update();
    test.drag(on_bar(20.0));
    assert_eq!(offset(&test), 0.0);
    test.update();
    assert_eq!(test.release(on_bar(20.0)).actions, []);
    test.update();
    test.point(on_bar(300.0));
    assert_eq!(offset(&test), 0.0);

    // A press on the thumb keeps the point that it took.
    test.press(on_bar(110.0));
    assert_eq!(offset(&test), 0.0);
    test.update();
    test.drag(on_bar(202.0));
    assert_near(offset(&test), scrolled(92.0));
}

#[test]
fn the_scroll_bar_is_inside_the_border_and_as_large_as_the_display_makes_it() {
    let overflow = r#""overflow_y": "Scroll""#;
    let bordered = replaced(
        BROWSER,
        overflow,
        &format!(r#"{overflow}, "border_pixels": 4"#),
    );
    let mut test = make_browser(&bordered, FILE_ROW);
    test.update_at(960, 540);
    test.update_at(960, 540);
    // At half the size the list is 300 x 200 at 50, 50 with borders of 2, the bar 5 wide in 196 of height, and the
    // thumb 16 high.
    let list = test.entity("list");
    assert_eq!(test.area(list), [50.0, 50.0, 300.0, 200.0]);
    let reach_pixels = test.placed(list).content_size_pixels.y - 196.0;
    test.press(at(345.0, 150.0));
    let half_way = 90.0 / 180.0 * reach_pixels * 2.0;
    assert_near(offset(&test), half_way);
    test.release(at(345.0, 150.0));
    test.update_at(960, 540);

    test.press(at(341.0, 60.0));
    assert_near(offset(&test), half_way);
}

#[test]
fn moving_the_focus_down_scrolls_to_the_focused_row() {
    let mut test = make_browser(BROWSER, FILE_ROW);
    for _ in 0..13 {
        test.input(UiInput {
            pressed_direction: Some(UiDirection::Down),
            ..UiInput::default()
        });
        test.update();
    }
    assert_eq!(test.focused_entity(), Some(row_of(&test, 12)));
    assert_eq!(offset(&test), 13.0 * 40.0 - 400.0);
    let [_, top, _, height] = test.area(row_of(&test, 12));
    assert_eq!(top + height, 500.0);
}

#[test]
fn a_scrolled_list_that_gets_shorter_shows_what_is_left() {
    let mut test = make_browser(BROWSER, FILE_ROW);
    scroll(&mut test, OVER_LIST, -50.0);
    test.game_mut::<ContentViewModel>().files.truncate(3);
    test.update();
    test.update();
    assert_eq!(rows(&test).shown_item_count, 3);
    assert_eq!(row_items(&test), [0, 1, 2]);
    assert_eq!(label(&test, 2), "file_2".into());
}

/// What a player sees of the list and its rows, and how far it scrolls.
fn visible(test: &TestUi) -> (Vec<(Json, [f32; 4])>, [f32; 4], f32) {
    let list = test.entity("list");
    let [left, top, width, height] = test.area(list);
    let items = row_items(test).into_iter();
    let seen = items
        .map(|item| (label(test, item), test.area(row_of(test, item))))
        .filter(|(_, area)| area[1] < top + height && area[1] + area[3] > top);
    let content = test.placed(list).content_size_pixels.y;
    (seen.collect(), [left, top, width, height], content)
}

/// With a clip that must play from the start, every item has a row.
fn with_every_row(row: &str) -> String {
    let row = replaced(
        row,
        r#""height": "40px""#,
        r#""height": "40px", "flex_shrink_factor": 0"#,
    );
    replaced(
        &row,
        r#""Button": {"style": "row"}"#,
        r#""Button": {"style": "row"}, "UiAnimation": {"keys": [{"time_sec": 0}]}"#,
    )
}

#[test]
fn leaving_rows_out_does_not_show() {
    let own_height = r#""height": "400px""#;
    let list_nodes = [
        own_height,
        r#""height": "400px", "row_gap": "6px""#,
        r#""height": "400px", "padding.top": "90px", "padding.bottom": "50px", "border_pixels": 3"#,
        r#""max_height": "300px", "row_gap": "2px", "align_items": "Center""#,
    ];
    for list_node in list_nodes {
        let screen = replaced(BROWSER, own_height, list_node);
        let mut some = make_browser(&screen, FILE_ROW);
        let mut all = make_browser(&screen, &with_every_row(FILE_ROW));
        assert_eq!(row_items(&all).len(), 1000);
        for wheel_steps in [0.0, -1.0, -7.0, -500.0, 3.0, -5000.0, 40.0] {
            for test in [&mut some, &mut all] {
                scroll(test, OVER_LIST, wheel_steps);
                test.update();
            }
            assert!(row_items(&some).len() < 20, "{list_node}");
            assert_eq!(visible(&some), visible(&all), "{list_node}");
        }
        for count in [2, 500, 0, 9] {
            for test in [&mut some, &mut all] {
                let files = (0..count).map(|file| format!("file_{file}")).collect();
                test.game_mut::<ContentViewModel>().files = files;
                test.update();
                // Rows that came show in the same frame, also when the list gets higher with them.
            }
            assert_eq!(visible(&some), visible(&all), "{list_node}, {count} files");
        }
    }
}

#[test]
fn every_item_has_a_row_where_the_place_of_a_row_depends_on_others() {
    let row_count = |screen: &str, row: &str| row_items(&make_browser(screen, row)).len();
    let screens = [
        (r#""overflow_y": "Scroll""#, r#""overflow_y": "Clip""#),
        (r#""ScrollPosition": {"bar": "scroll_bar"},"#, ""),
        (
            r#""flex_direction": "Column""#,
            r#""flex_direction": "Row", "flex_wrap": "Wrap""#,
        ),
        (
            r#""flex_direction": "Column""#,
            r#""flex_direction": "Column", "justify_content": "Center""#,
        ),
        // The widest row decides its width.
        (r#""width": "600px","#, ""),
    ];
    for (old, new) in screens {
        assert_eq!(row_count(&replaced(BROWSER, old, new), FILE_ROW), 1000);
    }
    let row_nodes = [
        r#""min_height": "40px""#,
        r#""height": "10%""#,
        r#""height": "40px", "margin.bottom": "4px""#,
    ];
    for row_node in row_nodes {
        let row = replaced(FILE_ROW, r#""height": "40px""#, row_node);
        assert_eq!(row_count(BROWSER, &row), 1000, "{row_node}");
    }
}

#[test]
fn a_list_as_wide_as_its_parent_makes_only_the_rows_in_view() {
    let pane = |parent: &str, page: &str, more: &str| {
        format!(
            r#"{{"schema_version": 5, "screen": "browser", "entities": [
            {{"name": "pane", "components": {{
              "Node": {{"position_type": "Absolute", "left": "0px", "top": "0px", "width": "600px", "height": "400px", {parent}}}}}}},
            {{"name": "page", "components": {{
              "Node": {{"flex_direction": "Column", {page}}}, "ChildOf": {{"parent": "pane"}}}}}},
            {{"name": "list", "components": {{
              "Node": {{"flex_direction": "Column", "flex_grow_factor": 1, "overflow_y": "Scroll"}},
              "ScrollPosition": {{}},
              "UiList": {{"from": "ContentViewModel.files", "template": "game://ui/row.ui.json"}},
              "ChildOf": {{"parent": "page"}}}}}}{more}]}}"#
        )
    };
    let leaves_rows_out = |screen: &str| row_items(&make_browser(screen, FILE_ROW)).len() < 20;
    let (row, column) = (
        r#""flex_direction": "Row""#,
        r#""flex_direction": "Column""#,
    );
    let grows = r#""flex_grow_factor": 1"#;
    let beside =
        r#", {"name": "beside", "components": {"Node": {}, "ChildOf": {"parent": "pane"}}}"#;
    assert!(leaves_rows_out(&pane(row, grows, "")));
    assert!(leaves_rows_out(&pane(
        row,
        r#""flex_basis": "300px""#,
        beside
    )));
    assert!(leaves_rows_out(&pane(row, r#""width": "50%""#, beside)));
    assert!(!leaves_rows_out(&pane(row, grows, beside)));
    assert!(!leaves_rows_out(&pane(row, r#""flex_grow_factor": 0"#, "")));
    let page_height = r#""height": "400px""#;
    assert!(leaves_rows_out(&pane(column, page_height, beside)));
    let centered = format!(r#"{column}, "align_items": "Center""#);
    assert!(!leaves_rows_out(&pane(&centered, page_height, "")));
}

fn press(test: &mut TestUi, direction: UiDirection) -> Json {
    test.input(UiInput {
        gamepad_in_use: true,
        pressed_direction: Some(direction),
        ..UiInput::default()
    });
    test.update();
    test.update();
    let focused = test.focused_entity().unwrap();
    let items = row_items(test).into_iter();
    let mut focused_row = items.filter(|item| row_of(test, *item) == focused);
    label(test, focused_row.next().unwrap())
}

#[test]
fn a_gamepad_goes_from_one_end_of_a_long_list_to_the_other() {
    let mut test = make_browser(BROWSER, FILE_ROW);
    press(&mut test, UiDirection::Down);
    assert_eq!(press(&mut test, UiDirection::Up), "file_999".into());
    assert_eq!(offset(&test), 1000.0 * 40.0 - 400.0);
    assert_eq!(press(&mut test, UiDirection::Up), "file_998".into());
    assert_eq!(press(&mut test, UiDirection::Down), "file_999".into());
    assert_eq!(press(&mut test, UiDirection::Down), "file_0".into());
    assert_eq!(offset(&test), 0.0);
}

#[test]
fn a_gamepad_goes_on_from_a_row_that_was_scrolled_out_of_view() {
    let mut test = make_browser(BROWSER, FILE_ROW);
    for _ in 0..4 {
        press(&mut test, UiDirection::Down);
    }
    scroll(&mut test, OVER_LIST, -100.0);
    test.update();
    assert_eq!(press(&mut test, UiDirection::Down), "file_4".into());
}

#[test]
fn a_held_row_stays_when_it_is_scrolled_out_of_view() {
    let mut test = make_browser(BROWSER, FILE_ROW);
    test.press(OVER_LIST);
    let held = row_of(&test, 1);
    let list = test.entity("list");
    test.set(list, r#"{"ScrollPosition": {"offset_pixels": [0, 8000]}}"#);
    test.drag(OVER_LIST);
    test.update();
    assert_eq!(row_of(&test, 1), held);
    assert!(row_items(&test).contains(&205));
}

#[derive(Clone, Debug, Reflect)]
struct WatchedFile {
    label: Watched,
}
#[derive(Clone, Debug, Reflect, ViewModel)]
struct WatchedContentViewModel {
    files: Vec<WatchedFile>,
}

#[test]
fn a_list_reads_only_the_items_in_view() {
    let labels = |items: std::ops::RangeInclusive<usize>| -> Vec<String> {
        items.map(|item| format!("file_{item:03}")).collect()
    };
    let row = replaced(FILE_ROW, r#""from": "item""#, r#""from": "item.label""#);
    let files = labels(0..=999).into_iter().map(|label| WatchedFile {
        label: Watched(label),
    });
    let content = WatchedContentViewModel {
        files: files.collect(),
    };
    let test = TestUi::with_files(&[("game://ui/row.ui.json", &row)]).with_game(content);
    let screen = replaced(
        BROWSER,
        "ContentViewModel.files",
        "WatchedContentViewModel.files",
    );

    // The first frame does not know the height of the list yet and takes that of the display.
    let mut test = open_list(test, &screen);
    assert_eq!(read_labels().last().unwrap(), "file_027");
    test.update();
    assert_eq!(read_labels(), labels(0..=10));
    scroll(&mut test, OVER_LIST, -5.0);
    read_labels();
    test.update();
    assert_eq!(read_labels(), labels(11..=22));
}

#[derive(Clone, Debug, Reflect)]
struct ValueItem {
    key: String,
    value: String,
}
#[derive(Clone, Debug, Reflect, ViewModel)]
struct ValuesViewModel {
    rows: Vec<ValueItem>,
}

const VALUES: &str = r#"{"schema_version": 5, "screen": "values", "input_mode": "menu", "entities": [
    {"name": "list", "components": {
      "Node": {"position_type": "Absolute", "left": "0px", "top": "0px", "width": "400px", "height": "200px",
               "flex_direction": "Column", "overflow_y": "Scroll"},
      "ScrollPosition": {},
      "UiList": {"from": "ValuesViewModel.rows", "template": "game://ui/row.ui.json"}}}]}"#;
const VALUE_ROW: &str = r#"{"schema_version": 5, "screen": "row", "entities": [
    {"name": "field", "components": {
      "Node": {"height": "40px", "overflow_x": "Scroll"},
      "Panel": {},
      "Button": {"style": "text_input"},
      "TextInput": {"style": "text_input", "max_characters": 20},
      "ScrollPosition": {},
      "UiAction": {"name": "values.text"},
      "UiBind": {"bindings": [{"to": "TextInput.text", "from": "item.value"}]}}},
    {"name": "text", "components": {
      "Node": {"flex_shrink_factor": 0},
      "Text": {"key": "placeholder", "style": "body"},
      "TextLayout": {"line_break": "NoWrap"},
      "ChildOf": {"parent": "field"}}}]}"#;

/// Thirty text fields, with an x typed into the second one.
fn type_in_second_row() -> TestUi {
    let row = |row: u32| ValueItem {
        key: format!("row {row}"),
        value: row.to_string(),
    };
    let rows = (0..30).map(row).collect();
    let mut test = TestUi::with_files(&[("game://ui/row.ui.json", VALUE_ROW)])
        .with_game(ValuesViewModel { rows });
    test.allow_actions(&["values.text"]);
    let mut test = open_list(test, VALUES);
    test.click(at(100.0, 60.0));
    let typed = test.edit([UiEditKey::Type("x".into()).into()]);
    assert_eq!(typed.actions[0].row.unwrap().item, 1);
    test.update();
    test
}
fn submit(test: &mut TestUi) -> UiRequestedAction {
    let submitted = test.edit([UiEditKey::Submit.into()]);
    let action = submitted.actions.last().unwrap().clone();
    assert_eq!(
        action.value,
        UiControlValue::TextEdit(UiTextEdit::Submitted)
    );
    assert!(action.text.contains('x'), "{}", action.text);
    action
}

#[test]
fn typed_text_stays_with_its_item_when_rows_come_before_it() {
    let mut test = type_in_second_row();
    let reset = ValueItem {
        key: "reset".into(),
        value: "Reset".into(),
    };
    test.game_mut::<ValuesViewModel>().rows.insert(0, reset);
    test.update();
    assert_eq!(submit(&mut test).row.unwrap().item, 2);
}

#[test]
fn typed_text_outlives_its_row_being_scrolled_out_of_view() {
    let mut test = type_in_second_row();
    let list = test.entity("list");
    test.set(list, r#"{"ScrollPosition": {"offset_pixels": [0, 800]}}"#);
    test.update();
    test.update();
    assert_eq!(submit(&mut test).row.unwrap().item, 1);
}

#[derive(Clone, Debug, Reflect)]
struct OutlineItem {
    name: String,
    depth: u32,
}
#[derive(Clone, Debug, Reflect, ViewModel)]
struct OutlineViewModel {
    items: Vec<OutlineItem>,
}

const OUTLINE: &str = r#"{"schema_version": 5, "screen": "outline", "input_mode": "menu", "entities": [
    {"name": "list", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "100px", "width": "600px", "height": "400px",
               "flex_direction": "Column", "overflow_y": "Scroll"},
      "ScrollPosition": {},
      "UiList": {"from": "OutlineViewModel.items", "template": "game://ui/row.ui.json"},
      "UiTree": {"indent_pixels": 20}}}]}"#;
const OUTLINE_ROW: &str = r#"{"schema_version": 5, "screen": "row", "entities": [
    {"name": "row", "components": {"Node": {"height": "40px", "flex_direction": "Row"}}},
    {"name": "toggle", "components": {
      "Node": {"width": "40px", "height": "40px"},
      "Button": {"style": "row"},
      "Checkbox": {"style": "checkbox"},
      "TreeToggle": {},
      "Visibility": {"value": "Inherited"},
      "ChildOf": {"parent": "row"}}}]}"#;

fn make_outline() -> TestUi {
    let items = [
        ("level", 0),
        ("room", 1),
        ("lamp", 2),
        ("chair", 2),
        ("hall", 1),
        ("props", 0),
    ];
    let items = items.map(|(name, depth)| OutlineItem {
        name: name.into(),
        depth,
    });
    let test =
        TestUi::with_files(&[("game://ui/row.ui.json", OUTLINE_ROW)]).with_game(OutlineViewModel {
            items: items.to_vec(),
        });
    open_list(test, OUTLINE)
}
fn click_toggle(test: &mut TestUi, item: u32) {
    let [left, top, width, height] = test.area(in_row(test, item, "toggle"));
    test.click(at(left + width * 0.5, top + height * 0.5));
}
fn toggle_shows(test: &TestUi, item: u32) -> VisibilityMode {
    let toggle = in_row(test, item, "toggle");
    test.get::<Visibility>(toggle).value
}

#[test]
fn a_tree_starts_with_its_roots_collapsed() {
    let test = make_outline();
    assert_eq!(row_items(&test), [0, 5]);
    assert_eq!(rows(&test).shown_item_count, 2);
    assert_eq!(toggle_shows(&test, 0), VisibilityMode::Inherited);
    assert_eq!(toggle_shows(&test, 5), VisibilityMode::Hidden);
    let toggle: &Checkbox = test.get(in_row(&test, 0, "toggle"));
    assert!(!toggle.checked);
}

#[test]
fn the_toggle_of_a_row_expands_and_collapses_its_item() {
    let mut test = make_outline();
    click_toggle(&mut test, 0);
    assert_eq!(row_items(&test), [0, 1, 4, 5]);
    let toggle: &Checkbox = test.get(in_row(&test, 0, "toggle"));
    assert!(toggle.checked);
    assert_eq!(test.of::<UiTreeRuntime>("list").expanded, ["0"]);
    assert_eq!(test.area(row_of(&test, 4))[..2], [120.0, 180.0]);

    click_toggle(&mut test, 1);
    assert_eq!(row_items(&test), [0, 1, 2, 3, 4, 5]);
    assert_eq!(test.area(row_of(&test, 2))[..2], [140.0, 180.0]);

    // What is expanded further down is kept.
    click_toggle(&mut test, 0);
    assert_eq!(row_items(&test), [0, 5]);
    click_toggle(&mut test, 0);
    assert_eq!(row_items(&test), [0, 1, 2, 3, 4, 5]);

    test.game_mut::<OutlineViewModel>().items.truncate(1);
    test.update();
    assert_eq!(row_items(&test), [0]);
    assert_eq!(test.of::<UiTreeRuntime>("list").expanded, ["0"]);
    assert_eq!(toggle_shows(&test, 0), VisibilityMode::Hidden);
}

const BROWSER_PATH: &str = "game://ui/browser.ui.json";

#[test]
fn a_template_with_a_wrong_field_is_refused() {
    let row = replaced(
        FILE_ROW,
        r#""height": "40px""#,
        r#""height": "40px", "widht": "9px""#,
    );
    let files = vec!["a".to_owned()];
    let mut test = TestUi::with_files(&[("game://ui/row.ui.json", &row)])
        .with_game(ContentViewModel { files });
    let game = test.game.as_ref();
    let loaded = (test.ui).load_screen(BROWSER_PATH, &json(BROWSER), game);
    let refused = loaded.unwrap_err().message;
    assert!(refused.contains("widht"), "{refused}");
}

#[test]
fn a_reloaded_screen_shows_its_changed_row_template() {
    let mut test = make_browser(BROWSER, FILE_ROW);
    assert_eq!(test.area(row_of(&test, 0))[3], 40.0);
    let taller = replaced(FILE_ROW, "40px", "60px");
    test.files.0.set("game://ui/row.ui.json", taller.as_str());
    let shown = test.ui.open_screens().next().unwrap().to_owned();
    assert_eq!(
        test.ui.template_paths().collect::<Vec<_>>(),
        ["game://ui/row.ui.json"]
    );
    let game = test.game.as_ref();
    (test.ui.reload_screen(&shown, &json(BROWSER), game)).unwrap();
    test.update();
    test.update();
    assert_eq!(test.area(row_of(&test, 0))[3], 60.0);
}

//! Rows go on with their items when the items of a list move.

use plana_core::logging::capture;
use plana_core::reflect::Reflect;
use plana_ui::components::UiListRuntime;
use plana_ui::resources::UiEditKey;
use plana_world::entity::EntityId;
use plana_world::{Resource, ViewModel};

use crate::support::{TestUi, at};

#[derive(Clone, Debug, Reflect)]
struct Ware {
    key: String,
    value: String,
    depth: u32,
}
fn item(key: &str, depth: u32) -> Ware {
    Ware {
        key: key.into(),
        value: key.into(),
        depth,
    }
}
#[derive(Clone, Debug, Reflect, Resource, ViewModel)]
struct GoodsViewModel {
    rows: Vec<Ware>,
}

const ROW_PATH: &str = "game://ui/row.ui.json";

/// A menu with one list of 400 x 400 pixels at 0, 100.
fn list_screen(list_components: &str) -> String {
    format!(
        r#"{{"schema_version": 5, "screen": "goods", "input_mode": "menu", "entities": [
        {{"name": "list", "components": {{
          "Node": {{"position_type": "Absolute", "left": "0px", "top": "100px", "width": "400px", "height": "400px",
                   "flex_direction": "Column", "overflow_y": "Scroll"}},
          "ScrollPosition": {{}}, {list_components}}}}}]}}"#
    )
}
const VIRTUAL_LIST: &str = r#""UiList": {"from": "GoodsViewModel.rows", "template": "game://ui/row.ui.json", "virtual": true}"#;
const PLAIN_LIST: &str =
    r#""UiList": {"from": "GoodsViewModel.rows", "template": "game://ui/row.ui.json"}"#;
const BUTTON_ROW: &str = r#"{"schema_version": 5, "screen": "row", "entities": [
    {"name": "row", "components": {"Node": {"height": "40px", "flex_shrink_factor": 0}, "Button": {"style": "row"},
      "UiAction": {"name": "goods.pick"}}}]}"#;

fn open_list(screen: &str, row: &str, rows: Vec<Ware>) -> TestUi {
    let mut test = TestUi::with_files(&[(ROW_PATH, row)]).with_game(GoodsViewModel { rows });
    test.allow_actions(&["goods.pick", "goods.text"]);
    test.load(screen);
    test.update();
    test.update();
    test
}
fn row_items(test: &TestUi) -> Vec<u32> {
    let list: &UiListRuntime = test.of("list");
    list.rows.iter().map(|row| row.item).collect()
}
fn row_entity(test: &TestUi, item: u32) -> EntityId {
    let list: &UiListRuntime = test.of("list");
    let row = list.rows.iter().find(|row| row.item == item).unwrap();
    test.ui.world().entities().resolve(&row.entity).unwrap()
}

const VALUE_ROW: &str = r#"{"schema_version": 5, "screen": "row", "entities": [
    {"name": "field", "components": {
      "Node": {"height": "40px", "overflow_x": "Scroll", "flex_shrink_factor": 0},
      "Panel": {}, "Button": {"style": "text_input"},
      "TextInput": {"style": "text_input", "max_characters": 20},
      "ScrollPosition": {}, "UiAction": {"name": "goods.text"},
      "UiBind": {"bindings": [{"to": "TextInput.text", "from": "item.value"}]}}},
    {"name": "text", "components": {
      "Node": {"flex_shrink_factor": 0}, "Text": {"key": "placeholder", "style": "body"},
      "TextLayout": {"line_break": "NoWrap"}, "ChildOf": {"parent": "field"}}}]}"#;

#[test]
fn typed_text_stays_with_its_item_in_a_list_that_is_not_virtual() {
    let rows = vec![item("a", 0), item("b", 0), item("c", 0)];
    let mut test = open_list(&list_screen(PLAIN_LIST), VALUE_ROW, rows);
    test.click(at(100.0, 160.0));
    let typed = test.edit([UiEditKey::Type("x".into()).into()]);
    assert_eq!(typed.actions[0].row.unwrap().item, 1);
    test.update();
    test.game_mut::<GoodsViewModel>()
        .rows
        .insert(0, item("new", 0));
    test.update();
    let submitted = test.edit([UiEditKey::Submit.into()]);
    let action = submitted.actions.last().unwrap();
    assert!(action.text.contains('x'), "{}", action.text);
    assert_eq!(action.row.unwrap().item, 2);
}

#[test]
fn rows_with_the_same_key_can_be_clicked() {
    let rows = vec![item("potion", 0), item("potion", 0)];
    let mut test = open_list(&list_screen(VIRTUAL_LIST), BUTTON_ROW, rows);
    let second = row_entity(&test, 1);
    test.update();
    assert_eq!(row_entity(&test, 1), second, "made again in every frame");
    let clicked = test.click(at(100.0, 160.0));
    assert_eq!(clicked.actions.len(), 1);
    assert_eq!(clicked.actions[0].row.unwrap().item, 1);
}

#[test]
fn several_items_with_one_key_are_told_once() {
    let ((), logs) = capture(|| {
        let rows = vec![item("potion", 0), item("potion", 0)];
        let mut test = open_list(&list_screen(PLAIN_LIST), BUTTON_ROW, rows);
        test.update();
    });
    let told = logs.iter().filter(|(_, text)| text.contains("'potion'"));
    assert_eq!(told.count(), 1);
}

#[test]
fn what_is_expanded_in_a_tree_stays_when_an_item_comes_before_it() {
    let tree = format!(r#"{VIRTUAL_LIST}, "UiTree": {{"indent_pixels": 20}}"#);
    let row = r#"{"schema_version": 5, "screen": "row", "entities": [
        {"name": "row", "components": {"Node": {"height": "40px"}}},
        {"name": "toggle", "components": {
          "Node": {"width": "40px", "height": "40px"}, "Button": {"style": "row"},
          "Checkbox": {"style": "checkbox"}, "TreeToggle": {}, "Visibility": {"value": "Inherited"},
          "ChildOf": {"parent": "row"}}}]}"#;
    let rows = vec![item("level", 0), item("room", 1), item("props", 0)];
    let mut test = open_list(&list_screen(&tree), row, rows);
    assert_eq!(row_items(&test), [0, 2]);
    test.click(at(20.0, 120.0));
    assert_eq!(row_items(&test), [0, 1, 2]);
    test.game_mut::<GoodsViewModel>()
        .rows
        .insert(0, item("new", 0));
    test.update();
    test.update();
    // new, level, its room, props.
    assert_eq!(row_items(&test), [0, 1, 2, 3]);
}

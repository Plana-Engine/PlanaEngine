use plana_core::json::Json;
use plana_core::math::Vec2;
use plana_core::reflect::Reflect;
use plana_core::string_id::StringId;
use plana_core::ui_control::{UiControlValue, UiRowPlace};
use plana_ui::components::{Dropdown, DropdownRuntime, NodeRuntime, Text, UiListRuntime};
use plana_ui::resources::{UiDirection, UiRequestedAction};
use plana_world::components::Name;
use plana_world::entity::EntityId;
use plana_world::{Resource, ViewModel};

use crate::support::{TestUi, asked, asked_with, at, id, json, replaced};

#[derive(Clone, Debug, Reflect, Resource, ViewModel)]
struct LanguageViewModel {
    chosen: u32,
}

const LANGUAGES: &str = r#"{"schema_version": 5, "screen": "language", "input_mode": "menu",
  "cancel_action": "settings.close", "entities": [
    {"name": "row", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "100px", "width": "400px", "height": "60px",
               "overflow_x": "Clip", "overflow_y": "Clip"}}},
    {"name": "language", "components": {
      "Node": {"width": "400px", "height": "60px"}, "Panel": {}, "Button": {"style": "button"}, "Dropdown": {},
      "UiAction": {"name": "settings.language"}, "ChildOf": {"parent": "row"}}},
    {"name": "face", "components": {
      "Node": {}, "Text": {"key": "lang.none", "style": "body"}, "ChildOf": {"parent": "language"}}},
    {"name": "popup", "components": {
      "Node": {"position_type": "Absolute", "left": "0px", "top": "100%", "width": "100%", "flex_direction": "Column"},
      "Panel": {"style": "panel"}, "Popup": {}, "GlobalZIndex": {"value": 1}, "ChildOf": {"parent": "language"}}},
    {"name": "english", "components": {
      "Node": {"height": "60px"}, "Button": {"style": "row"}, "ChildOf": {"parent": "popup"}}},
    {"name": "english_text", "components": {
      "Node": {}, "Text": {"key": "lang.en", "style": "body"}, "ChildOf": {"parent": "english"}}},
    {"name": "korean", "components": {
      "Node": {"height": "60px"}, "Button": {"style": "row"}, "ChildOf": {"parent": "popup"}}},
    {"name": "korean_text", "components": {
      "Node": {}, "Text": {"key": "lang.ko", "style": "body", "args": {"region": "KR"}},
      "ChildOf": {"parent": "korean"}}},
    {"name": "japanese", "components": {
      "Node": {"height": "60px"}, "Button": {"style": "row"}, "ChildOf": {"parent": "popup"}}},
    {"name": "japanese_text", "components": {
      "Node": {}, "Text": {"key": "lang.ja", "style": "body"}, "ChildOf": {"parent": "japanese"}}},
    {"name": "apply", "components": {
      "Node": {"position_type": "Absolute", "left": "250px", "top": "200px", "width": "400px", "height": "60px"},
      "Panel": {}, "Button": {"style": "button"}, "UiAction": {"name": "settings.apply"}}}]}"#;

const ON_DROPDOWN: Vec2 = Vec2::new(300.0, 130.0);
const ON_KOREAN: Vec2 = Vec2::new(300.0, 250.0);
const ON_APPLY_BESIDE_THE_LIST: Vec2 = Vec2::new(600.0, 230.0);

fn open_languages() -> TestUi {
    let mut test = TestUi::new().with_game(LanguageViewModel { chosen: 0 });
    test.allow_actions(&["settings.apply", "settings.close", "settings.language"]);
    test.load(LANGUAGES);
    test.update();
    test
}
fn is_open(test: &TestUi) -> bool {
    test.of::<DropdownRuntime>("language").open
}
fn selected(test: &TestUi) -> u32 {
    test.of::<Dropdown>("language").selected
}
fn face(test: &TestUi) -> String {
    test.of::<Text>("face")
        .key
        .map_or("", StringId::text)
        .to_owned()
}
fn chose(option: u32) -> UiRequestedAction {
    asked_with("settings.language", UiControlValue::Option(option))
}

#[test]
fn a_dropdown_opens_its_list_over_the_screen_and_asks_for_the_chosen_option() {
    let mut test = open_languages();
    assert!(!test.of::<NodeRuntime>("popup").shown);
    assert_eq!(face(&test), "lang.en");

    assert_eq!(test.click(ON_DROPDOWN).actions, []);
    assert!(is_open(&test));
    assert_eq!(test.focused(), None);
    let popup: &NodeRuntime = test.of("popup");
    assert!(popup.shown);
    assert_eq!(popup.clip_max_pixels, at(1920.0, 1080.0));
    let korean: &NodeRuntime = test.of("korean");
    assert_eq!(korean.position_pixels, at(100.0, 220.0));
    assert!(korean.stack_index > test.of::<NodeRuntime>("apply").stack_index);

    assert_eq!(test.click(ON_KOREAN).actions, [chose(1)]);
    assert!(!is_open(&test));
    assert_eq!(selected(&test), 1);
    assert_eq!(test.focused(), None);
    assert!(!test.of::<NodeRuntime>("popup").shown);
    assert_eq!(face(&test), "lang.ko");
    assert_eq!(test.of::<Text>("face").args.0["region"], "KR".into());

    // The list no longer covers what is under it.
    let clicked = test.click(ON_KOREAN);
    assert_eq!(clicked.actions, [asked("settings.apply")]);
}

#[test]
fn keys_choose_another_option_when_the_chosen_one_is_disabled() {
    let mut test = open_languages();
    let english = test.entity("english");
    test.set(english, r#"{"Button": {"style": "row", "disabled": true}}"#);
    test.key(|it| it.pressed_direction = Some(UiDirection::Down));
    test.key(|it| it.confirm_pressed = true);
    test.update();
    test.key(|_| {});
    assert_eq!(test.focused().unwrap(), "korean");
    test.key(|it| it.pressed_direction = Some(UiDirection::Down));
    let confirmed = test.key(|it| it.confirm_pressed = true);
    assert_eq!(confirmed.actions, [chose(2)]);
}

#[test]
fn the_list_stays_on_the_screen() {
    let mut test = open_languages();
    let row = test.entity("row");
    test.set(row, r#"{"Node": {"top": "1000px"}}"#);
    test.update();
    test.click_on("language");
    let popup: &NodeRuntime = test.of("popup");
    assert!(popup.shown);
    assert!(popup.position_pixels.y + popup.size_pixels.y <= 1080.0);
}

#[test]
fn a_second_click_closes_the_list() {
    let mut test = open_languages();
    test.click(ON_DROPDOWN);
    assert!(is_open(&test));
    assert_eq!(test.click(ON_DROPDOWN).actions, []);
    assert!(!is_open(&test));
}

#[test]
fn a_click_beside_an_open_list_only_closes_it() {
    let mut test = open_languages();
    test.click(ON_DROPDOWN);
    test.key(|it| it.pressed_direction = Some(UiDirection::Down));
    assert_eq!(test.focused().unwrap(), "english");
    let beside = test.press(ON_APPLY_BESIDE_THE_LIST);
    assert!(beside.pointer_used);
    assert_eq!(test.release(ON_APPLY_BESIDE_THE_LIST).actions, []);
    assert!(!is_open(&test));
    assert_eq!(test.focused(), None);
}

#[test]
fn keys_choose_an_option_and_go_nowhere_else_while_the_list_is_open() {
    let mut test = open_languages();
    test.key(|it| it.pressed_direction = Some(UiDirection::Down));
    assert_eq!(test.focused().unwrap(), "language");
    test.key(|it| it.confirm_pressed = true);
    test.update();
    test.key(|_| {});
    assert_eq!(test.focused().unwrap(), "english");
    for _ in 0..3 {
        test.key(|it| it.pressed_direction = Some(UiDirection::Down));
    }
    assert_eq!(test.focused().unwrap(), "japanese");

    assert_eq!(test.key(|it| it.cancel_pressed = true).actions, []);
    assert!(!is_open(&test));
    assert_eq!(selected(&test), 0);
    assert_eq!(test.focused().unwrap(), "language");
    let cancelled = test.key(|it| it.cancel_pressed = true);
    assert_eq!(cancelled.actions, [asked("settings.close")]);

    test.key(|it| it.confirm_pressed = true);
    test.update();
    test.key(|it| it.pressed_direction = Some(UiDirection::Down));
    let confirmed = test.key(|it| it.confirm_pressed = true);
    assert_eq!(confirmed.actions, [chose(1)]);
    assert!(!is_open(&test));
    assert_eq!(test.focused().unwrap(), "language");
}

#[test]
fn a_bound_dropdown_shows_the_choice_of_the_game() {
    let mut test = open_languages();
    let bound = r#""Dropdown": {},
        "UiBind": {"bindings": [{"to": "Dropdown.selected", "from": "LanguageViewModel.chosen"}]},"#;
    test.load(&replaced(LANGUAGES, r#""Dropdown": {},"#, bound));
    test.game_mut::<LanguageViewModel>().chosen = 2;
    test.update();
    assert_eq!(selected(&test), 2);
    assert_eq!(face(&test), "lang.ja");
}

#[test]
fn a_dropdown_needs_one_list_and_a_list_needs_a_dropdown() {
    let mut test = open_languages();
    let in_front = r#""GlobalZIndex": {"value": 1},"#;
    let elsewhere = replaced(
        LANGUAGES,
        r#""Popup": {}, "GlobalZIndex": {"value": 1}, "ChildOf": {"parent": "language"}"#,
        r#""Popup": {}, "GlobalZIndex": {"value": 1}, "ChildOf": {"parent": "row"}"#,
    );
    for (screen, reason) in [
        (replaced(LANGUAGES, in_front, ""), "GlobalZIndex"),
        (replaced(LANGUAGES, r#""Popup": {},"#, ""), "Popup"),
        (elsewhere, "Popup"),
    ] {
        let error = test.load_error(&screen);
        assert!(error.contains(reason), "{error}");
    }
}

#[test]
fn options_swapped_in_the_file_are_chosen_by_where_they_show() {
    let mut test = open_languages();
    let mut swapped = json(LANGUAGES);
    let entities = &mut swapped["entities"];
    let place = |name: &str| {
        let mut entities = entities.elements().iter();
        entities.position(|entity| entity.str_or("name", "") == name)
    };
    let (korean, japanese) = (place("korean").unwrap(), place("japanese").unwrap());
    let moved = entities[korean].clone();
    entities[korean] = entities[japanese].clone();
    entities[japanese] = moved;
    let path = "game://ui/test.ui.json";
    test.ui
        .reload_screen(path, &swapped, test.game.as_ref())
        .unwrap();
    test.update();
    test.click(ON_DROPDOWN);
    assert!(test.center("japanese").y < test.center("korean").y);
    test.click_on("japanese");
    assert_eq!(selected(&test), 1);
    assert_eq!(face(&test), "lang.ja");
}

#[derive(Clone, Debug, Reflect)]
struct SettingRow {
    options: Vec<String>,
    selected: u32,
}
#[derive(Clone, Debug, Reflect, Resource, ViewModel)]
struct SettingsViewModel {
    rows: Vec<SettingRow>,
}

const SETTINGS: &str = r#"{"schema_version": 5, "screen": "settings", "input_mode": "menu", "entities": [
    {"name": "rows", "components": {
      "Node": {"position_type": "Absolute", "left": "0px", "top": "0px", "width": "400px", "flex_direction": "Column"},
      "UiList": {"from": "SettingsViewModel.rows", "template": "game://ui/setting_row.ui.json"}}}]}"#;
const SETTING_ROW: &str = r#"{"schema_version": 5, "screen": "setting_row", "entities": [
    {"name": "setting", "components": {"Node": {"width": "400px", "height": "40px"}}},
    {"name": "choice", "components": {
      "Node": {"width": "400px", "height": "40px"}, "Panel": {}, "Button": {"style": "button"}, "Dropdown": {},
      "UiAction": {"name": "settings.pick"},
      "UiBind": {"bindings": [{"to": "Dropdown.selected", "from": "item.selected"}]},
      "ChildOf": {"parent": "setting"}}},
    {"name": "face", "components": {
      "Node": {}, "Text": {"key": "{name}", "style": "body"}, "ChildOf": {"parent": "choice"}}},
    {"name": "popup", "components": {
      "Node": {"position_type": "Absolute", "left": "0px", "top": "100%", "width": "100%", "flex_direction": "Column"},
      "Panel": {"style": "panel"}, "Popup": {}, "GlobalZIndex": {"value": 1}, "ChildOf": {"parent": "choice"}}},
    {"name": "options", "components": {
      "Node": {"flex_direction": "Column"},
      "UiList": {"from": "item.options", "template": "game://ui/setting_option.ui.json"},
      "ChildOf": {"parent": "popup"}}}]}"#;
const SETTING_OPTION: &str = r#"{"schema_version": 5, "screen": "setting_option", "entities": [
    {"name": "option", "components": {"Node": {"height": "30px"}, "Button": {"style": "row"}}},
    {"name": "option_text", "components": {
      "Node": {}, "Text": {"key": "{name}", "style": "body"},
      "UiBind": {"bindings": [{"to": "Text.args.name", "from": "item"}]},
      "ChildOf": {"parent": "option"}}}]}"#;

const ROW_FILE: &str = "game://ui/setting_row.ui.json";
const OPTION_FILE: &str = "game://ui/setting_option.ui.json";

fn options(names: &[&str]) -> Vec<String> {
    names.iter().map(|&name| name.into()).collect()
}

fn make_settings() -> TestUi {
    let rows = vec![
        SettingRow {
            options: options(&["off", "low", "high"]),
            selected: 0,
        },
        SettingRow {
            options: options(&["en", "ko"]),
            selected: 1,
        },
    ];
    let files = [(ROW_FILE, SETTING_ROW), (OPTION_FILE, SETTING_OPTION)];
    let mut test = TestUi::with_files(&files).with_game(SettingsViewModel { rows });
    test.allow_actions(&["settings.pick"]);
    test
}
fn open_settings() -> TestUi {
    let mut test = make_settings();
    test.load(SETTINGS);
    test.update();
    test
}
fn in_row(test: &TestUi, row: usize, name: &str) -> EntityId {
    let world = test.ui.world();
    let row = &test.of::<UiListRuntime>("rows").rows[row];
    let row = world.entities().resolve(&row.entity).unwrap();
    let is_in_row = |entity| {
        std::iter::successors(Some(entity), |at| world.parent_of(*at)).any(|parent| parent == row)
    };
    let named = world.query::<(EntityId, &Name)>();
    let mut found = named
        .iter()
        .filter(|(entity, it)| it.name == name && is_in_row(*entity));
    found.next().unwrap().0
}
fn option_count(test: &TestUi, row: usize) -> usize {
    let options: &UiListRuntime = test.get(in_row(test, row, "options"));
    options.rows.len()
}
fn face_of_row(test: &TestUi, row: usize) -> Json {
    let face: &Text = test.get(in_row(test, row, "face"));
    face.args.0["name"].clone()
}

#[test]
fn a_dropdown_in_a_list_row_lists_the_options_of_its_row() {
    let mut test = open_settings();
    assert_eq!([option_count(&test, 0), option_count(&test, 1)], [3, 2]);
    assert_eq!(face_of_row(&test, 1), "ko".into());

    test.click(at(200.0, 20.0));
    test.key(|it| it.pressed_direction = Some(UiDirection::Down));
    test.key(|it| it.pressed_direction = Some(UiDirection::Down));
    let chosen = test.key(|it| it.confirm_pressed = true);
    let expected = UiRequestedAction {
        action: id("settings.pick"),
        row: Some(UiRowPlace {
            list: Some(id("rows")),
            item: 0,
        }),
        ..chose(1)
    };
    assert_eq!(chosen.actions, [expected]);

    let rows = &mut test.game_mut::<SettingsViewModel>().rows;
    rows[0].selected = 1;
    rows[1].options.push("ja".into());
    test.update();
    assert_eq!(face_of_row(&test, 0), "low".into());
    assert_eq!(option_count(&test, 1), 3);
}

#[test]
fn options_are_counted_in_the_order_of_the_list_after_rows_came_and_went() {
    let mut test = open_settings();
    let mut set_options = |first: &[&str], second: &[&str]| {
        let rows = &mut test.game_mut::<SettingsViewModel>().rows;
        rows[0].options = options(first);
        rows[1].options = options(second);
        test.update();
    };
    set_options(&["off"], &["en"]);
    let names = ["off", "low", "medium", "high"];
    set_options(&names, &["en", "ko", "ja"]);
    for (option, name) in (0..).zip(names) {
        test.game_mut::<SettingsViewModel>().rows[0].selected = option;
        test.update();
        test.update();
        assert_eq!(face_of_row(&test, 0), name.into());
    }
}

#[test]
fn a_list_in_a_list_row_lists_an_array_of_its_item_and_has_no_list_in_its_rows() {
    let mut test = make_settings();
    for source in ["item", "SettingsViewModel.rows"] {
        let row = replaced(SETTING_ROW, "item.options", source);
        test.files.0.set(ROW_FILE, row);
        test.load_error(SETTINGS);
    }
    test.files.0.set(ROW_FILE, SETTING_ROW);
    test.files.0.set(OPTION_FILE, SETTING_ROW);
    test.load_error(SETTINGS);
    test.files.0.set(OPTION_FILE, SETTING_OPTION);
    test.load(SETTINGS);
}

//! Opening, closing and reloading screens.

use plana_core::json::Json;
use plana_core::math::Vec2;
use plana_core::reflect::Reflect;
use plana_core::uuid::Uuid;
use plana_ui::UiPurpose;
use plana_ui::components::{NodeRuntime, Panel};
use plana_world::Resource;

use crate::support::{TestUi, asked, id, json, replaced};

const PAUSE_PATH: &str = "game://ui/pause_menu.ui.json";
const PAUSE_MENU: &str = r#"{"SchemaVersion": 5, "Screen": "pause_menu", "Entities": [
    {"Name": "root", "Components": {
      "Node": {"Width": "100%", "Height": "100%", "FlexDirection": "Column"}}},
    {"Name": "title", "Components": {
      "Node": {"Height": "120px"}, "Panel": {"Style": "panel"}, "ChildOf": {"Parent": "root"}}},
    {"Name": "body", "Components": {
      "Node": {"FlexGrowFactor": 1.0}, "Panel": {"Style": "button"}, "Visibility": {"Value": "Visible"},
      "ChildOf": {"Parent": "root"}}}]}"#;

fn entity_count(test: &TestUi) -> usize {
    test.ui.world().entities().count()
}
fn open_screens(test: &TestUi) -> Vec<&str> {
    test.ui.open_screens().collect()
}

#[test]
fn a_screen_file_loads_its_entities() {
    let mut test = TestUi::new();
    test.load_as(PAUSE_PATH, PAUSE_MENU);
    assert_eq!(open_screens(&test), [PAUSE_PATH]);
    assert_eq!(entity_count(&test), 3);
    let title = test.entity("title");
    let of_name = Uuid::from_name("game://ui/pause_menu.ui.json#title");
    assert_eq!(test.ui.world().entities().uuid(title), Some(of_name));
    test.update();
    assert_eq!(test.placed(title).size_pixels, Vec2::new(1920.0, 120.0));
    assert_eq!(test.commands().len(), 2);
}

#[test]
fn a_wrong_screen_file_is_refused_and_the_open_screen_stays() {
    let one = |components: &str| format!(r#"[{{"Name": "a", "Components": {{{components}}}}}]"#);
    let twins = r#"[{"Name": "twin", "Components": {"Node": {}}}, {"Name": "twin", "Components": {"Node": {}}}]"#;
    let same_uuid =
        r#"{"Uuid": "6f6b0c64-0000-4000-8000-0000000000aa", "Components": {"Node": {}}}"#;
    let mut wrong: Vec<_> = [
        one(r#""Node": {}, "Mesh": {}"#),
        one(r#""Node": {"Colour": 1}"#),
        one(r#""Panel": {"Style": "panel"}"#),
        one(r#""Node": {}, "BackgroundColor": {}"#),
        one(r#""Node": {}, "Panel": {"Style": "x"}"#),
        one(r#""Node": {}, "Text": {"Key": "a"}"#),
        one(r#""Node": {}, "Button": {"Style": "button"}, "Panel": {"Style": "panel"}"#),
        one(r#""Node": {}, "ChildOf": {"Parent": "missing"}"#),
        one(r#""Node": {}, "ChildOf": {"Parent": "a"}"#),
        r#"[{"Components": {"Node": {}}}]"#.to_owned(),
        twins.to_owned(),
        format!("[{same_uuid}, {same_uuid}]"),
    ]
    .iter()
    .map(|entities| format!(r#"{{"SchemaVersion": 5, "Screen": "a", "Entities": {entities}}}"#))
    .collect();
    wrong.extend(
        [
            "[1, 2]",
            r#"{"SchemaVersion": 5, "Entities": []}"#,
            r#"{"SchemaVersion": 5, "Screen": "a", "SceneName": "a", "Entities": []}"#,
            r#"{"SchemaVersion": 4, "Screen": "a", "Entities": []}"#,
        ]
        .map(str::to_owned),
    );

    let mut test = TestUi::new();
    test.load_as(PAUSE_PATH, PAUSE_MENU);
    let title = test.entity("title");
    for screen in wrong {
        for path in ["game://ui/other.ui.json", PAUSE_PATH] {
            let loaded = test.ui.load_screen(path, &json(&screen), None);
            let error = loaded.expect_err(&screen);
            assert!(error.message.contains(path), "{error}");
        }
        assert_eq!(open_screens(&test), [PAUSE_PATH]);
        assert_eq!(entity_count(&test), 3);
        assert_eq!(test.entity("title"), title);
    }
}

#[test]
fn a_reloaded_screen_keeps_its_named_entities_and_takes_the_changes() {
    let mut test = TestUi::new();
    test.load_as(PAUSE_PATH, PAUSE_MENU);
    test.update();
    let title = test.entity("title");

    test.load_as(
        PAUSE_PATH,
        r#"{"SchemaVersion": 5, "Screen": "pause_menu", "Entities": [
        {"Name": "footer", "Components": {
          "Node": {"Height": "80px"}, "Panel": {"Style": "panel"}, "ChildOf": {"Parent": "root"}}},
        {"Name": "root", "Components": {
          "Node": {"Width": "100%", "Height": "100%", "FlexDirection": "Column"}}},
        {"Name": "title", "Components": {
          "Node": {"Height": "200px"}, "Panel": {"Style": "button_pressed"}, "ChildOf": {"Parent": "root"}}}]}"#,
    );
    test.update();
    assert_eq!(test.entity("title"), title);
    assert_eq!(test.ui.world().find_by_name("body"), None);
    assert_eq!(test.of::<Panel>("title").style, id("button_pressed"));
    assert_eq!(test.area(test.entity("footer"))[1], 0.0);
    assert_eq!(test.area(title), [0.0, 80.0, 1920.0, 200.0]);

    test.load_as(
        "game://ui/hud.ui.json",
        r#"{"SchemaVersion": 5, "Screen": "hud", "Entities": [{"Name": "root", "Components": {"Node": {}}}]}"#,
    );
    assert_eq!(entity_count(&test), 1);
    assert_eq!(open_screens(&test), ["game://ui/hud.ui.json"]);
}

#[test]
fn a_reload_can_turn_a_text_into_a_node_with_children() {
    let mut test = TestUi::new();
    let path = "game://ui/label.ui.json";
    test.load_as(
        path,
        r#"{"SchemaVersion": 5, "Screen": "label", "Entities": [
        {"Name": "label", "Components": {"Node": {}, "Text": {"Key": "menu.resume", "Style": "button"}}}]}"#,
    );
    test.update();
    let with_child = r#"{"SchemaVersion": 5, "Screen": "label", "Entities": [
        {"Name": "label", "Components": {"Node": {}}},
        {"Name": "icon", "Components": {
          "Node": {"Width": "20px", "Height": "10px"}, "ChildOf": {"Parent": "label"}}}]}"#;
    test.ui
        .reload_screen(path, &json(with_child), None)
        .unwrap();
    test.update();
    let icon: &NodeRuntime = test.of("icon");
    assert_eq!(icon.size_pixels, Vec2::new(20.0, 10.0));
}

#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
struct Purpose {
    items: Vec<String>,
}

#[test]
fn the_editor_and_a_game_each_read_only_their_own_screens() {
    let list_of = |template: &str| {
        json(&format!(
            r#"{{"SchemaVersion": 5, "Screen": "rows", "Entities": [{{"Name": "rows", "Components": {{
                "Node": {{}}, "UiList": {{"From": "Purpose.Items", "Template": "{template}"}}}}}}]}}"#
        ))
    };
    let row = r#"{"SchemaVersion": 5, "Screen": "row", "Entities": [{"Name": "row", "Components": {"Node": {}}}]}"#;
    let (game_row, editor_row) = ("game://ui/row.ui.json", "engine://editor/ui/row.ui.json");
    for (purpose, name, own, others) in [
        (UiPurpose::Runtime, "runtime", game_row, editor_row),
        (UiPurpose::Editor, "editor", editor_row, game_row),
    ] {
        let mut test = TestUi::with(&[(game_row, row), (editor_row, row)], |config| {
            config.purpose = purpose;
        })
        .with_game(Purpose { items: Vec::new() });
        assert_eq!(test.ui.purpose(), purpose);
        assert_eq!(test.ui.inspect().get("Purpose").as_str(), Some(name));
        let own_path = own.replace("row", "rows");
        let mut open =
            |path: &str, screen: &Json| test.ui.open_screen(path, screen, test.game.as_ref());
        open(&others.replace("row", "rows"), &json(PAUSE_MENU)).unwrap_err();
        open(&own_path, &list_of(others)).unwrap_err();
        open(&own_path, &list_of(own)).unwrap();
        assert_eq!(open_screens(&test), [own_path]);
    }
    let mut editor = TestUi::with(&[], |config| config.purpose = UiPurpose::Editor);
    let of_engine = "engine://ui/pause_menu.ui.json";
    let opened = editor.ui.open_screen(of_engine, &json(PAUSE_MENU), None);
    opened.unwrap_err();
}

#[test]
fn clearing_the_screens_leaves_nothing_to_draw() {
    let mut test = TestUi::new();
    test.ui.clear_screens();
    test.load_as(PAUSE_PATH, PAUSE_MENU);
    test.update();
    assert!(!test.commands().is_empty());
    test.ui.clear_screens();
    assert_eq!(open_screens(&test), [""; 0]);
    assert_eq!(entity_count(&test), 0);
    assert!(test.commands().is_empty());
}

const HUD_PATH: &str = "game://ui/hud.ui.json";
const MENU_PATH: &str = "game://ui/pause.ui.json";
const OPTIONS_PATH: &str = "game://ui/options.ui.json";

/// A screen with buttons of 400 x 100 pixels, whose names are those of their actions.
fn screen_with(header: &str, buttons: &[(&str, u32, u32)]) -> String {
    let mut entities =
        r#"{"Name": "root", "Components": {"Node": {"Width": "100%", "Height": "100%"}}}"#
            .to_owned();
    for (action, left, top) in buttons {
        entities += &format!(
            r#", {{"Name": "{action}", "Components": {{
                "ChildOf": {{"Parent": "root"}},
                "Node": {{"PositionType": "Absolute", "Left": "{left}px", "Top": "{top}px", "Width": "400px",
                         "Height": "100px"}},
                "Panel": {{}}, "Button": {{"Style": "button"}}, "UiAction": {{"Name": "{action}"}}}}}}"#
        );
    }
    format!(r#"{{"SchemaVersion": 5, "Screen": "a", {header} "Entities": [{entities}]}}"#)
}
fn hud() -> String {
    let hud = screen_with("", &[("hud.map", 100, 100)]);
    replaced(
        &hud,
        r#""Panel": {}"#,
        r#""Panel": {}, "ZIndex": {"Value": 10}"#,
    )
}
fn pause() -> String {
    let buttons = [("pause.resume", 100, 100), ("pause.options", 100, 300)];
    screen_with(
        r#""InputMode": "menu", "CancelAction": "pause.resume","#,
        &buttons,
    )
}
fn options() -> String {
    screen_with(r#""InputMode": "menu","#, &[("options.back", 700, 100)])
}

const ON_FIRST_BUTTON: Vec2 = Vec2::new(300.0, 150.0);

fn stack() -> TestUi {
    let mut test = TestUi::new();
    test.allow_actions(&["hud.map", "pause.resume", "pause.options", "options.back"]);
    test
}
fn open(test: &mut TestUi, path: &str, screen: &str) {
    test.ui.open_screen(path, &json(screen), None).unwrap();
    test.update();
}
fn close(test: &mut TestUi, path: &str) {
    test.ui.close_screen(path).unwrap();
    test.update();
}
fn press_down(test: &mut TestUi) -> Option<String> {
    test.key(|input| input.down_pressed = true);
    test.focused()
}

#[test]
fn a_menu_over_a_hud_is_drawn_on_top_and_takes_the_input() {
    let mut test = stack();
    open(&mut test, HUD_PATH, &hud());
    assert_eq!(test.click(ON_FIRST_BUTTON).actions, [asked("hud.map")]);
    let keys = test.key(|input| {
        input.down_pressed = true;
        input.confirm_pressed = true;
    });
    assert!(!keys.navigation_used && !keys.all_input_used);
    assert_eq!(keys.actions, []);
    assert_eq!(test.focused(), None);

    open(&mut test, MENU_PATH, &pause());
    assert_eq!(open_screens(&test), [HUD_PATH, MENU_PATH]);
    assert_eq!(test.focused(), None);
    let order = |name| test.of::<NodeRuntime>(name).stack_index;
    assert!(order("pause.resume") > order("hud.map"));
    assert_eq!(test.click(ON_FIRST_BUTTON).actions, [asked("pause.resume")]);
    assert_eq!(test.focused(), None);
    assert_eq!(press_down(&mut test).as_deref(), Some("pause.resume"));
    let keys = test.key(|input| input.down_pressed = true);
    assert!(keys.navigation_used && keys.all_input_used);
    assert_eq!(test.focused().as_deref(), Some("pause.options"));
    let cancelled = test.key(|input| input.cancel_pressed = true);
    assert_eq!(cancelled.actions, [asked("pause.resume")]);

    // Opening it once more changes nothing.
    open(&mut test, MENU_PATH, &pause());
    assert_eq!(open_screens(&test), [HUD_PATH, MENU_PATH]);
    assert_eq!(test.focused().as_deref(), Some("pause.options"));

    close(&mut test, MENU_PATH);
    assert_eq!(open_screens(&test), [HUD_PATH]);
    assert_eq!(test.ui.world().find_by_name("pause.resume"), None);
    assert_eq!(test.focused(), None);
    assert_eq!(test.click(ON_FIRST_BUTTON).actions, [asked("hud.map")]);
    test.ui.close_screen(MENU_PATH).unwrap_err();
}

#[test]
fn closing_a_menu_gives_the_focus_back_to_the_menu_under_it() {
    let mut test = stack();
    open(&mut test, MENU_PATH, &pause());
    press_down(&mut test);
    assert_eq!(press_down(&mut test).as_deref(), Some("pause.options"));
    let focused = test.focused_entity();

    open(&mut test, OPTIONS_PATH, &options());
    assert_eq!(test.focused(), None);
    assert_eq!(press_down(&mut test).as_deref(), Some("options.back"));
    assert_eq!(test.key(|input| input.cancel_pressed = true).actions, []);

    let reloaded = test.ui.reload_screen(MENU_PATH, &json(&pause()), None);
    reloaded.unwrap();
    assert_eq!(open_screens(&test), [MENU_PATH, OPTIONS_PATH]);
    close(&mut test, OPTIONS_PATH);
    assert_eq!(test.focused_entity(), focused);
}

#[test]
fn the_input_mode_and_the_cancel_action_of_a_screen_are_checked() {
    let mut test = stack();
    let mut open = |path: &str, header: &str| {
        let screen = json(&screen_with(header, &[]));
        test.ui.open_screen(path, &screen, None)
    };
    let path = "game://ui/b.ui.json";
    open("game://ui/a.ui.json", r#""InputMode": "game","#).unwrap();
    for wrong in [
        r#""InputMode": "hud","#,
        r#""CancelAction": "pause.resume","#,
        r#""InputMode": "menu", "CancelAction": "pause.quit","#,
    ] {
        open(path, wrong).expect_err(wrong);
    }
    let right = r#""InputMode": "menu", "CancelAction": "pause.resume","#;
    open(path, right).unwrap();
    let not_open = test
        .ui
        .reload_screen("game://ui/c.ui.json", &json(&hud()), None);
    not_open.unwrap_err();
    assert_eq!(open_screens(&test), ["game://ui/a.ui.json", path]);
}

#[test]
fn inspect_lists_the_open_screens_and_the_focused_button() {
    let mut test = stack();
    assert_eq!(test.ui.inspect().get("Screens"), &json("[]"));
    open(&mut test, HUD_PATH, &hud());
    open(&mut test, MENU_PATH, &pause());
    assert_eq!(test.ui.inspect().get("Focus"), &Json::Null);
    press_down(&mut test);
    let state = test.ui.inspect();
    let expected = format!(
        r#"[{{"Path": "{HUD_PATH}", "InputMode": "game", "CancelAction": ""}},
            {{"Path": "{MENU_PATH}", "InputMode": "menu", "CancelAction": "pause.resume"}}]"#
    );
    assert_eq!(state.get("Screens"), &json(&expected));
    assert_eq!(
        state.get("Focus").get("Name").as_str(),
        Some("pause.resume")
    );
}

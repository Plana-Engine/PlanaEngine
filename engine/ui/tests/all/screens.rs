//! Opening, closing and reloading screens.

use plana_core::json::Json;
use plana_core::math::Vec2;
use plana_core::reflect::Reflect;
use plana_core::uuid::Uuid;
use plana_ui::UiPurpose;
use plana_ui::components::{NodeRuntime, Panel};
use plana_ui::resources::UiDirection;
use plana_world::world::World;
use plana_world::world::params::Res;
use plana_world::{Resource, ViewModel};

use crate::support::{TestUi, asked, id, json, replaced};

const PAUSE_PATH: &str = "game://ui/pause_menu.ui.json";
const PAUSE_MENU: &str = r#"{"schema_version": 5, "screen": "pause_menu", "entities": [
    {"name": "root", "components": {
      "Node": {"width": "100%", "height": "100%", "flex_direction": "Column"}}},
    {"name": "title", "components": {
      "Node": {"height": "120px"}, "Panel": {"style": "panel"}, "ChildOf": {"parent": "root"}}},
    {"name": "body", "components": {
      "Node": {"flex_grow_factor": 1.0}, "Panel": {"style": "button"}, "Visibility": {"value": "Visible"},
      "ChildOf": {"parent": "root"}}}]}"#;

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
    let one = |components: &str| format!(r#"[{{"name": "a", "components": {{{components}}}}}]"#);
    let twins = r#"[{"name": "twin", "components": {"Node": {}}}, {"name": "twin", "components": {"Node": {}}}]"#;
    let same_uuid =
        r#"{"uuid": "6f6b0c64-0000-4000-8000-0000000000aa", "components": {"Node": {}}}"#;
    let mut wrong: Vec<_> = [
        one(r#""Node": {}, "Mesh": {}"#),
        one(r#""Node": {"colour": 1}"#),
        one(r#""Panel": {"style": "panel"}"#),
        one(r#""Node": {}, "background_color": {}"#),
        one(r#""Node": {}, "Panel": {"style": "x"}"#),
        one(r#""Node": {}, "Text": {"key": "a"}"#),
        one(r#""Node": {}, "Button": {"style": "button"}, "Panel": {"style": "panel"}"#),
        one(r#""Node": {}, "ChildOf": {"parent": "missing"}"#),
        one(r#""Node": {}, "ChildOf": {"parent": "a"}"#),
        r#"[{"components": {"Node": {}}}]"#.to_owned(),
        twins.to_owned(),
        format!("[{same_uuid}, {same_uuid}]"),
    ]
    .iter()
    .map(|entities| format!(r#"{{"schema_version": 5, "screen": "a", "entities": {entities}}}"#))
    .collect();
    wrong.extend(
        [
            "[1, 2]",
            r#"{"schema_version": 5, "entities": []}"#,
            r#"{"schema_version": 5, "screen": "a", "scene_name": "a", "entities": []}"#,
            r#"{"schema_version": 4, "screen": "a", "entities": []}"#,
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
        r#"{"schema_version": 5, "screen": "pause_menu", "entities": [
        {"name": "footer", "components": {
          "Node": {"height": "80px"}, "Panel": {"style": "panel"}, "ChildOf": {"parent": "root"}}},
        {"name": "root", "components": {
          "Node": {"width": "100%", "height": "100%", "flex_direction": "Column"}}},
        {"name": "title", "components": {
          "Node": {"height": "200px"}, "Panel": {"style": "button_pressed"}, "ChildOf": {"parent": "root"}}}]}"#,
    );
    test.update();
    assert_eq!(test.entity("title"), title);
    assert_eq!(test.ui.world().find_by_name("body"), None);
    assert_eq!(test.of::<Panel>("title").style, id("button_pressed"));
    assert_eq!(test.area(test.entity("footer"))[1], 0.0);
    assert_eq!(test.area(title), [0.0, 80.0, 1920.0, 200.0]);

    test.load_as(
        "game://ui/hud.ui.json",
        r#"{"schema_version": 5, "screen": "hud", "entities": [{"name": "root", "components": {"Node": {}}}]}"#,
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
        r#"{"schema_version": 5, "screen": "label", "entities": [
        {"name": "label", "components": {"Node": {}, "Text": {"key": "menu.resume", "style": "button"}}}]}"#,
    );
    test.update();
    let with_child = r#"{"schema_version": 5, "screen": "label", "entities": [
        {"name": "label", "components": {"Node": {}}},
        {"name": "icon", "components": {
          "Node": {"width": "20px", "height": "10px"}, "ChildOf": {"parent": "label"}}}]}"#;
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
#[derive(Clone, Debug, Reflect, ViewModel)]
struct PurposeViewModel {
    items: Vec<String>,
}
fn purpose_view_model(purpose: Res<Purpose>) -> PurposeViewModel {
    PurposeViewModel {
        items: purpose.items.clone(),
    }
}

#[test]
fn the_editor_and_a_game_each_read_only_their_own_screens() {
    let list_of = |source: &str, template: &str| {
        json(&format!(
            r#"{{"schema_version": 5, "screen": "rows", "entities": [{{"name": "rows", "components": {{
                "Node": {{}}, "UiList": {{"from": "{source}.items", "template": "{template}"}}}}}}]}}"#
        ))
    };
    let row = r#"{"schema_version": 5, "screen": "row", "entities": [{"name": "row", "components": {"Node": {}}}]}"#;
    let (game_row, editor_row) = ("game://ui/row.ui.json", "engine://editor/ui/row.ui.json");
    for (purpose, name, [source, other_source], own, others) in [
        (
            UiPurpose::Runtime,
            "runtime",
            ["PurposeViewModel", "Purpose"],
            game_row,
            editor_row,
        ),
        (
            UiPurpose::Editor,
            "editor",
            ["Purpose", "PurposeViewModel"],
            editor_row,
            game_row,
        ),
    ] {
        let mut test = TestUi::with(&[(game_row, row), (editor_row, row)], |config| {
            config.purpose = purpose;
        });
        let mut game = World::new(0);
        game.register_game_resource::<Purpose>();
        game.register_view_model(purpose_view_model);
        test.game = Some(game);
        assert_eq!(test.ui.purpose(), purpose);
        assert_eq!(test.ui.inspect()["purpose"].as_str(), Some(name));
        let own_path = own.replace("row", "rows");
        let mut open =
            |path: &str, screen: &Json| test.ui.open_screen(path, screen, test.game.as_ref());
        open(&others.replace("row", "rows"), &json(PAUSE_MENU)).unwrap_err();
        open(&own_path, &list_of(source, others)).unwrap_err();
        open(&own_path, &list_of(other_source, own)).unwrap_err();
        open(&own_path, &list_of(source, own)).unwrap();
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
    assert_ne!(test.commands(), []);
    test.ui.clear_screens();
    assert_eq!(open_screens(&test), [""; 0]);
    assert_eq!(entity_count(&test), 0);
    assert_eq!(test.commands(), []);
}

const HUD_PATH: &str = "game://ui/hud.ui.json";
const MENU_PATH: &str = "game://ui/pause.ui.json";
const OPTIONS_PATH: &str = "game://ui/options.ui.json";

/// A screen with buttons of 400 x 100 pixels, whose names are those of their actions.
fn screen_with(header: &str, buttons: &[(&str, u32, u32)]) -> String {
    let mut entities =
        r#"{"name": "root", "components": {"Node": {"width": "100%", "height": "100%"}}}"#
            .to_owned();
    for (action, left, top) in buttons {
        entities += &format!(
            r#", {{"name": "{action}", "components": {{
                "ChildOf": {{"parent": "root"}},
                "Node": {{"position_type": "Absolute", "left": "{left}px", "top": "{top}px", "width": "400px",
                         "height": "100px"}},
                "Panel": {{}}, "Button": {{"style": "button"}}, "UiAction": {{"name": "{action}"}}}}}}"#
        );
    }
    format!(r#"{{"schema_version": 5, "screen": "a", {header} "entities": [{entities}]}}"#)
}
fn hud() -> String {
    let hud = screen_with("", &[("hud.map", 100, 100)]);
    replaced(
        &hud,
        r#""Panel": {}"#,
        r#""Panel": {}, "ZIndex": {"value": 10}"#,
    )
}
fn pause() -> String {
    let buttons = [("pause.resume", 100, 100), ("pause.options", 100, 300)];
    screen_with(
        r#""input_mode": "menu", "cancel_action": "pause.resume","#,
        &buttons,
    )
}
fn options() -> String {
    screen_with(r#""input_mode": "menu","#, &[("options.back", 700, 100)])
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
    test.key(|input| input.pressed_direction = Some(UiDirection::Down));
    test.focused()
}

#[test]
fn a_menu_over_a_hud_is_drawn_on_top_and_takes_the_input() {
    let mut test = stack();
    open(&mut test, HUD_PATH, &hud());
    assert_eq!(test.click(ON_FIRST_BUTTON).actions, [asked("hud.map")]);
    let keys = test.key(|input| {
        input.pressed_direction = Some(UiDirection::Down);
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
    let keys = test.key(|input| input.pressed_direction = Some(UiDirection::Down));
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
    open("game://ui/a.ui.json", r#""input_mode": "game","#).unwrap();
    for wrong in [
        r#""input_mode": "hud","#,
        r#""cancel_action": "pause.resume","#,
        r#""input_mode": "menu", "cancel_action": "pause.quit","#,
    ] {
        open(path, wrong).expect_err(wrong);
    }
    let right = r#""input_mode": "menu", "cancel_action": "pause.resume","#;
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
    assert_eq!(&test.ui.inspect()["screens"], &json("[]"));
    open(&mut test, HUD_PATH, &hud());
    open(&mut test, MENU_PATH, &pause());
    assert_eq!(&test.ui.inspect()["focus"], &Json::Null);
    press_down(&mut test);
    let state = test.ui.inspect();
    let expected = format!(
        r#"[{{"path": "{HUD_PATH}", "input_mode": "game", "cancel_action": null}},
            {{"path": "{MENU_PATH}", "input_mode": "menu", "cancel_action": "pause.resume"}}]"#
    );
    assert_eq!(state["screens"], json(&expected));
    assert_eq!(state["focus"]["name"].as_str(), Some("pause.resume"));
}

#[test]
fn the_check_refuses_what_does_not_open() {
    let wrong = r#"{"schema_version": 5, "screen": "a", "entities": [
        {"name": "a", "components": {"Node": {"widht": "100px"}}}]}"#;
    let mut test = TestUi::new();
    test.load_error(wrong);
    let checked = test
        .ui
        .check_screen("game://ui/wrong.ui.json", &json(wrong), None);
    assert!(
        checked.is_err(),
        "the check passes a screen that cannot open"
    );
}

const TOAST: &str = r#"{"schema_version": 5, "screen": "toast", "input_mode": "game", "entities": [
    {"name": "toast", "components": {"Node": {"width": "200px", "height": "50px"}}}]}"#;

fn menu_with_two_buttons() -> String {
    r#"{"schema_version": 5, "screen": "pause", "input_mode": "menu", "entities": [
        {"name": "first", "components": {
          "Node": {"position_type": "Absolute", "left": "100px", "top": "100px", "width": "400px", "height": "100px"},
          "Button": {"style": "button"}}},
        {"name": "second", "components": {
          "Node": {"position_type": "Absolute", "left": "100px", "top": "300px", "width": "400px", "height": "100px"},
          "Button": {"style": "button"}}}]}"#
        .to_owned()
}

#[test]
fn a_screen_that_takes_no_input_leaves_the_focus_to_the_menu_under_it() {
    let mut test = TestUi::new();
    test.load(&menu_with_two_buttons());
    test.update();
    for _ in 0..2 {
        test.key(|input| input.pressed_direction = Some(UiDirection::Down));
    }
    assert_eq!(test.focused().as_deref(), Some("second"));
    test.ui
        .open_screen("game://ui/toast.ui.json", &json(TOAST), None)
        .unwrap();
    test.update();
    assert_eq!(test.focused().as_deref(), Some("second"));
}

//! The screens of a game: who gets the input, what opens and closes them, and their files while they change.

use plana_core::asset_path::UiScreenPath;
use plana_core::files::Files;
use plana_core::input::{InputFrame, KeyCode, TextEdit};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Vec2, Vec4};
use plana_core::string_id::StringId;
use plana_core::uuid::Uuid;
use plana_gameplay::game::{Game, GameSystems, GameTypes};
use plana_gameplay::player::PlayerInputs;
use plana_gameplay::ui::{Actions, CloseScreenRequest, OpenScreenRequest, UiActions};
use plana_runtime::config::RuntimeConfig;
use plana_runtime::runtime::Runtime;
use plana_ui::components::{Panel, TextInput};
use plana_ui::resources::UiLocale;
use plana_ui::style::UiStyles;
use plana_ui::values::UiTextArgs;
use plana_world::system::SystemStage::Gameplay;
use plana_world::world::params::{ResMut, Sender};
use plana_world::{Reflect, Resource};

use crate::arena::{Disk, Play};

const MENU: &str = "game://ui/menu.ui.json";
const STYLES: &str = "engine://ui/default_styles.json";

const MENU_FILE: &str = r#"{
  "schema_version": 5, "screen": "menu", "input_mode": "menu", "cancel_action": "menu.resume",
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
      "Panel": {}, "Button": {"style": "button", "disabled": true}, "UiAction": {"name": "menu.quit"}}}
  ]
}"#;
const ON_RESUME: Vec2 = Vec2::new(300.0, 150.0);
const ON_QUIT: Vec2 = Vec2::new(300.0, 350.0);
const ON_NOTHING: Vec2 = Vec2::new(1500.0, 900.0);

/// Test game resource: what the player pressed in the menu
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
struct MenuLog {
    resumed: u32,
    quit: u32,
}

#[derive(Clone, Debug, UiActions)]
enum MenuAction {
    Resume,
    Quit,
}

fn hear_menu(
    actions: Actions<MenuAction>,
    mut log: ResMut<MenuLog>,
    mut closes: Sender<CloseScreenRequest>,
) {
    for action in actions.iter() {
        match action {
            MenuAction::Quit => log.quit += 1,
            MenuAction::Resume => {
                log.resumed += 1;
                closes.send(CloseScreenRequest {
                    path: UiScreenPath::from_text(MENU),
                });
            }
        }
    }
}

struct MenuGame;
impl Game for MenuGame {
    fn name(&self) -> &'static str {
        "menu_game"
    }
    fn register_types(&self, types: &mut GameTypes) {
        types.resource::<MenuLog>();
        types.ui_actions::<MenuAction>();
    }
    fn add_systems(&self, systems: &mut GameSystems) {
        systems.add(Gameplay, hear_menu);
    }
}

impl Disk {
    /// With the styles of the engine and a menu.
    pub fn with_menu() -> Self {
        let disk = Self::new();
        let styles = concat!(
            env!("CARGO_MANIFEST_DIR"),
            "/../content/ui/default_styles.json"
        );
        let styles = std::fs::read_to_string(styles).unwrap();
        disk.write("engine/ui/default_styles.json", styles);
        disk.write("game/ui/menu.ui.json", MENU_FILE);
        disk
    }
    pub fn write(&self, path: &str, bytes: impl AsRef<[u8]>) {
        let path = self.folder.path().join(path);
        std::fs::create_dir_all(path.parent().unwrap()).unwrap();
        std::fs::write(path, bytes).unwrap();
    }
}

fn start(disk: &Disk, change: impl FnOnce(&mut RuntimeConfig)) -> Runtime {
    let mut config = disk.config();
    // The size that screens are made for, so that a pixel of the file is one of the window.
    config.platform.window.width = 1920;
    config.platform.window.height = 1080;
    change(&mut config);
    Runtime::new(config, Some(Box::new(MenuGame))).expect("the menu game starts")
}

fn send_screen(engine: &mut Runtime, request: &str, path: &str) {
    engine
        .send_recorded_request(request, &json_object! { "path": path })
        .unwrap();
    engine.step_frame().unwrap();
}
fn open_menu(engine: &mut Runtime) {
    send_screen(engine, OpenScreenRequest::NAME, MENU);
    assert_eq!(engine.open_screens(), [MENU]);
}
/// Lets the key go within the frame, and then gives the game the ticks to act.
fn tap(engine: &mut Runtime, key: KeyCode, pointer: Vec2) {
    let mut frame = InputFrame {
        pointer_position: Some(pointer),
        ..InputFrame::default()
    };
    frame.keys.record(key, true);
    frame.keys.record(key, false);
    engine.platform().inject_input(frame);
    engine.step_frames(3).unwrap();
}
fn log(engine: &Runtime) -> &MenuLog {
    engine.world.resource().unwrap()
}

#[test]
fn a_menu_takes_the_input_and_the_game_hears_what_was_pressed() {
    let disk = Disk::with_menu();
    let mut engine = start(&disk, |_| {});
    open_menu(&mut engine);
    tap(&mut engine, KeyCode::Down, ON_NOTHING);
    tap(&mut engine, KeyCode::Down, ON_NOTHING);
    tap(&mut engine, KeyCode::Enter, ON_NOTHING);
    assert_eq!((log(&engine).quit, log(&engine).resumed), (1, 0));
    tap(&mut engine, KeyCode::MouseLeft, ON_NOTHING);
    assert_eq!((log(&engine).quit, log(&engine).resumed), (1, 0));
    assert_eq!(engine.open_screens(), [MENU]);

    tap(&mut engine, KeyCode::MouseLeft, ON_RESUME);
    assert_eq!(log(&engine).resumed, 1);
    assert_eq!(engine.open_screens(), [""; 0]);
    open_menu(&mut engine);
    tap(&mut engine, KeyCode::Escape, ON_NOTHING);
    assert_eq!(log(&engine).resumed, 2);
    assert_eq!(engine.open_screens(), [""; 0]);
}

#[test]
fn a_press_that_the_ui_used_is_not_the_games_while_held_or_let_go_either() {
    let disk = Disk::with_menu();
    let over_the_game = MENU_FILE
        .replace(r#""input_mode": "menu", "#, "")
        .replace(r#""cancel_action": "menu.resume","#, "");
    disk.write("game/ui/hud.ui.json", &over_the_game);
    let mut engine = start(&disk, |_| {});
    let fire = json_object! { "actions": json_object! {
        "fire": Json::from(vec![Json::from("MouseLeft")]),
    } };
    let contexts = json_object! { "contexts": json_object! { "Default": fire } };
    engine.patch_tuning("input_bindings", &contexts).unwrap();
    engine.load_ui_screen("game://ui/hud.ui.json").unwrap();
    engine.step_frame().unwrap();

    let mut fires = |pointer, down| {
        let mut frame = InputFrame {
            pointer_position: Some(pointer),
            ..InputFrame::default()
        };
        frame.keys.down.set(KeyCode::MouseLeft, down);
        engine.platform().inject_input(frame);
        engine.step_frame().unwrap();
        let seen = &engine.world.resource::<PlayerInputs>().unwrap().slots[0];
        let fire = StringId::new("fire");
        (seen.is_action_down(fire), seen.was_action_released(fire))
    };
    assert_eq!(fires(ON_QUIT, true), (false, false));
    assert_eq!(fires(ON_NOTHING, true), (false, false));
    assert_eq!(fires(ON_NOTHING, false), (false, false));
    assert_eq!(fires(ON_NOTHING, true), (true, false));
    assert_eq!(fires(ON_NOTHING, false), (false, true));
}

#[test]
fn screens_open_once_and_a_missing_one_changes_nothing() {
    let disk = Disk::with_menu();
    let mut engine = start(&disk, |_| {});
    open_menu(&mut engine);
    open_menu(&mut engine);
    send_screen(
        &mut engine,
        OpenScreenRequest::NAME,
        "game://ui/missing.ui.json",
    );
    assert_eq!(engine.open_screens(), [MENU]);
    for _ in 0..2 {
        send_screen(&mut engine, CloseScreenRequest::NAME, MENU);
        assert_eq!(engine.open_screens(), [""; 0]);
    }
}

#[test]
fn a_replay_presses_the_recorded_buttons_and_starts_with_the_screens_open_then() {
    let disk = Disk::with_menu();
    let mut engine = start(&disk, |_| {});
    engine.load_ui_screen(MENU).unwrap();
    engine.step_frame().unwrap();
    tap(&mut engine, KeyCode::MouseLeft, ON_QUIT);
    tap(&mut engine, KeyCode::MouseLeft, ON_RESUME);
    assert_eq!(engine.open_screens(), [""; 0]);
    let recording = engine.build_replay().unwrap();

    engine.start_replay(&recording, None).unwrap();
    assert_eq!(engine.open_screens(), [MENU]);
    // Not part of the replay.
    tap(&mut engine, KeyCode::MouseLeft, ON_QUIT);
    for _ in 0..100 {
        if engine.is_replaying() {
            engine.step_frame().unwrap();
        }
    }
    let result = engine.inspect_replay();
    assert_eq!(result["result"]["matches"].as_bool(), Some(true));
    assert_eq!((log(&engine).quit, log(&engine).resumed), (1, 1));
    assert_eq!(engine.open_screens(), [""; 0]);
}

#[test]
fn a_rewind_shows_the_screens_of_that_time() {
    let mut play = Play::on(Disk::with_menu(), |_| {});
    play.walk(0, 150);
    let menu = json_object! { "path": MENU };
    // The arena has no such actions, so its own screen.
    let plain = r#"{"schema_version": 5, "screen": "menu", "entities": [{"name": "a", "components": {"Node": {}}}]}"#;
    play.files().write(MENU, plain).unwrap();
    play.send_recorded_request(OpenScreenRequest::NAME, &menu)
        .unwrap();
    play.walk(150, 150);
    assert_eq!(play.open_screens(), [MENU]);
    play.rewind(1.0);
    assert_eq!(play.open_screens(), [""; 0]);
    play.rewind(4.5);
    assert_eq!(play.open_screens(), [MENU]);
}

#[test]
fn a_changed_screen_is_shown_at_once_and_a_broken_change_is_not() {
    let screen = |style: &str| {
        let panel = format!(r#""Node": {{}}, "Panel": {{"style": "{style}"}}"#);
        let title = format!(r#"{{"name": "title", "components": {{{panel}}}}}"#);
        format!(r#"{{"schema_version": 5, "screen": "menu", "entities": [{title}]}}"#)
    };
    let disk = Disk::with_menu();
    disk.write("game/ui/menu.ui.json", screen("panel"));
    let mut engine = start(&disk, |config| {
        config.hot_reload = true;
        config.ui.screen = Some(MENU.to_owned());
    });
    assert_eq!(engine.open_screens(), [MENU]);
    engine
        .load_ui_screen("game://ui/missing.ui.json")
        .expect_err("must be refused");
    let uuid = Uuid::from_name(&format!("{MENU}#title"));
    let title = engine.ui().world().entities().find_by_uuid(uuid).unwrap();
    let style = |engine: &Runtime| engine.ui().world().expect::<Panel>(title).style;

    disk.write("game/ui/menu.ui.json", screen("button_pressed"));
    engine.step_frame().unwrap();
    assert_eq!(style(&engine), StringId::new("button_pressed"));

    let broken = screen("panel").replace("Node", "Mesh");
    disk.write("game/ui/menu.ui.json", &broken);
    engine.step_frame().unwrap();
    assert_eq!(style(&engine), StringId::new("button_pressed"));
    assert!(engine.file_problems()[MENU].contains("Mesh"));
}

#[test]
fn changed_styles_and_texts_are_shown_at_once_and_broken_styles_are_not() {
    let disk = Disk::with_menu();
    let palette = |color: &str, panels: &str| {
        let styles: Vec<_> = panels
            .split(' ')
            .map(|panel| format!(r#""{panel}": {{"background_color": "it"}}"#))
            .collect();
        let styles = styles.join(", ");
        format!(r#"{{"palette": {{"it": [{color}, 1]}}, "panel_styles": {{{styles}}}}}"#)
    };
    disk.write("engine/ui/default_styles.json", palette("1, 1, 1", "a b"));
    let screen = r#"{"schema_version": 5, "screen": "menu", "entities": [
        {"name": "a", "components": {"Node": {}, "Panel": {"style": "a"}}},
        {"name": "b", "components": {"Node": {}, "Panel": {"style": "b"}}}]}"#;
    disk.write("game/ui/menu.ui.json", screen);
    disk.write("game/localization/ko.json", r#"{"play": "시작"}"#);
    let mut engine = start(&disk, |config| {
        config.hot_reload = true;
        config.ui.screen = Some(MENU.to_owned());
    });
    let color = |engine: &Runtime| {
        let styles = engine.ui().world().resource::<UiStyles>().unwrap();
        styles.panels[&StringId::new("a")].background.unwrap().color
    };
    let red = Vec4::new(1.0, 0.0, 0.0, 1.0);
    disk.write("engine/ui/default_styles.json", palette("1, 0, 0", "a b"));
    engine.step_frame().unwrap();
    assert_eq!(color(&engine), red);
    // The open screen shows a style that is gone.
    disk.write("engine/ui/default_styles.json", palette("0, 0, 1", "a"));
    engine.step_frame().unwrap();
    assert_eq!(color(&engine), red);
    assert!(engine.file_problems().contains_key(STYLES));

    let text = |engine: &Runtime| {
        engine
            .ui()
            .text(StringId::new("play"), &UiTextArgs::default())
    };
    assert_eq!(text(&engine), "시작");
    disk.write("game/localization/ko.json", r#"{"play": "놀기"}"#);
    engine.step_frame().unwrap();
    assert_eq!(text(&engine), "놀기");
}

#[test]
fn a_screen_given_at_the_start_that_does_not_load_stops_the_start() {
    let disk = Disk::new();
    let mut config = disk.config();
    config.ui.screen = Some("game://ui/missing.ui.json".to_owned());
    let error = Runtime::new(config, None).err().expect("must be refused");
    assert!(error.message.contains("missing.ui.json"), "{error}");
}

#[test]
fn the_ui_starts_in_a_language_of_the_game_never_one_it_lacks() {
    let language = |chosen: &str| {
        let disk = Disk::new();
        disk.write("game/localization/ko.json", "{}");
        disk.write("game/localization/en.json", "{}");
        let mut config = disk.config();
        config.ui.languages = vec!["ko".to_owned(), "en".to_owned()];
        config.ui.language = Some(chosen.to_owned());
        let engine = Runtime::new(config, None).unwrap();
        let locale = engine.ui().world().resource::<UiLocale>().unwrap().clone();
        assert_eq!(locale.default_language, "ko");
        locale.language
    };
    assert_eq!(language("en"), "en");
    assert_eq!(language("fr"), "ko");
}

#[test]
fn keys_and_typing_edit_the_text_of_a_field_and_not_the_game() {
    let disk = Disk::with_menu();
    let field = r#"{"schema_version": 5, "screen": "menu", "entities": [
        {"name": "field", "components": {
          "Node": {"position_type": "Absolute", "left": "100px", "top": "100px", "width": "400px", "height": "100px",
                   "overflow_x": "Scroll"},
          "Panel": {}, "Button": {"style": "text_input"}, "ScrollPosition": {},
          "TextInput": {"style": "text_input"}}},
        {"name": "value", "components": {
          "Node": {"flex_shrink_factor": 0}, "Text": {"key": "empty", "style": "body"}, "TextLayout": {"line_break": "NoWrap"},
          "ChildOf": {"parent": "field"}}}]}"#;
    disk.write("game/ui/menu.ui.json", field);
    let mut engine = start(&disk, |config| config.ui.screen = Some(MENU.to_owned()));
    engine.step_frame().unwrap();
    tap(&mut engine, KeyCode::MouseLeft, ON_RESUME);

    let mut text = |edits: &[(KeyCode, bool, bool)], typed: &str| {
        let mut frame = InputFrame::default();
        frame.text.type_text(typed);
        let keys = edits.iter().map(|&(key, shift, control)| TextEdit::Key {
            key,
            shift,
            control,
            alt: false,
        });
        frame.text.edits.extend(keys);
        engine.platform().inject_input(frame);
        engine.step_frame().unwrap();
        let ui = engine.ui().world();
        let field = ui.find_by_name("field").unwrap();
        ui.expect::<TextInput>(field).text.clone()
    };
    text(&[], "one two");
    // The last word, cut and put in twice.
    text(
        &[
            (KeyCode::Left, true, true),
            (KeyCode::Delete, true, false),
            (KeyCode::Insert, true, false),
            (KeyCode::KeyV, false, true),
        ],
        "",
    );
    let after = text(&[(KeyCode::Enter, false, false)], "");
    assert_eq!(after, "one twotwo");
    assert_eq!(engine.platform().clipboard_text(), "two");
}

#[test]
fn a_vector_image_is_found_once_its_file_is_there_and_forgets_the_sizes_no_screen_shows() {
    const ICON: &str = "game://ui/icon.svg";
    let disk = Disk::with_menu();
    let screen = r#"{"schema_version": 5, "screen": "menu", "entities": [{"name": "icon", "components": {
        "Node": {"width": "SIDEpx", "height": "SIDEpx"}, "ImageNode": {"image": "game://ui/icon.svg"}}}]}"#;
    let show = |side: &str| disk.write("game/ui/menu.ui.json", screen.replace("SIDE", side));
    show("64");
    let mut engine = start(&disk, |config| config.hot_reload = true);
    engine.load_ui_screen(MENU).unwrap();
    engine.step_frames(1).unwrap();
    let images = engine.ui_images();
    assert_eq!(images.sizes_of(ICON), []);

    let icon =
        r#"<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 8 8"><path d="M0 0H8V8Z"/></svg>"#;
    disk.write("game/ui/icon.svg", icon);
    engine.step_frames(2).unwrap();
    let small = images.sizes_of(ICON);
    assert_eq!(small.len(), 1);

    show("96");
    engine.step_frames(2).unwrap();
    let both = images.sizes_of(ICON);
    assert_eq!((both.len(), both[0]), (2, small[0]));
    engine.step_frames(200).unwrap();
    assert_eq!(images.sizes_of(ICON), both[1..]);
}

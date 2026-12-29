//! An agent reads the screens of a game and uses them as a player does.

use plana_core::files::Files;
use plana_core::math::Vec2;
use plana_gameplay::game::{Game, GameSystems, GameTypes};
use plana_gameplay::player::PlayerInputs;
use plana_gameplay::ui::{Actions, UiActions};
use plana_runtime::config::RuntimeConfig;
use plana_runtime::runtime::GameViewArea;
use plana_world::system::SystemStage::Gameplay;
use plana_world::world::params::ResMut;
use plana_world::{Reflect, Resource};
use serde_json::{Value, json};

use crate::yard::{Yard, count, text};

const SCREEN: &str = "game://ui/screen.ui.json";

/// Test game resource: how often the player pressed resume
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
struct Resumed {
    count: u32,
}

#[derive(Clone, Debug, UiActions)]
enum MenuAction {
    Resume,
}

fn count_resumes(actions: Actions<MenuAction>, mut resumed: ResMut<Resumed>) {
    resumed.count += u32::try_from(actions.iter().count()).unwrap();
}

struct MenuGame;
impl Game for MenuGame {
    fn name(&self) -> &'static str {
        "menu_game"
    }
    fn register_types(&self, types: &mut GameTypes) {
        types.resource::<Resumed>();
        types.ui_actions::<MenuAction>();
    }
    fn add_systems(&self, systems: &mut GameSystems) {
        systems.add(Gameplay, count_resumes);
    }
}

/// The size that screens are made for, so that a pixel of the file is one of the window.
fn full_size(config: &mut RuntimeConfig) {
    config.platform.window.width = 1920;
    config.platform.window.height = 1080;
}
fn open_screen(entities: Value) -> Yard {
    let mut yard = Yard::with_prefabs();
    yard.close();
    yard.write(
        SCREEN,
        &json!({ "schema_version": 5, "screen": "screen", "input_mode": "menu", "entities": entities }),
    );
    yard.open_with(Some(Box::new(MenuGame)), full_size);
    yard.runtime_mut().load_ui_screen(SCREEN).unwrap();
    yard.step(1);
    yard
}
fn ui_state(yard: &mut Yard) -> Value {
    yard.agent_runs("engine_state", json!({ "part": "ui" }))
}
fn read_ui(yard: &mut Yard, name: &str) -> Value {
    let found = yard.agent_runs("world_query", json!({ "world": "ui", "name": name }));
    assert_eq!(count(&found["entities"]), 1);
    found["entities"][0]["components"].clone()
}
/// As many frames as the inputs hold and one more.
fn give(yard: &mut Yard, inputs: Value) {
    let repeats = inputs.as_array().unwrap().iter();
    let frames: u64 = repeats
        .map(|input| input["repeat"].as_u64().unwrap_or(1))
        .sum();
    let params = json!({ "frames": frames + 1, "inputs": inputs });
    yard.agent_runs("sim_step", params);
}

#[test]
fn an_agent_reads_the_screens_and_presses_a_button() {
    let mut yard = open_screen(json!([{ "name": "resume", "components": {
        "Node": { "position_type": "Absolute", "left": "100px", "top": "100px", "width": "400px", "height": "100px" },
        "Panel": {}, "Button": { "style": "button" }, "UiAction": { "name": "menu.resume" },
    } }]));
    let state = ui_state(&mut yard);
    assert_eq!(count(&state["screens"]), 1);
    assert_eq!(state["screens"][0]["path"], SCREEN);
    assert_eq!(state["screens"][0]["input_mode"], "menu");
    assert!(read_ui(&mut yard, "resume")["NodeRuntime"].is_object());

    let query = json!({ "limit": 0, "schemas": ["menu.resume", "LoadingViewModel"] });
    let schemas = yard.agent_runs("world_query", query)["schemas"].clone();
    let code = schemas["menu.resume"]["code"].as_str().unwrap();
    assert!(code.ends_with("ui::MenuAction::Resume"), "{code}");
    assert!(schemas["LoadingViewModel"]["properties"]["progress"].is_object());

    let on_resume = json!([300.0, 150.0]);
    let click = json!([
        { "keys": ["MouseLeft"], "pointer": on_resume }, { "pointer": on_resume }, {},
    ]);
    give(&mut yard, click);
    assert_eq!(yard.world().resource::<Resumed>().unwrap().count, 1);
    assert!(ui_state(&mut yard)["focus"].is_null());

    give(&mut yard, json!([{ "actions": ["ui_down"] }]));
    assert_eq!(ui_state(&mut yard)["focus"]["name"], "resume");
}

#[test]
fn a_gamepad_goes_through_a_menu_and_presses_a_shortcut() {
    let button = |name: &str, top: &str| {
        json!({ "name": name, "components": {
            "Node": { "position_type": "Absolute", "left": "100px", "top": top, "width": "400px", "height": "80px" },
            "Button": { "style": "button" },
        } })
    };
    let mut last = button("last", "300px");
    last["components"]["UiAction"] = json!({ "name": "menu.resume" });
    last["components"]["ButtonShortcut"] = json!({ "action": "resume" });
    let mut yard = open_screen(json!([
        button("first", "100px"),
        button("second", "200px"),
        last
    ]));
    let resume =
        json!({ "contexts": { "Default": { "actions": { "resume": ["GamepadNorth"] } } } });
    yard.agent_runs(
        "tuning_patch",
        json!({ "domain": "input_bindings", "patch": resume }),
    );
    let focus = |yard: &mut Yard| text(&ui_state(yard)["focus"]["name"]).to_owned();

    give(&mut yard, json!([{ "keys": ["GamepadDpadDown"] }]));
    assert_eq!(focus(&mut yard), "first");
    give(&mut yard, json!([{ "keys": ["GamepadDpadDown"] }]));
    assert_eq!(focus(&mut yard), "second");
    give(&mut yard, json!([{ "keys": ["GamepadNorth"] }]));
    assert_eq!(yard.world().resource::<Resumed>().unwrap().count, 1);
    assert_eq!(focus(&mut yard), "second");
    give(&mut yard, json!([{ "keys": ["GamepadDpadUp"] }]));
    give(
        &mut yard,
        json!([{ "keys": ["GamepadDpadDown"], "repeat": 120 }]),
    );
    assert_eq!(focus(&mut yard), "last");
}

#[test]
fn a_player_changes_a_key_in_the_game() {
    let button = |name: &str, top: &str| {
        json!({ "name": name, "components": {
            "Node": { "position_type": "Absolute", "left": "100px", "top": top, "width": "400px", "height": "80px" },
            "Button": { "style": "button" },
        } })
    };
    let mut resume = button("resume", "100px");
    resume["components"]["UiAction"] = json!({ "name": "menu.resume" });
    resume["components"]["ButtonShortcut"] = json!({ "action": "resume" });
    let mut key = button("key", "200px");
    key["components"]["KeyButton"] = json!({ "action": "resume" });
    let mut reset = button("reset", "300px");
    reset["components"]["UiAction"] = json!({ "name": "controls.reset" });
    let mut yard = open_screen(json!([resume, key, reset]));
    let bound =
        json!({ "contexts": { "Default": { "actions": { "resume": ["KeyR", "GamepadNorth"] } } } });
    yard.agent_runs(
        "tuning_patch",
        json!({ "domain": "input_bindings", "patch": bound }),
    );
    let press = |yard: &mut Yard, key: &str| give(yard, json!([{ "keys": [key] }]));
    let count = |yard: &Yard| yard.world().resource::<Resumed>().unwrap().count;

    press(&mut yard, "GamepadDpadDown");
    press(&mut yard, "GamepadDpadDown");
    press(&mut yard, "GamepadSouth");
    press(&mut yard, "GamepadWest");
    press(&mut yard, "GamepadNorth");
    assert_eq!(count(&yard), 0);
    press(&mut yard, "GamepadWest");
    press(&mut yard, "KeyR");
    assert_eq!(count(&yard), 2);
    let settings = yard.runtime().files().read_json("save://settings.json");
    assert_eq!(settings.unwrap()["controls"]["chosen"].elements().len(), 1);

    press(&mut yard, "GamepadDpadDown");
    press(&mut yard, "GamepadSouth");
    press(&mut yard, "GamepadWest");
    assert_eq!(count(&yard), 2);
    press(&mut yard, "GamepadNorth");
    assert_eq!(count(&yard), 3);
}

#[test]
fn an_agent_types_into_a_text_field() {
    let mut yard = open_screen(json!([
        { "name": "name", "components": {
            "Node": {
                "position_type": "Absolute", "left": "100px", "top": "100px", "width": "400px", "height": "60px",
                "overflow_x": "Scroll",
            },
            "Panel": {}, "Button": { "style": "text_input" },
            "TextInput": { "style": "text_input", "max_characters": 20 }, "ScrollPosition": {},
        } },
        { "name": "value", "components": {
            "Node": { "flex_shrink_factor": 0 }, "Text": { "key": "name.placeholder", "style": "body" },
            "TextLayout": { "line_break": "NoWrap" }, "ChildOf": { "parent": "name" },
        } },
    ]));
    let typed = |yard: &mut Yard| text(&read_ui(yard, "name")["TextInput"]["text"]).to_owned();
    let on_name = json!([300.0, 130.0]);

    give(&mut yard, json!([{ "typed_text": "lost" }]));
    assert_eq!(typed(&mut yard), "");
    let click_and_type = json!([
        { "keys": ["MouseLeft"], "pointer": on_name }, { "pointer": on_name },
        { "typed_text": "프라나 ab", "repeat": 3 },
    ]);
    give(&mut yard, click_and_type);
    assert_eq!(typed(&mut yard), "프라나 ab");
    // A held key edits once, like the first press of a real one.
    give(&mut yard, json!([{ "keys": ["Backspace"], "repeat": 5 }]));
    assert_eq!(typed(&mut yard), "프라나 a");
}

#[test]
fn an_agent_points_at_pixels_of_the_game_view() {
    let mut yard = Yard::with_prefabs();
    yard.close();
    yard.open_with(None, full_size);
    let camera = json!({ "name": "Camera", "components": { "Transform": {}, "Camera": {}, "Projection": {} } });
    yard.run("entity_spawn", camera);
    yard.step(1);
    // The right half of the window shows the game.
    let half = GameViewArea {
        min: Vec2::new(0.5, 0.0),
        size: Vec2::new(0.5, 1.0),
    };
    yard.runtime_mut().set_game_view_area(Some(half));
    let pointed = |yard: &Yard| {
        let inputs = yard.world().resource::<PlayerInputs>().unwrap();
        inputs.slots[0]
            .pointer
            .as_ref()
            .map(|pointer| pointer.pixels)
    };
    let at = json!({ "frames": 1, "inputs": [{ "pointer": [200.0, 100.0] }] });
    yard.agent_runs("sim_step", at);
    assert_eq!(pointed(&yard), Some(Vec2::new(200.0, 100.0)));
    yard.agent_runs("sim_step", json!({ "frames": 1, "inputs": [{}] }));
    assert_eq!(pointed(&yard), None);
}

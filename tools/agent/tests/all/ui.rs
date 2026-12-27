//! An agent reads the screens of a game and uses them as a player does.

use plana_core::math::Vec2;
use plana_core::string_id::StringId;
use plana_gameplay::game::{Game, GameSystems, GameTypes};
use plana_gameplay::player::PlayerInputs;
use plana_gameplay::ui::UiActionMessage;
use plana_runtime::config::RuntimeConfig;
use plana_runtime::runtime::GameViewArea;
use plana_world::system::SystemStage::Gameplay;
use plana_world::world::params::{Messages, ResMut};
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

fn count_resumes(actions: Messages<UiActionMessage>, mut resumed: ResMut<Resumed>) {
    let resumes = actions
        .iter()
        .filter(|action| action.action == StringId::new("menu.resume"));
    resumed.count += u32::try_from(resumes.count()).unwrap();
}

struct MenuGame;
impl Game for MenuGame {
    fn name(&self) -> &'static str {
        "menu_game"
    }
    fn register_types(&self, types: &mut GameTypes) {
        types.resource::<Resumed>();
        types.ui_action("menu.resume");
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
        &json!({ "SchemaVersion": 5, "Screen": "screen", "InputMode": "menu", "Entities": entities }),
    );
    yard.open_with(Some(Box::new(MenuGame)), full_size);
    yard.runtime_mut().load_ui_screen(SCREEN).unwrap();
    yard.step(1);
    yard
}
fn ui_state(yard: &mut Yard) -> Value {
    yard.agent_runs("engine_state", json!({ "Part": "ui" }))
}
fn read_ui(yard: &mut Yard, name: &str) -> Value {
    let found = yard.agent_runs("world_query", json!({ "World": "ui", "Name": name }));
    assert_eq!(count(&found["Entities"]), 1);
    found["Entities"][0]["Components"].clone()
}
/// As many frames as the inputs hold and one more.
fn give(yard: &mut Yard, inputs: Value) {
    let repeats = inputs.as_array().unwrap().iter();
    let frames: u64 = repeats
        .map(|input| input["Repeat"].as_u64().unwrap_or(1))
        .sum();
    let params = json!({ "Frames": frames + 1, "Inputs": inputs });
    yard.agent_runs("sim_step", params);
}

#[test]
fn an_agent_reads_the_screens_and_presses_a_button() {
    let mut yard = open_screen(json!([{ "Name": "resume", "Components": {
        "Node": { "PositionType": "Absolute", "Left": "100px", "Top": "100px", "Width": "400px", "Height": "100px" },
        "Panel": {}, "Button": { "Style": "button" }, "UiAction": { "Name": "menu.resume" },
    } }]));
    let state = ui_state(&mut yard);
    assert_eq!(count(&state["Screens"]), 1);
    assert_eq!(state["Screens"][0]["Path"], SCREEN);
    assert_eq!(state["Screens"][0]["InputMode"], "menu");
    assert!(read_ui(&mut yard, "resume")["NodeRuntime"].is_object());

    let on_resume = json!([300.0, 150.0]);
    let click = json!([
        { "Keys": ["MouseLeft"], "Pointer": on_resume }, { "Pointer": on_resume }, {},
    ]);
    give(&mut yard, click);
    assert_eq!(yard.world().resource::<Resumed>().unwrap().count, 1);
    assert!(ui_state(&mut yard)["Focus"].is_null());

    give(&mut yard, json!([{ "Actions": ["ui_down"] }]));
    assert_eq!(ui_state(&mut yard)["Focus"]["Name"], "resume");
}

#[test]
fn an_agent_types_into_a_text_field() {
    let mut yard = open_screen(json!([
        { "Name": "name", "Components": {
            "Node": {
                "PositionType": "Absolute", "Left": "100px", "Top": "100px", "Width": "400px", "Height": "60px",
                "OverflowX": "Scroll",
            },
            "Panel": {}, "Button": { "Style": "text_input" },
            "TextInput": { "Style": "text_input", "MaxCharacters": 20 }, "ScrollPosition": {},
        } },
        { "Name": "value", "Components": {
            "Node": { "FlexShrinkFactor": 0 }, "Text": { "Key": "name.placeholder", "Style": "body" },
            "TextLayout": { "LineBreak": "NoWrap" }, "ChildOf": { "Parent": "name" },
        } },
    ]));
    let typed = |yard: &mut Yard| text(&read_ui(yard, "name")["TextInput"]["Text"]).to_owned();
    let on_name = json!([300.0, 130.0]);

    give(&mut yard, json!([{ "TypedText": "lost" }]));
    assert_eq!(typed(&mut yard), "");
    let click_and_type = json!([
        { "Keys": ["MouseLeft"], "Pointer": on_name }, { "Pointer": on_name },
        { "TypedText": "프라나 ab", "Repeat": 3 },
    ]);
    give(&mut yard, click_and_type);
    assert_eq!(typed(&mut yard), "프라나 ab");
    // A held key edits once, like the first press of a real one.
    give(&mut yard, json!([{ "Keys": ["Backspace"], "Repeat": 5 }]));
    assert_eq!(typed(&mut yard), "프라나 a");
}

#[test]
fn an_agent_points_at_pixels_of_the_game_view() {
    let mut yard = Yard::with_prefabs();
    yard.close();
    yard.open_with(None, full_size);
    let camera = json!({ "Name": "Camera", "Components": { "Transform": {}, "Camera": {}, "Projection": {} } });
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
    let at = json!({ "Frames": 1, "Inputs": [{ "Pointer": [200.0, 100.0] }] });
    yard.agent_runs("sim_step", at);
    assert_eq!(pointed(&yard), Some(Vec2::new(200.0, 100.0)));
    yard.agent_runs("sim_step", json!({ "Frames": 1, "Inputs": [{}] }));
    assert_eq!(pointed(&yard), None);
}

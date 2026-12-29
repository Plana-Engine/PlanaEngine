use log::Level;
use plana_core::logging::capture;
use plana_core::ui_control::UiControlValue;
use plana_gameplay::game::{Game, GameSystems, GameTypes};
use plana_gameplay::ui::{Actions, UiActionMessage, UiActionNames, UiActionRequest, UiActions};
use plana_world::system::SystemStage;
use plana_world::world::params::{Messages, ResMut};
use plana_world::{Reflect, Resource};

use crate::{Session, id};

/// Test game resource: menu actions heard
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
struct MenuLog {
    resumed: u32,
    volume: f32,
}

#[derive(Clone, Debug, UiActions)]
enum SoundAction {
    SetVolume(f32),
}
fn hear_sound(actions: Actions<SoundAction>, mut log: ResMut<MenuLog>) {
    for SoundAction::SetVolume(volume) in actions.iter() {
        log.volume = volume;
    }
}

fn hear_menu(actions: Messages<UiActionMessage>, mut log: ResMut<MenuLog>) {
    let resumes = actions
        .iter()
        .filter(|message| message.action == id("menu.resume"));
    log.resumed += resumes.count() as u32;
}

struct MenuGame;
impl Game for MenuGame {
    fn name(&self) -> &'static str {
        "menu_game"
    }
    fn register_types(&self, types: &mut GameTypes) {
        types.resource::<MenuLog>();
        types.ui_action("menu.resume");
        types.ui_action("menu.resume");
        types.ui_actions::<SoundAction>();
    }
    fn add_systems(&self, systems: &mut GameSystems) {
        systems.add(SystemStage::PrePhysics, hear_menu);
        systems
            .add(SystemStage::PrePhysics, hear_sound)
            .after(hear_menu);
    }
}

fn ask(session: &mut Session, action: &str) {
    session.world.send_request(UiActionRequest {
        action: id(action),
        ..UiActionRequest::default()
    });
}
fn resumed(session: &Session) -> u32 {
    session.world.resource::<MenuLog>().unwrap().resumed
}

#[test]
fn an_action_reaches_the_systems_of_the_game_once_and_waits_while_tools_pause() {
    let mut session = Session::new(&MenuGame);
    let names: Vec<_> = session
        .world
        .resource::<UiActionNames>()
        .unwrap()
        .iter()
        .collect();
    assert_eq!(names, [id("menu.resume"), id("sound.set_volume")]);
    ask(&mut session, "menu.resume");
    session.ticks(3);
    assert_eq!(resumed(&session), 1);

    session.paused_by_tools = true;
    ask(&mut session, "menu.resume");
    session.ticks(3);
    assert_eq!(resumed(&session), 1);
    session.paused_by_tools = false;
    session.ticks(2);
    assert_eq!(resumed(&session), 2);
}

#[test]
fn a_name_the_game_did_not_register_warns_with_the_names_it_has() {
    let mut session = Session::new(&MenuGame);
    ask(&mut session, "menu.resume");
    ask(&mut session, "menu.resum");
    let ((), logged) = capture(|| session.ticks(2));
    let warnings: Vec<_> = logged
        .iter()
        .filter(|(level, _)| *level == Level::Warn)
        .collect();
    assert_eq!(warnings.len(), 1, "{warnings:?}");
    assert!(warnings[0].1.contains("unknown UI action 'menu.resum'"));
    assert!(warnings[0].1.contains("known: menu.resume"));
}

#[test]
fn an_action_comes_with_the_value_of_its_control_or_not_at_all() {
    let mut session = Session::new(&MenuGame);
    let mut set_volume = |value| {
        session.world.send_request(UiActionRequest {
            action: id("sound.set_volume"),
            value,
            ..UiActionRequest::default()
        });
        let ((), logged) = capture(|| session.ticks(2));
        let warned = logged
            .iter()
            .any(|(_, text)| text.contains("takes a Slider"));
        (session.world.resource::<MenuLog>().unwrap().volume, warned)
    };
    assert_eq!(set_volume(UiControlValue::Slider(0.5)), (0.5, false));
    assert_eq!(set_volume(UiControlValue::Checked(true)), (0.5, true));
}

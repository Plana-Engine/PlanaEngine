use plana_core::asset_path::UiScreenPath;
use plana_gameplay::game::{Game, GameSystem, GameSystems, GameTypes};
use plana_gameplay::game_state::GameState;
use plana_gameplay::player::{Player, PlayerInputs};
use plana_gameplay::ui::UiActions;
use plana_world::NamedEnum;
use plana_world::scheduler::Scheduler;
use plana_world::system::SystemStage;
use plana_world::world::{Entities, World};

use crate::{Session, id};

#[derive(Clone, Copy, Debug, Default, PartialEq, NamedEnum)]
enum Flow {
    #[default]
    Playing,
    Title,
}
#[derive(Clone, Copy, Debug, Default, PartialEq, NamedEnum)]
enum Menu {
    #[default]
    Bag,
}
/// Shares a name with `Flow`.
#[derive(Clone, Copy, Debug, Default, PartialEq, NamedEnum)]
enum Mixed {
    #[default]
    Title,
}

fn build_error(add: impl Fn(&mut GameSystems)) -> String {
    struct Mistaken<Add>(Add);
    impl<Add: Fn(&mut GameSystems)> Game for Mistaken<Add> {
        fn name(&self) -> &'static str {
            "mistaken"
        }
        fn register_types(&self, types: &mut GameTypes) {
            types.states(Flow::Playing);
        }
        fn add_systems(&self, systems: &mut GameSystems) {
            (self.0)(systems);
        }
    }
    Session::try_new(&Mistaken(add))
        .err()
        .expect("the systems must not build")
        .message
}
#[track_caller]
fn refuses(add: impl Fn(&mut GameSystems), text: &str) {
    let message = build_error(add);
    assert!(
        message.contains(text),
        "'{message}' does not contain '{text}'"
    );
}

fn nothing(_: &Entities) {}

#[test]
fn systems_that_cannot_work_are_refused_when_the_schedule_is_built() {
    refuses(
        |systems| _ = systems.add(SystemStage::FrameUpdate, nothing),
        "'mistaken.nothing' is in the per-frame stage FrameUpdate",
    );
    refuses(
        |systems| _ = systems.add(SystemStage::StateTransition, nothing),
        "on_enter and on_exit",
    );
    refuses(
        |systems| {
            let mut in_bag = systems.during_state([Menu::Bag]);
            in_bag.add(SystemStage::Input, nothing);
        },
        "'Bag', which the game did not register",
    );
    refuses(
        |systems| _ = systems.on_enter(Menu::Bag, nothing),
        "'Bag', which the game did not register",
    );
    refuses(
        |systems| {
            systems.add(SystemStage::Animation, nothing);
            systems.add(SystemStage::Animation, nothing);
        },
        "mistaken.nothing",
    );
}

#[test]
fn a_system_takes_its_name_from_its_function_or_from_named() {
    let mut systems = Scheduler::default();
    let mut game = GameSystems::new(&mut systems, &World::new(1), "all");
    let _: GameSystem = game.add(SystemStage::Input, nothing);
    game.add(SystemStage::Input, nothing)
        .named("again")
        .after(nothing);
    systems.build().unwrap();
    assert_eq!(
        systems.stage_order(SystemStage::Input),
        ["all.nothing", "all.again"]
    );
}

fn types_of(register: impl FnOnce(&mut GameTypes)) -> World {
    let mut world = World::new(1);
    plana_gameplay::register_types(&mut world);
    register(&mut GameTypes::new(&mut world));
    world
}
fn title() -> UiScreenPath {
    UiScreenPath::from_text("game://ui/title.ui.json")
}

#[test]
fn states_pauses_and_screens_belong_together() {
    let world = types_of(|types| {
        types.states(Flow::Playing);
        types.pauses::<Menu>();
        types.screen(Flow::Title, title());
    });
    let state = world.resource::<GameState>().unwrap();
    assert_eq!(state.states, ["Playing", "Title"].map(id));
    assert_eq!(state.default, id("Playing"));
    assert_eq!(state.pause_states, [id("Bag")]);
    assert_eq!(state.screen_of(id("Title")), Some(&title()));
    assert!(!state.is_paused());
}

#[test]
#[should_panic(expected = "already registered its game state")]
fn a_game_has_one_enum_of_states() {
    types_of(|types| {
        types.states(Flow::Playing);
        types.states(Menu::Bag);
    });
}
#[test]
#[should_panic(expected = "register the states first")]
fn a_pause_needs_a_state_below_it() {
    types_of(|types| {
        types.pauses::<Menu>();
        types.states(Flow::Playing);
    });
}
#[test]
#[should_panic(expected = "'Title' names a game state and a pause")]
fn a_pause_has_a_name_of_its_own() {
    types_of(|types| {
        types.states(Flow::Playing);
        types.pauses::<Mixed>();
    });
}
#[test]
#[should_panic(expected = "already has a screen")]
fn a_state_has_one_screen() {
    types_of(|types| {
        types.states(Flow::Playing);
        types.screen(Flow::Title, title());
        types.screen(Flow::Title, title());
    });
}
#[test]
#[should_panic(expected = "'Bag' is no state or pause")]
fn a_screen_needs_a_registered_state() {
    types_of(|types| {
        types.states(Flow::Playing);
        types.screen(Menu::Bag, title());
    });
}
mod other {
    use super::UiActions;

    #[derive(Clone, Debug, UiActions)]
    pub enum MenuAction {
        Resume,
    }
}
#[derive(Clone, Debug, UiActions)]
enum MenuAction {
    Resume,
}
#[test]
#[should_panic(expected = "'menu.resume' is both")]
fn two_enums_cannot_both_have_a_ui_action() {
    types_of(|types| {
        types.ui_actions::<MenuAction>();
        types.ui_actions::<other::MenuAction>();
    });
}

#[test]
fn input_comes_from_the_slot_of_the_player() {
    let mut inputs = PlayerInputs::default();
    inputs.slots[2].active_context = id("Driving");
    let in_slot = |slot| Player {
        slot,
        ..Player::default()
    };
    assert_eq!(
        inputs.for_player(&in_slot(Some(2))).active_context,
        id("Driving")
    );
    assert_ne!(
        inputs.for_player(&in_slot(None)).active_context,
        id("Driving")
    );
}

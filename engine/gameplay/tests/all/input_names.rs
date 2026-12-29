use plana_core::json::Json;
use plana_core::reflect::{FieldFilter, Reflect};
use plana_gameplay::game::{Game, GameSystems, GameTypes};
use plana_gameplay::input_names::{CharacterActions, InputActionNames};
use plana_world::InputActions;
use plana_world::input::actions::InputBindingsParams;

use crate::Session;

#[derive(Clone, Copy, InputActions)]
enum InputAction {
    ThrowBall,
    Jump,
    Steer,
}

struct BallGame;
impl Game for BallGame {
    fn name(&self) -> &'static str {
        "ball_game"
    }
    fn register_types(&self, types: &mut GameTypes) {
        types.input_actions(CharacterActions {
            jump: Some(InputAction::Jump),
            ..CharacterActions::default()
        });
    }
    fn add_systems(&self, _: &mut GameSystems) {}
}

fn check(actions: &str, axes: &str) -> String {
    let text = format!(
        r#"{{"contexts": {{"Default": {{"actions": {{{actions}}}, "axes": {{{axes}}}}}}}}}"#
    );
    let mut bindings = InputBindingsParams::default();
    let json = Json::parse(text.as_bytes()).unwrap();
    bindings.patch(&json, FieldFilter::All).unwrap();
    let session = Session::new(&BallGame);
    let names = session.world.resource::<InputActionNames>().unwrap();
    names
        .check(&bindings)
        .map_or_else(|problem| problem.message, |()| String::new())
}

#[test]
fn the_names_in_the_bindings_are_those_of_the_enum() {
    const STEER: &str = r#""steer": {}"#;
    assert_eq!(check(r#""throw_ball": ["KeyF"], "jump": []"#, STEER), "");
    let missing = check(r#""jump": []"#, STEER);
    assert!(
        missing.contains("'throw_ball' is in no context"),
        "{missing}"
    );
    let unknown = check(r#""throw_ball": [], "jump": [], "crouch": ["KeyC"]"#, STEER);
    assert!(unknown.contains("'crouch'"), "{unknown}");
}

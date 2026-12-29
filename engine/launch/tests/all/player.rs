use std::process::ExitCode;

use plana_core::logging::capture;
use plana_gameplay::game::{Game, GameSystems, GameTypes};
use plana_launch::player::run_game;
use plana_launch::project::GameProject;

struct Pond;

impl Game for Pond {
    fn name(&self) -> &'static str {
        "pond"
    }
    fn register_types(&self, _: &mut GameTypes) {}
    fn add_systems(&self, _: &mut GameSystems) {}
}

const PROJECT: &str = r#"{"schema_version": 1, "name": "pond", "display_name": "Pond",
    "default_scene": "engine://scenes/default_sandbox.scene.json", "languages": ["ko"], "default_language": "ko"}"#;

fn run(arguments: &str) -> ExitCode {
    let content = concat!(env!("CARGO_MANIFEST_DIR"), "/../content");
    let arguments = ["pond", "--content-root", content]
        .into_iter()
        .chain(arguments.split_whitespace());
    let project = GameProject::parse(PROJECT).unwrap();
    capture(|| run_game(arguments, Box::new(Pond), &project)).0
}

#[test]
fn a_game_that_ships_runs_without_a_window_and_has_no_tools() {
    assert_eq!(run("--frames 2"), ExitCode::SUCCESS);
    assert_eq!(run("--help"), ExitCode::SUCCESS);
    let missing = run("--frames 2 --scene game://scenes/none.scene.json");
    assert_eq!(missing, ExitCode::FAILURE);
    assert_eq!(run("--tick-rate 30 --frames 2"), ExitCode::from(2));
}

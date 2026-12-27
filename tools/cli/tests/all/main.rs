mod agents;
mod editing;
mod film;
mod thumbnails;

use std::process::{Command, ExitCode};

use clap::Parser as _;
use plana_cli::app::run;
use plana_cli::options::DevelopmentOptions;
use plana_core::logging::capture;
use plana_runtime::config::{HeadlessClock, InputRecording, RuntimeConfig};

fn parse(arguments: &str) -> DevelopmentOptions {
    let arguments = std::iter::once("plana").chain(arguments.split_whitespace());
    DevelopmentOptions::try_parse_from(arguments).unwrap()
}

fn config(arguments: &str) -> RuntimeConfig {
    parse(arguments).runtime_config(None).unwrap()
}

fn run_and_log(arguments: &str) -> (ExitCode, String) {
    let arguments = std::iter::once("plana").chain(arguments.split_whitespace());
    let (exit, lines) = capture(|| run(arguments.map(Into::into).collect()));
    let lines: Vec<_> = lines.into_iter().map(|(_, line)| line).collect();
    (exit, lines.join("\n"))
}

#[test]
fn a_window_opens_unless_the_run_ends_by_itself() {
    assert!(config("").has_window());
    assert!(config("--game pond").has_window());
    assert!(config("--host 7777").has_window());
    assert!(config("--window --frames 3").has_window());
    assert!(!config("--frames 3").has_window());
    assert!(!config("--frame-rate 144").has_window());
    assert!(!config("--window --content-check").has_window());
    for asked in [
        "--rpc {}",
        "--rpc-file asked.txt",
        "--mcp",
        "--agent-port 0",
    ] {
        assert!(!config(asked).has_window(), "{asked}");
        assert!(config(&format!("{asked} --window")).has_window());
    }
}

#[test]
fn tools_record_the_input_and_watch_the_files() {
    let watching = config("");
    assert_eq!(watching.input_recording, InputRecording::InputAndKeyframes);
    assert!(watching.hot_reload);
    assert!(!config("--no-hot-reload").hot_reload);
}

#[test]
fn rates_replace_those_of_the_game() {
    let fast = config("--frames 1 --tick-rate 120 --frame-rate 144");
    assert_eq!(fast.tick_hz, 120);
    assert_eq!(fast.headless_clock, HeadlessClock::FrameSec(1.0 / 144.0));
    let usual = config("--frames 1");
    assert_eq!(usual.headless_clock, HeadlessClock::OneTickPerFrame);
    let in_window = ["plana", "--window", "--frame-rate", "144"];
    assert!(DevelopmentOptions::try_parse_from(in_window).is_err());
}

#[test]
fn a_player_of_the_same_name_is_the_same_person() {
    let person = |arguments| config(arguments).person;
    assert_eq!(person("--join localhost"), None);
    assert!(person("--player ben").is_some());
    assert_eq!(person("--player ben"), person("--player ben"));
    assert_ne!(person("--player ben"), person("--player ann"));
}

#[test]
fn a_screen_and_the_folders_reach_the_engine() {
    let config = config(
        "--ui-screen engine://ui/pause_menu.ui.json --pseudo-localize --capture-dir shots --save-dir saves",
    );
    let screen = "engine://ui/pause_menu.ui.json";
    assert_eq!(config.ui.screen.as_deref(), Some(screen));
    assert!(config.ui.pseudo_localized);
    let folders = [config.files.capture_folder, config.files.save_folder];
    let folders = folders.map(|folder| folder.unwrap().display().to_string());
    assert_eq!(folders, ["shots", "saves"]);
    let hidden = parse(&format!("--frames 1 --ui-screen {screen}")).runtime_config(None);
    assert!(hidden.unwrap_err().message.contains("--window"));
}

#[test]
fn the_exit_code_says_how_a_run_ended() {
    assert_eq!(run_and_log("--frames 2").0, ExitCode::SUCCESS);
    assert_eq!(run_and_log("--help").0, ExitCode::SUCCESS);
    assert_eq!(run_and_log("--frames 2 --framse").0, ExitCode::from(2));
    let (exit, log) = run_and_log("--frames 2 --tick-rate 500");
    assert_eq!(exit, ExitCode::FAILURE);
    assert!(log.contains("500 Hz is outside 10..240 Hz"), "{log}");
}

#[test]
fn an_unknown_game_is_answered_with_the_closest_one() {
    let mut plana = Command::new(env!("CARGO_BIN_EXE_plana"));
    let answer = plana
        .args(["--game", "horor_sample", "--frames", "1"])
        .output()
        .unwrap();
    assert_eq!(answer.status.code(), Some(2));
    let log = String::from_utf8([answer.stdout, answer.stderr].concat()).unwrap();
    assert!(log.contains("horror_sample"), "{log}");
}

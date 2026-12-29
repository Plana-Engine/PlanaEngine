mod agents;
mod editing;
mod film;
#[cfg(unix)]
mod installed_engine;
mod new_game;
mod thumbnails;

use std::path::Path;
use std::process::{Command, ExitCode};

use plana_cli::app::run;
use plana_cli::cooking::cook;
use plana_cli::game::{TEMPLATE, find_game};
use plana_cli::options::DevelopmentOptions;
use plana_core::logging::capture;
use plana_runtime::config::{HeadlessClock, InputRecording, RuntimeConfig};

const SURFACE_CODE: &str = include_str!("../../../../engine/content/shaders/CeramicTile.slang");

fn parse(arguments: &str) -> DevelopmentOptions {
    let arguments = std::iter::once("plana").chain(arguments.split_whitespace());
    DevelopmentOptions::read(arguments).unwrap()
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

/// The games that players get take it from the same library.
#[cfg(windows)]
#[test]
fn the_program_holds_the_icon_and_the_code_page() {
    let program = std::fs::read(env!("CARGO_BIN_EXE_plana")).unwrap();
    let icon = include_bytes!("../../../../engine/launch/windows/plana.ico");
    let place = u32::from_le_bytes(icon[18..22].try_into().unwrap()) as usize;
    let holds = |part: &[u8]| memchr::memmem::find(&program, part).is_some();
    assert!(holds(&icon[place..place + 200]));
    assert!(holds(b"<activeCodePage"));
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
    assert!(!config("--window --cook-shaders out").has_window());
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
    assert!(DevelopmentOptions::read(in_window).is_err());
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
    let config =
        config("--ui-screen engine://ui/pause_menu.ui.json --capture-dir shots --save-dir saves");
    let screen = "engine://ui/pause_menu.ui.json";
    assert_eq!(config.ui.screen.as_deref(), Some(screen));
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
fn a_task_refuses_what_it_would_leave_out() {
    let folder = tempfile::tempdir().unwrap();
    let game = folder.path().join("star");
    for (task, other) in [
        ("--new-game GAME", "--add-code"),
        ("--new-game GAME", "--test"),
        ("--new-game GAME", "--package out"),
        ("--new-game GAME", "--editor"),
        ("--new-game GAME", "--content-check"),
        ("--game GAME --add-code", "--test"),
        ("--game GAME --add-code", "--frames 3"),
        ("--game GAME --package out", "--render"),
    ] {
        let arguments = format!("plana {task} {other}").replace("GAME", game.to_str().unwrap());
        let error = DevelopmentOptions::read(arguments.split(' ')).unwrap_err();
        let option = other.split(' ').next().unwrap();
        assert!(error.to_string().contains(option), "{error}");
        let exit = run(arguments.split(' ').map(Into::into).collect());
        assert_eq!(exit, ExitCode::from(2), "{arguments}");
        assert!(!game.exists(), "{arguments}");
    }
    let task = parse("--new-game star --display-name Star --log-level warn").task;
    assert_eq!(task.display_name.as_deref(), Some("Star"));
}

#[test]
fn an_unknown_game_is_answered_with_the_closest_one() {
    let mut plana = Command::new(env!("CARGO_BIN_EXE_plana"));
    let answer = plana
        .args(["--game", "third_person_sampel", "--frames", "1"])
        .output()
        .unwrap();
    assert_eq!(answer.status.code(), Some(2));
    let log = String::from_utf8([answer.stdout, answer.stderr].concat()).unwrap();
    assert!(log.contains("third_person_sample"), "{log}");
}

#[test]
fn a_game_without_its_library_says_that_it_is_not_built() {
    let games = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../samples");
    let mut game = find_game(games.join(TEMPLATE).to_str().unwrap()).unwrap();
    game.is_outside = false;
    game.project.name = "never_built".to_owned();
    let error = game.open(false).err().unwrap();
    assert!(error.message.contains("'never_built' is not built"));
    assert!(error.message.contains("run cargo build"));
}

#[test]
fn shaders_of_a_package_come_with_the_surface_code_of_its_game() {
    if std::env::var_os("PLANA_SLANG_DIR").is_none() {
        println!("SKIP: the Slang compiler is not here");
        return;
    }
    let folder = tempfile::tempdir().unwrap();
    let write = |path: &str, text: &str| {
        let path = folder.path().join(path);
        std::fs::create_dir_all(path.parent().unwrap()).unwrap();
        std::fs::write(path, text).unwrap();
    };
    // The program itself lies in the checkout, whose shaders it finds.
    let cook = |to: &str| {
        let mut plana = Command::new(env!("CARGO_BIN_EXE_plana"));
        plana.arg("--cook-shaders").arg(folder.path().join(to));
        plana
            .arg("--game-content-root")
            .arg(folder.path().join("game"));
        let answer = plana.output().unwrap();
        let log = String::from_utf8([answer.stdout, answer.stderr].concat()).unwrap();
        (answer.status.code(), log)
    };
    write("game/materials/glow.slang", SURFACE_CODE);
    let (exit, log) = cook("cooked");
    assert_eq!(exit, Some(0), "{log}");
    let cooked = std::fs::read_dir(folder.path().join("cooked")).unwrap();
    let names: Vec<_> = cooked
        .map(|file| file.unwrap().file_name().into_string().unwrap())
        .collect();
    assert!(
        names.iter().any(|name| name.starts_with("glow")),
        "{names:?}"
    );

    write("game/materials/glow.slang", "no shader");
    let (exit, log) = cook("broken");
    assert_eq!(exit, Some(1), "{log}");
    assert!(log.contains("glow"), "{log}");
}

#[test]
fn a_cooker_that_ends_with_a_failure_did_not_cook() {
    // This program does not know the options of a cooker.
    let failing = Path::new(env!("CARGO_BIN_EXE_plana"));
    let (is_cooked, lines) = capture(|| cook(failing, Path::new("content")));
    assert!(!is_cooked);
    assert!(lines[0].1.contains("content are not cooked"), "{lines:?}");
}

use clap::Parser;
use plana_core::logging::{self, Level};
use plana_launch::options::{LogLevelOverride, PlayOptions};
use plana_launch::project::GameProject;
use plana_platform::platform::PlatformMode::{Headless, Window};
use plana_runtime::config::{DEFAULT_RANDOM_SEED, RuntimeConfig};

#[derive(Debug, Parser)]
struct Options {
    #[command(flatten)]
    play: PlayOptions,
}

fn parse(arguments: &str) -> PlayOptions {
    try_parse(arguments).unwrap()
}

fn try_parse(arguments: &str) -> Result<PlayOptions, String> {
    let arguments = std::iter::once("game").chain(arguments.split_whitespace());
    let options = Options::try_parse_from(arguments);
    options
        .map(|options| options.play)
        .map_err(|error| error.to_string())
}

fn project() -> GameProject {
    GameProject::parse(
        r#"{"schema_version": 1, "name": "pond", "display_name": "Pond", "default_scene": "game://scenes/pond.scene.json",
            "languages": ["ko", "en"], "default_language": "en", "fixed_tick_hz": 30, "ui_reference_height_pixels": 720}"#,
    )
    .unwrap()
}

fn window_config(arguments: &str) -> RuntimeConfig {
    parse(arguments).runtime_config(None, Window).unwrap()
}

#[test]
fn options_become_the_config_of_the_engine() {
    let options = parse(
        "--frames 10 --seed 0xABCD --content-root content --game-content-root scratch/game --width 320 --height 240 \
         --scene engine://scenes/default_sandbox.scene.json --language en",
    );
    assert!(options.runs_on_its_own());
    assert_eq!(options.frame_count(Headless), Some(10));
    let config = options.runtime_config(Some(&project()), Headless).unwrap();
    assert!(!config.has_window());
    assert_eq!(config.random_seed, Some(0xABCD));
    assert_eq!(config.files.content_root.unwrap().to_str(), Some("content"));
    let game_content = config.files.game_content_root.unwrap();
    assert_eq!(game_content.to_str(), Some("scratch/game"));
    assert_eq!(config.platform.window.width, 320);
    assert_eq!(config.platform.window.height, 240);
    let scene = "engine://scenes/default_sandbox.scene.json";
    assert_eq!(config.scene.as_deref(), Some(scene));
    assert_eq!(config.ui.language.as_deref(), Some("en"));
}

#[test]
fn what_no_option_says_comes_from_the_project() {
    let options = parse("--frames 1");
    let config = options.runtime_config(Some(&project()), Headless).unwrap();
    assert_eq!(config.scene.unwrap(), "game://scenes/pond.scene.json");
    assert_eq!(config.platform.window.title, "Pond");
    assert_eq!(config.files.game_name, "pond");
    assert_eq!(config.tick_hz, 30);
    assert_eq!(config.ui.languages, ["ko", "en"]);
    assert_eq!(config.ui.default_language, "en");
    assert_eq!(config.ui.reference_width_pixels, 1920);
    assert_eq!(config.ui.reference_height_pixels, 720);
    assert_eq!(config.ui.language, None);
}

#[test]
fn a_window_and_a_multiplayer_game_run_until_they_quit() {
    assert_eq!(parse("").frame_count(Window), None);
    assert_eq!(parse("").frame_count(Headless), Some(1));
    assert_eq!(parse("--frames 0").frame_count(Headless), None);
    assert_eq!(parse("--frames 5").frame_count(Window), Some(5));
    assert_eq!(parse("--host 7777").frame_count(Headless), None);
    let join = parse("--join 192.168.0.5");
    assert_eq!(join.join.as_deref(), Some("192.168.0.5"));
    assert_eq!(join.frame_count(Headless), None);
}

#[test]
fn a_server_runs_without_a_window_and_a_player_until_it_is_stopped() {
    let options = parse("--server 7777");
    assert!(options.runs_on_its_own());
    assert_eq!(options.frame_count(Headless), None);
    let config = options.runtime_config(Some(&project()), Headless).unwrap();
    assert!(config.is_server);
    assert_eq!(config.random_seed, None);
    assert!(!window_config("--host 7777").is_server);
}

#[test]
fn a_window_opens_maximized_unless_it_was_given_a_size_or_asked_for() {
    assert!(window_config("").platform.window.maximized);
    assert!(!window_config("--width 640").platform.window.maximized);
    assert!(!window_config("--window").platform.window.maximized);
    let window = window_config("--window --maximized").platform.window;
    assert!(window.maximized);
    assert_eq!((window.width, window.height), (1280, 720));
}

#[test]
fn only_a_play_in_a_window_draws_its_random_seed() {
    assert_eq!(window_config("").random_seed, None);
    assert_eq!(window_config("--seed 7").random_seed, Some(7));
    let ended = window_config("--window --frames 60");
    assert_eq!(ended.random_seed, Some(DEFAULT_RANDOM_SEED));
    let headless = parse("--frames 60").runtime_config(None, Headless).unwrap();
    assert_eq!(headless.random_seed, Some(DEFAULT_RANDOM_SEED));
}

#[test]
fn a_content_check_opens_no_scene() {
    let options = parse("--content-check --scene game://scenes/broken.scene.json");
    assert!(options.runs_on_its_own());
    let config = options.runtime_config(Some(&project()), Headless).unwrap();
    assert_eq!(config.scene, None);
}

#[test]
fn log_levels_are_for_all_or_for_one_category() {
    let levels = parse("--log-level warn --log-level Physics=debug").log_level;
    let expected =
        [(None, Level::Warn), (Some("Physics"), Level::Debug)].map(|(category, level)| {
            LogLevelOverride {
                category: category.map(str::to_owned),
                level,
            }
        });
    assert_eq!(levels, expected);

    parse("--log-level Physics=debug --log-level info").apply_log_levels();
    let (level, categories) = logging::levels();
    assert_eq!(level, Level::Info);
    assert_eq!(categories["Physics"], Level::Debug);
}

#[test]
fn a_wrong_option_fails_with_a_message() {
    for (arguments, problem) in [
        ("--headless", "--headless"),
        ("--framse 3", "'--frames'"),
        ("--scene sandbox", ".json"),
        ("--frames", "--frames <N>"),
        ("--frames abc", "invalid digit"),
        ("--frames -1", "-1"),
        ("--width 0", "0"),
        ("--seed 0x", "empty"),
        ("--host 70000", "70000"),
        ("--host 7777 --join localhost", "cannot be used with"),
        ("--server 7777 --host 7777", "cannot be used with"),
        ("--server 7777 --window", "cannot be used with"),
        ("--log-level loud", "'loud'"),
    ] {
        let message = try_parse(arguments).unwrap_err();
        assert!(message.contains(problem), "{arguments}: {message}");
    }
    let maximized = parse("--maximized").runtime_config(None, Headless);
    assert!(maximized.unwrap_err().message.contains("--window"));
}

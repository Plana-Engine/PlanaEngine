//! An engine with content of its own.

use std::path::Path;

use plana_agent::{EditSource, EditorCommands};
use plana_core::asset_path::SCENE_SUFFIX;
use plana_core::error::{ErrorCode, Result};
use plana_core::files::Files as _;
use plana_core::json::Json;
use plana_core::logging::{self, History};
use plana_core::scene_files::write_scene;
use plana_gameplay::game::Game;
use plana_platform::file_system::{Access, FileSystem};
use plana_platform::platform::{PlatformConfig, PlatformMode};
use plana_playtest::game_config;
use plana_rhi::can_tests_draw;
use plana_runtime::config::{GraphicsMode, RuntimeConfig};
use plana_runtime::runtime::Runtime;
use tempfile::TempDir;

pub struct TestEngine {
    pub commands: EditorCommands,
    pub folder: TempDir,
}

impl TestEngine {
    pub fn new() -> Self {
        Self::with(|_| {})
    }

    /// `change` can write into the folder of the config before the engine starts.
    pub fn with(change: impl FnOnce(&mut RuntimeConfig)) -> Self {
        let folder = tempfile::tempdir().expect("a temporary folder");
        let mut config = RuntimeConfig {
            platform: PlatformConfig {
                mode: PlatformMode::Headless,
                ..PlatformConfig::default()
            },
            ..RuntimeConfig::default()
        };
        config.files.content_root = Some(folder.path().join("content"));
        config.files.save_folder = Some(folder.path().join("save"));
        config.files.capture_folder = Some(folder.path().join("capture"));
        change(&mut config);
        Self::start(config, None, folder)
    }

    /// The real content and first scene of a game of this repository, after the tick in which its player joins.
    pub fn playing(game: Box<dyn Game>, change: impl FnOnce(&mut RuntimeConfig)) -> Self {
        let folder = tempfile::tempdir().expect("a temporary folder");
        let mut config = game_config(game.name(), folder.path());
        change(&mut config);
        let mut engine = Self::start(config, Some(game), folder);
        engine.commands.step_frame().expect("a frame runs");
        engine
    }

    /// Draws pictures of this size of a scene of a game with these files. `None` on a machine that cannot draw.
    pub fn drawing(files: &[(&str, String)], scene: &str, size: (u32, u32)) -> Option<Self> {
        if !can_tests_draw() {
            return None;
        }
        let folder = tempfile::tempdir().expect("a temporary folder");
        let mut config = game_config("third_person_sample", folder.path());
        let game = folder.path().join("game");
        let mut content = FileSystem::default();
        content.mount_folder("game", &game, 0, Access::ReadWrite);
        for (path, text) in files {
            let path = format!("game://{path}");
            if path.ends_with(SCENE_SUFFIX) {
                let scene = Json::parse(text.as_bytes()).unwrap();
                write_scene(&content, &path, &scene).unwrap();
            } else {
                content.write(&path, text).unwrap();
            }
        }
        let target = Path::new(env!("CARGO_TARGET_TMPDIR"));
        config.files.executable_folder = target.with_file_name("debug");
        config.files.game_content_root = Some(game);
        config.scene = Some(scene.to_owned());
        config.platform.window.width = size.0;
        config.platform.window.height = size.1;
        config.graphics.mode = GraphicsMode::Required;
        config.graphics.validation = true;
        config.graphics.cache_folder = Some(target.join("graphics_cache"));
        Some(Self::start(config, None, folder))
    }

    fn start(config: RuntimeConfig, game: Option<Box<dyn Game>>, folder: TempDir) -> Self {
        logging::start();
        logging::set_console(false);
        let history = History::new(History::DEFAULT_CAPACITY);
        let runtime = Runtime::new(config, game).expect("the engine starts");
        Self {
            commands: EditorCommands::new(runtime, history),
            folder,
        }
    }

    pub fn call(&mut self, name: &str, params: Json) -> Result<Json> {
        self.commands
            .invoke(name, &params, &EditSource::agent("test"))
    }
}

#[test]
fn quitting_ends_the_frames_and_the_waiting() {
    let mut engine = TestEngine::new();
    engine.call("engine_quit", Json::object()).unwrap();
    assert!(engine.commands.is_quit_requested());
    engine.commands.run().unwrap();
    engine.commands.serve_until_quit();
}

#[test]
fn a_rebuild_needs_the_ai_chat_that_carries_it_out() {
    use plana_agent::editor_commands::RebuildRestart;
    use plana_core::json_object;

    let mut engine = TestEngine::new();
    let refused = engine
        .call("engine_rebuild_restart", Json::object())
        .unwrap_err();
    assert_eq!(refused.code, ErrorCode::Refused);
    assert!(refused.message.contains("AI chat"), "{refused}");
    assert_eq!(engine.commands.requested_rebuild_restart(), None);

    engine.commands.take_rebuild_restarts(true);
    let answer = engine
        .call("engine_rebuild_restart", Json::object())
        .unwrap();
    assert_eq!(answer["restart_scheduled"].as_bool(), Some(true));
    let taken = engine.commands.requested_rebuild_restart();
    assert_eq!(taken, Some(RebuildRestart::GoOn));
    assert_eq!(engine.commands.requested_rebuild_restart(), None);

    let fresh = json_object! { "fresh": true };
    engine.call("engine_rebuild_restart", fresh).unwrap();
    engine.commands.take_rebuild_restarts(false);
    assert_eq!(engine.commands.requested_rebuild_restart(), None);
}

#[test]
fn an_unknown_command_names_the_near_ones() {
    let mut engine = TestEngine::new();
    let error = engine.call("log_reed", Json::object()).unwrap_err();
    assert_eq!(error.code, ErrorCode::NotFound);
    assert!(error.message.contains("log_read"), "{error}");
    assert!(!error.message.contains("engine_quit"), "{error}");
    let error = engine.call("quit", Json::object()).unwrap_err();
    assert!(error.message.contains("engine_quit"), "{error}");
}

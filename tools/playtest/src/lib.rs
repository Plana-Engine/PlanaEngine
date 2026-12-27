//! Plays a game of this repository without a window, for its tests: with the real content, input as a player gives it
//! and a save folder of its own.

pub mod multiplayer;
pub mod system_order;

use std::ops::{Deref, DerefMut};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;

use plana_cooker::gltf_cook::{GltfCookOptions, cook_gltf_file};
use plana_core::error::Result;
use plana_core::math::{Quat, Vec2, WorldPosition};
use plana_gameplay::game::Game;
use plana_physics::requests::TeleportRequest;
use plana_platform::input::{InputFrame, KeyCode, Keys};
use plana_platform::platform::{PlatformConfig, PlatformMode};
use plana_runtime::config::{GraphicsMode, RuntimeConfig};
use plana_runtime::runtime::Runtime;
use plana_world::Component;
use plana_world::components::Transform;
use plana_world::entity::EntityId;
use tempfile::TempDir;

fn repository() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../..")
}

/// The characters that move in every sample. What only shows or sounds is not cooked: nothing here is drawn or heard.
fn cook_characters() {
    static COOKED: OnceLock<()> = OnceLock::new();
    COOKED.get_or_init(|| {
        let content = repository().join("content");
        for model in ["ual_mannequin", "mpfb2_human"] {
            let file = format!("models/{model}/{model}.glb");
            let options = GltfCookOptions {
                key: format!("engine://{file}"),
                ..GltfCookOptions::default()
            };
            cook_gltf_file(&content.join(file), &content.join("cooked"), &options)
                .expect("the content of the engine cooks");
        }
    });
}

/// The first scene of a game of this repository, with `outputs` as the folder for what it writes.
pub fn game_config(game: &str, outputs: &Path) -> RuntimeConfig {
    cook_characters();
    let mut config = RuntimeConfig {
        platform: PlatformConfig {
            mode: PlatformMode::Headless,
            ..PlatformConfig::default()
        },
        scene: Some(format!("game://scenes/{game}.scene.json")),
        hot_reload: false,
        ..RuntimeConfig::default()
    };
    config.files.content_root = Some(repository().join("content"));
    config.files.game_content_root = Some(repository().join("games").join(game).join("content"));
    config.files.save_folder = Some(outputs.join("save"));
    config.files.capture_folder = Some(outputs.join("capture"));
    config
}

/// What a player holds during a tick.
#[derive(Clone, Copy, Debug, Default)]
pub struct Held<'a> {
    /// Up is forward.
    pub stick: Vec2,
    pub look_delta: Vec2,
    pub keys: &'a [KeyCode],
}

impl Held<'_> {
    pub const NOTHING: Held<'static> = Held {
        stick: Vec2::ZERO,
        look_delta: Vec2::ZERO,
        keys: &[],
    };
    pub const FORWARD: Held<'static> = Held {
        stick: Vec2::new(0.0, 1.0),
        ..Self::NOTHING
    };
}

pub struct Playtest {
    runtime: Runtime,
    held_keys: Keys,
    pub saves: TempDir,
}

impl Deref for Playtest {
    type Target = Runtime;
    fn deref(&self) -> &Runtime {
        &self.runtime
    }
}
impl DerefMut for Playtest {
    fn deref_mut(&mut self) -> &mut Runtime {
        &mut self.runtime
    }
}

impl Playtest {
    /// The first scene of the game after the tick in which its player joins.
    pub fn new(game: Box<dyn Game>) -> Self {
        let mut play = Self::before_first_tick(game, |_| {});
        play.ticks(1);
        play
    }

    pub fn before_first_tick(game: Box<dyn Game>, change: impl FnOnce(&mut RuntimeConfig)) -> Self {
        Self::start(game, change).expect("the game starts")
    }

    /// Before the first tick, with small pictures. `None` on a machine that cannot draw.
    pub fn with_pictures(game: Box<dyn Game>) -> Option<Self> {
        Self::start(game, |config| {
            config.files.executable_folder = repository().join("target/debug");
            config.graphics.mode = GraphicsMode::Required;
            config.platform.window.width = 160;
            config.platform.window.height = 120;
        })
        .inspect_err(|error| println!("SKIP: {error}"))
        .ok()
    }

    fn start(game: Box<dyn Game>, change: impl FnOnce(&mut RuntimeConfig)) -> Result<Self> {
        let saves = tempfile::tempdir().expect("a folder for saves");
        let mut config = game_config(game.name(), saves.path());
        change(&mut config);
        Ok(Self {
            runtime: Runtime::new(config, Some(game))?,
            held_keys: Keys::default(),
            saves,
        })
    }

    /// What is wrong with the JSON files of the game and the engine. That a part of a model is not cooked is no fault of
    /// a file: only the characters are cooked here.
    pub fn wrong_content(&self) -> Vec<String> {
        let is_part_of_model = |path: &str| {
            let model = path.rsplit_once('/').map(|(model, _)| model);
            model.is_some_and(|model| self.files().exists(model))
        };
        let names_only_parts_of_models = |message: &str| {
            let missing = message.strip_prefix("no such file or cooked asset");
            let mut paths = missing
                .into_iter()
                .flat_map(|list| list.split('\'').skip(1).step_by(2));
            missing.is_some() && paths.all(is_part_of_model)
        };
        let problems = self.check_content().problems.into_iter();
        problems
            .filter(|problem| !names_only_parts_of_models(&problem.message))
            .map(|problem| format!("{}: {}", problem.path, problem.message))
            .collect()
    }

    pub fn ticks(&mut self, count: u64) {
        self.hold(count, Held::NOTHING);
    }

    pub fn hold(&mut self, ticks: u64, held: Held) {
        for _ in 0..ticks {
            let down_before = self.held_keys.down;
            self.held_keys = Keys::default();
            for &key in held.keys {
                self.held_keys.down.insert(key);
            }
            self.held_keys.add_changes_since(down_before);
            let input = InputFrame {
                injected_move: held.stick,
                look_delta: held.look_delta,
                keys: self.held_keys,
                injected: true,
                ..InputFrame::default()
            };
            self.runtime.platform().inject_input(input);
            assert_eq!(self.runtime.step_frames(1).expect("a tick runs"), 1);
        }
    }

    pub fn find(&self, name: &str) -> Option<EntityId> {
        self.world.find_by_name(name)
    }
    pub fn named(&self, name: &str) -> EntityId {
        self.find(name)
            .unwrap_or_else(|| panic!("the world has no '{name}'"))
    }
    pub fn get<T: Component>(&self, entity: EntityId) -> &T {
        self.world.expect::<T>(entity)
    }
    pub fn position(&self, entity: EntityId) -> WorldPosition {
        self.get::<Transform>(entity).position
    }
    pub fn teleport(&mut self, entity: EntityId, position: WorldPosition, rotation: Quat) {
        let target = self.world.entities().make_ref(entity);
        self.world.send_request(TeleportRequest {
            target,
            position,
            rotation,
        });
    }
}

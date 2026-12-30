//! Plays a game of this repository without a window, for its tests: with the real content, input as a player gives it
//! and a save folder of its own.

pub mod drawn;
mod logged_errors;
pub mod multiplayer;
pub mod pictures;
pub mod replays;
pub mod system_order;

use std::ops::{Deref, DerefMut};
use std::path::{Path, PathBuf};
use std::rc::Rc;
use std::sync::OnceLock;

use plana_asset::source_files::{TERRAIN_SUFFIX, WATER_FLOW_SUFFIX, has_suffix};
use plana_cooker::gltf_cook::{GltfCookOptions, cook_gltf_file};
use plana_cooker::terrain::cook_terrain_file;
use plana_cooker::video::{cook_video_file, is_video_extension};
use plana_cooker::water_flow::cook_water_flow_file;
use plana_core::error::Result;
use plana_core::files::Files;
use plana_core::input::{InputFrame, KeyCode, Keys};
use plana_core::json::Json;
use plana_core::math::{Quat, Vec2, WorldPosition};
use plana_gameplay::game::Game;
use plana_gameplay::ui::UiActionNames;
use plana_physics::requests::TeleportRequest;
use plana_platform::disk::read_file;
use plana_platform::known_games::find_project_file;
use plana_platform::platform::{PlatformConfig, PlatformMode};
use plana_rhi::can_tests_draw;
use plana_runtime::config::{GraphicsMode, RuntimeConfig};
use plana_runtime::runtime::Runtime;
use plana_ui::components::{NodeRuntime, TextRuntime};
use plana_ui::{UiWorld, UiWorldConfig};
use plana_world::Component;
use plana_world::components::Transform;
use plana_world::entity::EntityId;
use rayon::ThreadPoolBuilder;
use tempfile::TempDir;

use crate::logged_errors::LoggedErrors;

/// The one that holds the program: a copied checkout plays its own games.
fn repository() -> PathBuf {
    let program = std::env::current_exe().unwrap_or_default();
    let mut folders = program.ancestors();
    let own = folders.find(|folder| folder.join("engine/content").is_dir());
    own.map_or_else(
        || Path::new(env!("CARGO_MANIFEST_DIR")).join("../.."),
        Path::to_owned,
    )
}

fn cook_file(content: &Path, scheme: &str, file: &str) -> Result<()> {
    let (source, output) = (content.join(file), content.join("cooked"));
    let key = format!("{scheme}{file}");
    if has_suffix(file, WATER_FLOW_SUFFIX) {
        cook_water_flow_file(&source, &output, Some(&key), false)?;
        return Ok(());
    }
    if has_suffix(file, TERRAIN_SUFFIX) {
        cook_terrain_file(&source, &output, Some(&key), false)?;
        return Ok(());
    }
    let extension = file.rfind('.').map_or("", |dot| &file[dot..]);
    if is_video_extension(extension) {
        cook_video_file(&source, &output, Some(&key), false)?;
        return Ok(());
    }
    let options = GltfCookOptions {
        key: Some(key),
        ..GltfCookOptions::default()
    };
    cook_gltf_file(&source, &output, &options)?;
    Ok(())
}

/// On every core, also where `RAYON_NUM_THREADS` keeps the engine to one: minutes of work that no test looks at.
fn cook_on_every_core<R: Send>(cook: impl FnOnce() -> R + Send) -> R {
    let threads = std::thread::available_parallelism().map_or(1, usize::from);
    let pool = ThreadPoolBuilder::new().num_threads(threads).build();
    pool.expect("threads to cook on").install(cook)
}

fn cook_files(content: &Path, scheme: &str, files: &[&str]) {
    cook_on_every_core(|| {
        for file in files {
            cook_file(content, scheme, file)
                .unwrap_or_else(|error| panic!("'{file}' does not cook: {error}"));
        }
    });
}

/// The characters that move in every sample. What only shows or sounds is not cooked: nothing here is drawn or heard.
fn cook_characters() {
    static COOKED: OnceLock<()> = OnceLock::new();
    COOKED.get_or_init(|| {
        let files = [
            "models/ual_mannequin/ual_mannequin.glb",
            "models/mpfb2_human/mpfb2_human.glb",
        ];
        cook_files(&repository().join("engine/content"), "engine://", &files);
    });
}

/// The characters, colliders, terrains, rivers and videos that a game brings itself; a river after its terrain. Call it once, before the
/// first `Playtest`.
pub fn cook_files_of(game: &str, files: &[&str]) {
    let content = repository().join("samples").join(game).join("content");
    cook_files(&content, "game://", files);
}

/// The first scene of a game of this repository, with `outputs` as the folder for what it writes.
pub fn game_config(game: &str, outputs: &Path) -> RuntimeConfig {
    cook_characters();
    let folder = repository().join("samples").join(game);
    let project = find_project_file(&folder)
        .and_then(|file| read_file(&file))
        .ok()
        .and_then(|text| Json::parse(&text).ok())
        .expect("the game has a .plana file");
    let mut config = RuntimeConfig {
        platform: PlatformConfig {
            mode: PlatformMode::Headless,
            ..PlatformConfig::default()
        },
        scene: Some(project.str_or("default_scene", "").into()),
        hot_reload: false,
        ..RuntimeConfig::default()
    };
    config.files.content_root = Some(repository().join("engine/content"));
    config.files.game_content_root = Some(folder.join("content"));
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
    /// In pixels of the window, for games that point at things.
    pub pointer: Option<Vec2>,
    pub keys: &'a [KeyCode],
}

impl Held<'_> {
    pub const NOTHING: Held<'static> = Held {
        stick: Vec2::ZERO,
        look_delta: Vec2::ZERO,
        pointer: None,
        keys: &[],
    };
    pub const FORWARD: Held<'static> = Held {
        stick: Vec2::new(0.0, 1.0),
        ..Self::NOTHING
    };
}

/// A test fails when the engine logs an error in it.
pub struct Playtest {
    runtime: Runtime,
    errors: LoggedErrors,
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

    /// Before the first tick. `None` on a machine that cannot draw.
    pub fn with_pictures(game: Box<dyn Game>, (width, height): (u32, u32)) -> Option<Self> {
        if !can_tests_draw() {
            return None;
        }
        let play = Self::start(game, |config| {
            config.files.executable_folder = repository().join("target/debug");
            config.graphics.mode = GraphicsMode::Required;
            config.platform.window.width = width;
            config.platform.window.height = height;
        });
        Some(play.expect("the game starts"))
    }

    fn start(game: Box<dyn Game>, change: impl FnOnce(&mut RuntimeConfig)) -> Result<Self> {
        let errors = LoggedErrors::of_this_thread();
        let saves = tempfile::tempdir().expect("a folder for saves");
        let mut config = game_config(game.name(), saves.path());
        change(&mut config);
        let runtime = Runtime::new(config, Some(game)).inspect_err(|_| errors.forget())?;
        Ok(Self {
            runtime,
            errors,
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
            self.hold_for_frame(held);
        }
    }

    pub fn hold_for_frame(&mut self, held: Held) {
        let down_before = self.held_keys.down;
        self.held_keys = Keys::default();
        for &key in held.keys {
            self.held_keys.down.insert(key);
        }
        self.held_keys.add_changes_since(down_before);
        let input = InputFrame {
            injected_left_stick: held.stick,
            look_delta: held.look_delta,
            pointer_position: held.pointer,
            keys: self.held_keys,
            injected: true,
            ..InputFrame::default()
        };
        self.runtime.platform().inject_input(input);
        assert_eq!(self.runtime.step_frames(1).expect("a frame runs"), 1);
        self.errors.assert_none();
    }

    /// Reads every open screen as the game would show it: its styles, texts, actions and what it binds. A screen that
    /// is closed can open in this level too, so every ViewModel is made.
    pub fn check_open_screens(&self) -> Result<()> {
        self.world.check_view_models();
        let files: Rc<dyn Files> = Rc::new(self.files().clone());
        let mut ui = UiWorld::new(UiWorldConfig::new(files))?;
        if let Some(problem) = ui.load_styles()?.into_iter().next() {
            return Err(problem);
        }
        if let Some(actions) = self.world.resource::<UiActionNames>() {
            ui.set_actions(actions.infos());
        }
        for path in self.open_screens() {
            let file = self.files().read_json(path)?;
            ui.check_screen(path, &file, Some(&self.world))?;
        }
        Ok(())
    }

    fn ui_node<T: Component>(&self, name: &str) -> &T {
        let ui = self.ui().world();
        ui.expect(ui.find_by_name(name).unwrap())
    }
    pub fn shown_text(&self, name: &str) -> &str {
        &self.ui_node::<TextRuntime>(name).string
    }
    pub fn is_ui_shown(&self, name: &str) -> bool {
        self.ui_node::<NodeRuntime>(name).shown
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

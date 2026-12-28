//! Scenes of the engine and of games that are drawn, on a machine with a graphics card or a driver that draws in
//! software.

use std::ops::{Deref, DerefMut};
use std::path::Path;
use std::sync::{Arc, Mutex, PoisonError};

use log::Level;
use plana_cooker::app;
use plana_core::json::Json;
use plana_core::logging::{self, Listening};
use plana_core::reflect::FieldFilter;
use plana_gameplay::game::Game;
use plana_platform::platform::{PlatformConfig, PlatformMode};
use plana_render::Picture;
use plana_rhi::find_shader_compiler;
use plana_runtime::config::{GraphicsMode, HeadlessClock, RuntimeConfig};
use plana_runtime::runtime::Runtime;
use plana_world::entity::EntityId;
use tempfile::TempDir;

use crate::repository;

/// The whole content: `content` or `games/<name>/content`.
fn cook(folder: &str) {
    static COOKED: Mutex<Vec<String>> = Mutex::new(Vec::new());
    let mut cooked = COOKED.lock().unwrap_or_else(PoisonError::into_inner);
    if cooked.iter().any(|done| done == folder) {
        return;
    }
    let content = repository().join(folder).to_string_lossy().into_owned();
    let failures = app::run(&["--content".to_owned(), content]);
    assert_eq!(failures, 0, "{folder} cooks");
    cooked.push(folder.to_owned());
}

/// An engine that draws a scene. The test fails when anything went wrong on the graphics card.
pub struct DrawnScene {
    runtime: Runtime,
    errors: Arc<Mutex<Vec<String>>>,
    _listening: Listening,
    _outputs: TempDir,
}

impl Deref for DrawnScene {
    type Target = Runtime;
    fn deref(&self) -> &Runtime {
        &self.runtime
    }
}
impl DerefMut for DrawnScene {
    fn deref_mut(&mut self) -> &mut Runtime {
        &mut self.runtime
    }
}

impl Drop for DrawnScene {
    fn drop(&mut self) {
        let errors =
            std::mem::take(&mut *self.errors.lock().unwrap_or_else(PoisonError::into_inner));
        if !std::thread::panicking() {
            assert!(errors.is_empty(), "{errors:#?}");
        }
    }
}

impl DrawnScene {
    /// Without a game; `game://` is the folder `content` of this crate. `None` on a machine that cannot draw.
    pub fn open(scene: &str, size: (u32, u32)) -> Option<Self> {
        Self::open_in(
            &Path::new(env!("CARGO_MANIFEST_DIR")).join("content"),
            scene,
            size,
        )
    }

    /// Without a game.
    pub fn open_in(game_content: &Path, scene: &str, size: (u32, u32)) -> Option<Self> {
        Self::open_with(None, game_content, scene, size, 1.0 / 60.0)
    }

    /// `name` is the folder of the game in `games`. From frame to frame a tenth of a second goes by.
    pub fn of_game(game: Box<dyn Game>, name: &str, scene: &str, size: (u32, u32)) -> Option<Self> {
        find_shader_compiler()?;
        let content = format!("games/{name}/content");
        cook(&content);
        Self::open_with(Some(game), &repository().join(content), scene, size, 0.1)
    }

    fn open_with(
        game: Option<Box<dyn Game>>,
        game_content: &Path,
        scene: &str,
        (width, height): (u32, u32),
        frame_sec: f64,
    ) -> Option<Self> {
        if find_shader_compiler().is_none() {
            println!("SKIP: the Slang compiler is not here");
            return None;
        }
        cook("engine/content");
        logging::start();
        let errors = Arc::new(Mutex::new(Vec::new()));
        let kept = errors.clone();
        let listening = logging::listen(move |message| {
            if message.level == Level::Error {
                let mut kept = kept.lock().unwrap_or_else(PoisonError::into_inner);
                kept.push(message.text.to_owned());
            }
        });
        let outputs = tempfile::tempdir().expect("a folder for what the engine writes");
        let mut config = RuntimeConfig {
            platform: PlatformConfig {
                mode: PlatformMode::Headless,
                ..PlatformConfig::default()
            },
            scene: Some(scene.to_owned()),
            hot_reload: false,
            headless_clock: HeadlessClock::FrameSec(frame_sec),
            ..RuntimeConfig::default()
        };
        config.platform.window.width = width;
        config.platform.window.height = height;
        config.files.executable_folder = repository().join("target/debug");
        config.files.content_root = Some(repository().join("engine/content"));
        config.files.game_content_root = Some(game_content.to_owned());
        config.files.save_folder = Some(outputs.path().join("save"));
        config.files.capture_folder = Some(outputs.path().join("capture"));
        config.graphics.mode = GraphicsMode::Required;
        config.graphics.validation = true;
        config.graphics.cache_folder = Some(repository().join("target/tmp/graphics_cache"));
        let runtime = Runtime::new(config, game)
            .inspect_err(|error| println!("SKIP: {error}"))
            .ok()?;
        Some(Self {
            runtime,
            errors,
            _listening: listening,
            _outputs: outputs,
        })
    }

    pub fn frames(&mut self, count: u64) {
        assert_eq!(self.step_frames(count).expect("the frames run"), count);
    }

    /// The world as it is now, as the next frame.
    pub fn draw(&mut self) -> Picture {
        self.draw_picture(true).expect("the scene is drawn")
    }

    /// The scene `count` frames after `begin`, which gets it as it starts. It was played as long before and is loaded again, so that all that it
    /// shows is there. How long that took leaves no trace in the picture, as time stands still meanwhile.
    pub fn draw_after_frames(&mut self, count: u64, begin: impl Fn(&mut Runtime)) -> Picture {
        self.load_with_time_standing();
        begin(self);
        self.frames(count);
        self.load_with_time_standing();
        let path = self.scene_path().expect("it shows a scene").to_owned();
        self.load_scene(&path).expect("the scene loads again");
        begin(self);
        self.frames(count);
        self.draw()
    }

    fn load_with_time_standing(&mut self) {
        self.set_paused(true);
        while !self.is_picture_ready() {
            self.frames(1);
        }
        self.set_paused(false);
    }

    /// Adds an entity with these components.
    pub fn add(&mut self, name: &str, components: &Json) -> EntityId {
        let entity = self.world.spawn(name);
        self.change(name, components);
        entity
    }

    pub fn named(&self, name: &str) -> EntityId {
        let entity = self.world.find_by_name(name);
        entity.unwrap_or_else(|| panic!("the world has no '{name}'"))
    }

    /// Sets these fields of an entity's components, and adds the components that it lacks.
    pub fn change(&mut self, name: &str, components: &Json) {
        let entity = self.named(name);
        self.world
            .patch_components_json(entity, components, FieldFilter::All)
            .unwrap_or_else(|error| panic!("{name}: {error}"));
    }

    pub fn change_rendering(&mut self, values: &Json) {
        self.patch_tuning("render", values)
            .expect("the tuning has these values");
    }
}

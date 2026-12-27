//! Scenes of the engine and of games that are drawn, on a machine with a graphics card or a driver that draws in
//! software.

use std::ops::{Deref, DerefMut};
use std::path::Path;
use std::sync::{Arc, Mutex, Once, PoisonError};

use log::Level;
use plana_cooker::app;
use plana_core::json::Json;
use plana_core::logging::{self, Listening};
use plana_core::reflect::FieldFilter;
use plana_platform::platform::{PlatformConfig, PlatformMode};
use plana_render::Picture;
use plana_rhi::find_shader_compiler;
use plana_runtime::config::{GraphicsMode, HeadlessClock, RuntimeConfig};
use plana_runtime::runtime::Runtime;
use plana_world::entity::EntityId;
use tempfile::TempDir;

use crate::repository;

/// What the look-dev scenes and the scenes of the tests show.
const MODELS_AND_SKIES: [&str; 6] = [
    "models/vroid_sample_a/vroid_sample_a.vrm",
    "models/mpfb2_human/mpfb2_human.glb",
    "models/lookdev_kit/lookdev_kit.gltf",
    "models/toon_test_kit/toon_test_kit.gltf",
    "models/pbr_material_kit/pbr_material_kit.gltf",
    "skies/rural_asphalt_road_1k/rural_asphalt_road_1k.hdr",
];

fn cook_models_and_skies() {
    static COOKED: Once = Once::new();
    COOKED.call_once(|| {
        let content = repository().join("content");
        for file in MODELS_AND_SKIES {
            let args = [
                "--input".to_owned(),
                content.join(file).to_string_lossy().into_owned(),
                "--output".to_owned(),
                content.join("cooked").to_string_lossy().into_owned(),
                "--prefix".to_owned(),
                format!("engine://{file}"),
            ];
            assert_eq!(app::run(&args), 0, "{file} cooks");
        }
    });
}

/// An engine without a game that draws a scene. The test fails when anything went wrong on the graphics card.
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
    /// `game://` is the folder `content` of this crate. `None` on a machine that cannot draw.
    pub fn open(scene: &str, size: (u32, u32)) -> Option<Self> {
        Self::open_in(
            &Path::new(env!("CARGO_MANIFEST_DIR")).join("content"),
            scene,
            size,
        )
    }

    pub fn open_in(game_content: &Path, scene: &str, (width, height): (u32, u32)) -> Option<Self> {
        if find_shader_compiler().is_none() {
            println!("SKIP: the Slang compiler is not here");
            return None;
        }
        cook_models_and_skies();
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
            headless_clock: HeadlessClock::FrameSec(1.0 / 60.0),
            ..RuntimeConfig::default()
        };
        config.platform.window.width = width;
        config.platform.window.height = height;
        config.files.executable_folder = repository().join("target/debug");
        config.files.content_root = Some(repository().join("content"));
        config.files.game_content_root = Some(game_content.to_owned());
        config.files.save_folder = Some(outputs.path().join("save"));
        config.files.capture_folder = Some(outputs.path().join("capture"));
        config.graphics.mode = GraphicsMode::Required;
        config.graphics.validation = true;
        config.graphics.cache_folder = Some(repository().join("target/tmp/graphics_cache"));
        let runtime = Runtime::new(config, None)
            .inspect_err(|error| println!("SKIP: {error}"))
            .ok()?;
        Some(Self {
            runtime,
            errors,
            _listening: listening,
            _outputs: outputs,
        })
    }

    pub fn ticks(&mut self, count: u64) {
        assert_eq!(self.step_frames(count).expect("the frames run"), count);
    }

    /// The world as it is now, as the next frame.
    pub fn draw(&mut self) -> Picture {
        self.draw_picture(true).expect("the scene is drawn")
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

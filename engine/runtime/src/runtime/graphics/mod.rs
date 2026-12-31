//! Draws the world: into the window every frame, and into pictures that tools ask for.

mod captures;
mod drawing_costs;
mod render_thread;
mod ui_textures;

use std::collections::BTreeSet;
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::time::{Duration, Instant};

use log::{info, warn};
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::files::Files;
use plana_core::json::Json;
use plana_core::ui_draw::UiDrawList;
use plana_platform::file_system::{FileSystem, user_data_folder};
use plana_platform::platform::Platform;
use plana_render::camera::Camera as RenderCamera;
use plana_render::scene::RenderScene;
use plana_render::{GpuAssetCounts, Picture, Renderer};
use plana_render_extract::{FrameRequest, HistoryUse, ParticleInstances, RenderExtractor};
use plana_rhi::{
    Gpu, GpuConfig, GpuTimes, ShaderCompiler, ShaderSource, WindowSurface, find_shader_compiler,
};
use plana_ui::UiWorld;
use plana_world::entity::EntityId;

use self::render_thread::{PictureOrder, RenderThread};
use super::Runtime;
use super::frame::FrameSpan;
use crate::config::{GraphicsMode, RuntimeConfig};

pub(super) use self::captures::RunningRecording;
pub use self::captures::{FrameRecording, PictureSink};
pub use self::drawing_costs::{DrawingCost, DrawingCosts, DrawnKind, DrawnThing, GroupCost};
pub(super) use self::ui_textures::{LETTERS, UiTextures};
pub use self::ui_textures::{TOOL_LETTERS, UiImages};

/// The renderer, and the window it shows its pictures in.
pub(super) struct Graphics {
    thread: RenderThread,
    /// The thread has it while it draws.
    window: Option<WindowSurface>,
    /// Since the graphics card was opened.
    pictures: u64,
    last_camera: Option<RenderCamera>,
    /// What the tools draw over the window in this frame, with the game in it.
    tools: Option<Arc<UiDrawList>>,
    outlined: BTreeSet<u64>,
    /// The `scene_generation` that the assets on the graphics card belong to.
    scene_generation: u64,
}

/// The card is gone, and its driver may still be starting again.
pub(super) struct LostGraphics {
    give_up_at: Instant,
    next_try: Instant,
}

const SHADER_FOLDER: &str = "shader://";
const ANY_SHADER: &str = "shader://PbrLit.slang";
const ANY_COOKED_SHADER: &str = "shader://cooked/PbrLit.spv";

fn cache_folder_or_default(folder: Option<&Path>) -> PathBuf {
    folder
        .map(Path::to_owned)
        .or_else(|| user_data_folder("plana"))
        .unwrap_or_else(std::env::temp_dir)
}

/// With the Slang files beside the engine, as on the machine of a developer.
pub(crate) fn find_shader_compiler_of(
    files: &FileSystem,
    cache_folder: Option<&Path>,
) -> Result<ShaderCompiler> {
    let missing = |what: &str| Error::not_found(what.to_owned());
    let source = files.find_loose_file(ANY_SHADER);
    let folder = source.as_deref().and_then(Path::parent);
    let folder =
        folder.ok_or_else(|| missing("there are neither shaders nor cooked shaders here"))?;
    let program = find_shader_compiler().ok_or_else(|| {
        missing("the Slang compiler is not here; PLANA_SLANG_DIR can name its folder")
    })?;
    Ok(ShaderCompiler {
        program,
        shader_folder: folder.to_owned(),
        cache_folder: cache_folder_or_default(cache_folder).join("shader_cache"),
    })
}

/// Cooked shaders are for where the compiler or the Slang files are missing.
fn find_shaders(files: &Arc<FileSystem>, cache_folder: Option<&Path>) -> Result<ShaderSource> {
    let compiler = find_shader_compiler_of(files, cache_folder);
    if compiler.is_err() && files.exists(ANY_COOKED_SHADER) {
        let files = files.clone();
        let read = move |name: &str| files.read(&format!("shader://cooked/{name}"));
        return Ok(ShaderSource::Cooked(Box::new(read)));
    }
    compiler.map(ShaderSource::Compiler)
}

impl Graphics {
    /// The next scene may stand where the last one stood.
    pub fn forget_light_of_last_scene(&mut self) {
        self.thread.renderer_mut().forget_light_probes();
    }

    fn open(config: &RuntimeConfig, files: &Arc<FileSystem>, platform: &Platform) -> Result<Self> {
        let cache_folder = config.graphics.cache_folder.as_deref();
        let gpu = GpuConfig {
            validation: config.graphics.validation,
            shaders: find_shaders(files, cache_folder)?,
            pipeline_cache_file: Some(
                cache_folder_or_default(cache_folder).join("gpu_pipelines.cache"),
            ),
        };
        let (gpu, window) = match platform.drawable_window() {
            Some(window) => {
                let (gpu, surface) = Gpu::open_for_window(gpu, window, config.graphics.vsync)?;
                (gpu, Some(surface))
            }
            None => (Gpu::open(gpu)?, None),
        };
        let mut renderer = Renderer::new(gpu)?;
        if config.graphics.mode == GraphicsMode::Required {
            renderer.finish_passes(&**files)?;
        }
        Ok(Self {
            thread: RenderThread::start(renderer)?,
            window,
            pictures: 0,
            last_camera: None,
            tools: None,
            outlined: BTreeSet::new(),
            scene_generation: 0,
        })
    }

    /// `None` where the engine runs without pictures.
    pub fn start(
        config: &RuntimeConfig,
        files: &Arc<FileSystem>,
        platform: &Platform,
    ) -> Result<Option<Self>> {
        let is_required = match config.graphics.mode {
            GraphicsMode::Off => return Ok(None),
            GraphicsMode::InWindow if !config.has_window() => return Ok(None),
            GraphicsMode::InWindow => false,
            GraphicsMode::Required => true,
        };
        match Self::open(config, files, platform) {
            Ok(graphics) => Ok(Some(graphics)),
            Err(error) if is_required => Err(error.context("the renderer did not start")),
            Err(error) => {
                warn!("The engine goes on without pictures: {}", error.message);
                Ok(None)
            }
        }
    }
}

impl Runtime {
    /// Fails when there is nothing to draw with.
    pub fn require_graphics(&self) -> Result<()> {
        self.graphics
            .as_ref()
            .map(|_| ())
            .ok_or_else(captures::no_renderer)
    }
    pub fn has_graphics(&self) -> bool {
        self.graphics.is_some()
    }

    /// `None` without a renderer.
    pub fn gpu_asset_counts(&self) -> Option<GpuAssetCounts> {
        let graphics = self.graphics.as_ref()?;
        Some(graphics.thread.renderer().asset_counts())
    }

    /// Whether there is a last picture.
    pub(super) fn has_drawn(&self) -> bool {
        let graphics = self.graphics.as_ref();
        graphics.is_some_and(|graphics| graphics.pictures > 0)
    }

    /// The last picture shows all that it should: the renderer has its shaders, and every asset in view is loaded.
    /// Always so without a renderer.
    pub fn is_picture_ready(&self) -> bool {
        self.graphics.as_ref().is_none_or(|graphics| {
            graphics.scene_generation == self.scene.generation
                && !graphics.thread.renderer().has_assets_left()
        })
    }

    /// How long the graphics card worked on the newest frame it has finished, and on its parts. `None` without a
    /// renderer.
    pub fn gpu_times(&self) -> Option<&GpuTimes> {
        Some(self.graphics.as_ref()?.thread.renderer().gpu_times())
    }

    /// What the renderer had to do in the last frame. Null without one.
    pub(super) fn inspect_renderer(&self) -> Json {
        let Some(graphics) = &self.graphics else {
            return Json::Null;
        };
        let mut state = graphics.thread.renderer().inspect();
        let (width, height) = self.picture_size();
        state.set("width", width);
        state.set("height", height);
        state.set("pictures", graphics.pictures);
        state
    }

    /// `None` without a renderer. It is not drawing meanwhile.
    pub fn renderer(&self) -> Option<&Renderer> {
        Some(self.graphics.as_ref()?.thread.renderer())
    }

    /// `None` without a renderer.
    pub(super) fn gpu(&self) -> Option<&Gpu> {
        Some(self.renderer()?.gpu())
    }

    /// Width and height in pixels. Both are 0 while the window is minimized.
    fn picture_size(&self) -> (u32, u32) {
        let size = self.game_view_size();
        (size.x as u32, size.y as u32)
    }

    /// For after an edit, which reflections do not notice themselves.
    pub fn recapture_reflections(&mut self) {
        if let Some(graphics) = &mut self.graphics {
            graphics.thread.renderer_mut().recapture_reflection_probes();
        }
    }

    /// Pictures outline them from now on.
    pub fn outline_entities(&mut self, entities: &[EntityId]) {
        if let Some(graphics) = &mut self.graphics {
            graphics.outlined = entities.iter().map(|entity| entity.to_bits()).collect();
        }
    }

    /// From the next frame on this list covers the whole window: what the tools drew, and what they add. Its letters
    /// are the texture `TOOL_LETTERS`, and `SCENE_PICTURE` is the game.
    pub fn show_tools(&mut self, tools: &UiWorld, list: UiDrawList) -> Result<()> {
        let Some(graphics) = &mut self.graphics else {
            return Ok(());
        };
        let textures = &mut self.ui.textures;
        textures.upload_for_tools(graphics.thread.renderer_mut(), tools)?;
        graphics.tools = Some(Arc::new(list));
        Ok(())
    }

    pub fn hide_tools(&mut self) {
        if let Some(graphics) = &mut self.graphics {
            graphics.tools = None;
        }
    }

    /// The whole window with the last picture in it. `None` without tools.
    pub fn draw_window_picture(&mut self) -> Result<Option<Picture>> {
        let size = (self.platform.window_width(), self.platform.window_height());
        let graphics = self.graphics.as_mut().ok_or_else(captures::no_renderer)?;
        let Some(tools) = &graphics.tools else {
            return Ok(None);
        };
        graphics.thread.renderer_mut().draw_window(tools, size)?;
        graphics.thread.renderer().read_window()
    }

    /// What every scene of this moment is asked for with.
    fn frame_request(&self, wait_for_assets: bool, history: HistoryUse) -> FrameRequest {
        let (width, height) = self.picture_size();
        let mut request = FrameRequest {
            aspect_ratio: (width > 0 && height > 0).then_some(width as f32 / height as f32),
            history,
            wait_for_assets,
            material_overrides: self.material_overrides().clone(),
            changed_files: self.stats.files_reloaded,
            ..FrameRequest::default()
        };
        self.add_far_view(&mut request);
        request
    }

    /// Before the stages of the frame, which make the scene that `draw_frame` draws.
    pub(super) fn request_drawn_frame(&mut self, span: FrameSpan) {
        if self.graphics.is_none() || self.is_minimized() {
            return;
        }
        let mut request = FrameRequest {
            ages_debug_lines: true,
            delta_sec: Some(span.sec as f32),
            ..self.frame_request(span.deterministic, HistoryUse::Record)
        };
        self.drop_passed_far_meshes(&mut request);
        if let Some(extractor) = self.world.service_mut::<RenderExtractor>() {
            extractor.request(request);
        }
    }

    /// Hands the scene that the stages made to the thread that draws. A frame whose length does not depend on the clock
    /// waits for its picture, as whoever steps such frames looks at it.
    pub(super) fn draw_frame(&mut self, span: FrameSpan) -> Result<()> {
        self.reopen_lost_graphics()?;
        if self.graphics.is_none() {
            return Ok(());
        }
        let scene = self
            .world
            .service_mut::<RenderExtractor>()
            .and_then(RenderExtractor::take_scene);
        let Some(scene) = scene else {
            return Ok(());
        };
        if let Err(error) = self.finish_picture() {
            return self.reopen_graphics(error);
        }
        let generation = self.scene.generation;
        let Some(graphics) = &mut self.graphics else {
            return Ok(());
        };
        let is_first_of_scene = graphics.scene_generation != generation;
        if is_first_of_scene {
            graphics.scene_generation = generation;
            graphics.thread.renderer_mut().mark_assets_unused();
        }
        let Some(mut order) = self.order_picture(scene)? else {
            return Ok(());
        };
        let Some(graphics) = &mut self.graphics else {
            return Ok(());
        };
        order.window = graphics.window.take();
        let window = order.window.as_ref();
        let waits_for_picture = span.deterministic
            || is_first_of_scene
            || self.frame_recording.is_some()
            || window.is_some_and(|window| !window.fits(order.window_size));
        if !waits_for_picture {
            graphics.thread.draw(order);
            return Ok(());
        }
        graphics.thread.draw_here(order);
        if let Err(error) = self.finish_picture() {
            return self.reopen_graphics(error);
        }
        if is_first_of_scene {
            self.free_assets_of_last_scene();
        }
        self.give_picture_to_recording()
    }

    /// Over nothing, for a loading screen.
    pub(super) fn draw_ui_alone(&mut self) -> Result<()> {
        self.reopen_lost_graphics()?;
        if self.graphics.is_none() || self.is_minimized() {
            return Ok(());
        }
        self.finish_picture()
            .and_then(|()| self.draw_ui_into_picture())
            .and_then(|()| self.show_picture())
            .or_else(|error| self.reopen_graphics(error))
    }

    fn draw_ui_into_picture(&mut self) -> Result<()> {
        let size = self.picture_size();
        let Some(graphics) = &mut self.graphics else {
            return Ok(());
        };
        let ui = &mut self.ui;
        let renderer = graphics.thread.renderer_mut();
        let videos = ui.videos.pictures();
        ui.textures.upload(renderer, &mut ui.world, videos)?;
        graphics.pictures += 1;
        renderer.draw_ui_alone(ui.world.draw_list_mut(), size)
    }

    fn show_picture(&mut self) -> Result<()> {
        let size = (self.platform.window_width(), self.platform.window_height());
        let Some(graphics) = &mut self.graphics else {
            return Ok(());
        };
        let renderer = graphics.thread.renderer_mut();
        if let Some(tools) = &graphics.tools {
            renderer.draw_window(tools, size)?;
        }
        let window = graphics.window.as_mut().map(|window| (window, size));
        renderer.end_frame(window)
    }

    /// Before a frame reads its input.
    pub(super) fn wait_for_screen(&mut self) {
        if let Some(graphics) = &mut self.graphics {
            graphics.thread.wait_before_input();
        }
    }

    /// Waits for the picture that the thread is at, and takes back what it drew from.
    fn finish_picture(&mut self) -> Result<()> {
        let Some(graphics) = &mut self.graphics else {
            return Ok(());
        };
        let Some((shown, sections)) = graphics.thread.take_shown() else {
            return Ok(());
        };
        graphics.window = shown.window;
        self.times.add_sections(sections);
        let counts = graphics.thread.renderer().live_particle_counts();
        let effects = self.world.resource_mut::<ParticleInstances>();
        if let (Some(counts), Some(effects)) = (counts, effects) {
            effects.set_live_particle_counts(counts);
        }
        if let Some(extractor) = self.world.service_mut::<RenderExtractor>() {
            extractor.give_back(shown.scene);
        }
        shown.result
    }

    /// The scene with the UI over it. The thread that draws has nothing to do now.
    fn order_picture(&mut self, mut scene: RenderScene) -> Result<Option<PictureOrder>> {
        let size = self.picture_size();
        let shows_game = !self.viewer_camera().enabled;
        let Some(graphics) = &mut self.graphics else {
            return Ok(None);
        };
        let ui = &mut self.ui;
        let videos = ui.videos.pictures();
        ui.textures
            .upload(graphics.thread.renderer_mut(), &mut ui.world, videos)?;
        scene.selected_entity_ids.clone_from(&graphics.outlined);
        if shows_game {
            scene.ui.clone_from(ui.world.draw_list_mut());
        }
        graphics.pictures += 1;
        graphics.last_camera = Some(scene.camera);
        Ok(Some(PictureOrder {
            scene,
            assets: self.assets.clone(),
            size,
            tools: graphics.tools.clone(),
            window: None,
            window_size: (self.platform.window_width(), self.platform.window_height()),
        }))
    }

    fn free_assets_of_last_scene(&mut self) {
        let named = crate::scene_assets::list_named_files(&self.world);
        if let Some(graphics) = &mut self.graphics {
            graphics.thread.renderer_mut().free_unused_assets(&named);
        }
        self.assets.unload_unused();
    }

    /// Opens the graphics card once more after a driver was updated or gave up. Any other error ends the frame.
    fn reopen_graphics(&mut self, error: Error) -> Result<()> {
        const PICTURES_BETWEEN_LOSSES: u64 = 60;
        const REOPENS_FOR: Duration = Duration::from_secs(10);
        let pictures = self.graphics.take().map_or(0, |graphics| graphics.pictures);
        if error.code != ErrorCode::DeviceLost || pictures < PICTURES_BETWEEN_LOSSES {
            return Err(error.context("the frame was not drawn"));
        }
        warn!("{}; opening the graphics card again", error.message);
        self.ui.textures.forget_uploads();
        let now = Instant::now();
        self.lost_graphics = Some(LostGraphics {
            give_up_at: now + REOPENS_FOR,
            next_try: now,
        });
        self.reopen_lost_graphics()
    }

    fn reopen_lost_graphics(&mut self) -> Result<()> {
        let now = Instant::now();
        let Some(lost) = (self.lost_graphics.as_mut()).filter(|lost| now >= lost.next_try) else {
            return Ok(());
        };
        match Graphics::open(&self.config, &self.files, &self.platform) {
            Ok(graphics) => {
                self.graphics = Some(graphics);
                self.lost_graphics = None;
                info!("The graphics card draws again");
                Ok(())
            }
            Err(error) if now >= lost.give_up_at => {
                Err(error.context("the graphics card was lost and does not open again"))
            }
            Err(error) => {
                warn!("The graphics card does not open yet: {}", error.message);
                lost.next_try = now + Duration::from_millis(500);
                Ok(())
            }
        }
    }

    fn read_picture(&self) -> Result<Picture> {
        let graphics = self.graphics.as_ref().ok_or_else(captures::no_renderer)?;
        graphics
            .thread
            .renderer()
            .read_picture()
            .context("the picture was not read back")
    }

    // Hot reload of shaders

    pub(super) fn watch_shaders(&mut self) {
        if self.graphics.is_none() {
            return;
        }
        let any = self.files.find_loose_file(ANY_SHADER);
        let folder = any.as_deref().and_then(Path::parent);
        for file in folder
            .and_then(|folder| folder.read_dir().ok())
            .into_iter()
            .flatten()
            .flatten()
        {
            let name = file.file_name();
            if let Some(name) = name.to_str().filter(|name| is_shader_file(name)) {
                self.content
                    .watch(&self.files, &format!("{SHADER_FOLDER}{name}"));
            }
        }
    }

    pub(super) fn surface_code_paths(&self) -> Vec<String> {
        let graphics = self.graphics.iter();
        let paths = graphics.flat_map(|graphics| graphics.thread.renderer().surface_code_paths());
        paths.map(str::to_owned).collect()
    }

    /// The pictures change once the shaders are built, which `take_in_reloaded_shaders` tells.
    pub(super) fn reload_shader(&mut self, path: String) {
        let Some(graphics) = &mut self.graphics else {
            return;
        };
        if path.starts_with(SHADER_FOLDER) {
            graphics.thread.renderer_mut().reload_shaders();
        } else {
            graphics.thread.renderer_mut().reload_surface_code(path);
        }
    }

    /// Returns whether changed shaders are in use now.
    pub(super) fn take_in_reloaded_shaders(&mut self) -> bool {
        let Some(graphics) = &mut self.graphics else {
            return false;
        };
        // Without a window a test may write and look at the picture at once.
        if !self.config.has_window() {
            // The first passes are made by now, and later ones that fail are told of below.
            let _ = graphics.thread.renderer_mut().finish_passes(&*self.files);
        }
        let Some(reloaded) = graphics.thread.renderer_mut().take_reloaded_shaders() else {
            return false;
        };
        self.content
            .report_reload("shaders", SHADER_FOLDER, &reloaded);
        self.watch_shaders();
        reloaded.is_ok()
    }
}

pub(super) fn is_shader_file(path: &str) -> bool {
    Path::new(path)
        .extension()
        .is_some_and(|ending| ending == "slang")
}

use std::collections::HashMap;
use std::fmt;
use std::sync::Arc;
use std::time::Instant;

use plana_asset::asset_manager::AssetManager;
use plana_asset::texture::Texture;
use plana_core::error::Result;
use plana_core::files::Files;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::measuring::Measuring;
use plana_core::sections;
use plana_core::ui_draw::UiDrawList;
use plana_rhi::wgpu;
use plana_rhi::{Gpu, GpuTimer, GpuTimes, RayTracing, StorageBuffer, TargetTexture, WindowSurface};

use crate::arena::BufferFill;
use crate::assets::{GpuAssetCounts, GpuAssets, Room, SlotFinder};
use crate::decals::Decals;
use crate::frame::{Frame, FrameBuffers, FrameCounts, FramePurpose, Targets};
use crate::frustum::Frustum;
use crate::globals::FrameView;
use crate::instances::{InstanceSource, Instances, Sight};
use crate::light_buffers::LightBuffers;
use crate::local_lights::LocalLights;
use crate::meshes::MeshSize;
use crate::pass_set::PassSet;
use crate::passes::occlusion_culling::OcclusionCounts;
use crate::passes::particles;
use crate::passes::reflection_probes::ReflectionProbeCounts;
use crate::passes::sky_light::Sky;
use crate::passes::taa;
use crate::passes::tone_mapping::DISPLAY_FORMAT;
use crate::scene::RenderScene;
use crate::settled_light::SettledLight;
use crate::ui_textures::{SCENE_PICTURE, UiTextures};
use crate::uploads::UploadPace;
use crate::wind::BlowingWind;

/// Rows from the top, 4 bytes for each pixel.
#[derive(Clone, PartialEq, Eq)]
pub struct Picture {
    pub width: u32,
    pub height: u32,
    pub rgba8: Vec<u8>,
}

/// Without the pixels: a failed comparison of two pictures would log millions of numbers.
impl fmt::Debug for Picture {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "Picture({} x {})", self.width, self.height)
    }
}

/// How long one frame took to draw.
#[derive(Clone, Debug, Default)]
pub struct DrawingTime {
    /// On the thread that draws, without waiting for the graphics card.
    pub cpu_ms: f64,
    pub gpu: GpuTimes,
}

/// What the next frame of the same view goes on from.
struct LastFrame {
    view: FrameView,
    camera_cut_key: u64,
}

pub struct Renderer {
    gpu: Arc<Gpu>,
    assets: GpuAssets,
    buffers: FrameBuffers,
    light_buffers: LightBuffers,
    passes: PassSet,
    /// Some surface code draws nothing of its own yet.
    waits_for_surface_code: bool,
    ui_textures: UiTextures,
    targets: Targets,
    /// The window of the tools, once they draw one.
    window: Option<TargetTexture>,
    /// The tools were drawn after the scene.
    shows_tools: bool,
    timer: GpuTimer,
    last_commands: Option<wgpu::SubmissionIndex>,
    last_frame: Option<LastFrame>,
    frame_counts: FrameCounts,
    wind: BlowingWind,
    settled_light: SettledLight,
}

impl Drop for Renderer {
    fn drop(&mut self) {
        self.gpu.stop_building_shaders();
    }
}

impl Renderer {
    /// Its passes are made in the background. Until they are, frames show the UI alone.
    pub fn new(gpu: Gpu) -> Result<Self> {
        let gpu = Arc::new(gpu);
        Ok(Self {
            assets: GpuAssets::new(&gpu)?,
            buffers: FrameBuffers {
                globals: StorageBuffer::new(&gpu, "globals"),
                instances: StorageBuffer::new(&gpu, "instances"),
            },
            light_buffers: LightBuffers::new(&gpu),
            passes: PassSet::new(&gpu)?,
            waits_for_surface_code: false,
            ui_textures: UiTextures::new(&gpu),
            targets: Targets::new(&gpu, (1, 1)),
            window: None,
            shows_tools: false,
            timer: GpuTimer::new(&gpu),
            last_commands: None,
            last_frame: None,
            frame_counts: FrameCounts::default(),
            wind: BlowingWind::default(),
            settled_light: SettledLight::default(),
            gpu,
        })
    }

    /// Waits until the passes are made, also those of a reload that was asked for.
    pub fn finish_passes(&mut self, files: &dyn Files) -> Result<()> {
        if self.passes.finish(&self.gpu, files)? {
            self.start_anew();
        }
        Ok(())
    }

    fn start_anew(&mut self) {
        self.forget_last_frame();
        self.settled_light = SettledLight::default();
    }

    /// Takes in changed shaders of the engine. The next frames still draw with the old ones.
    pub fn reload_shaders(&mut self) {
        self.passes.reload();
    }

    /// The same for surface code at a content path. The light that was gathered stays, as rays do not run surface code.
    pub fn reload_surface_code(&mut self, path: String) {
        self.passes.reload_code(path);
    }

    /// Once after each reload: whether it worked. When it did not, everything is drawn as before.
    pub fn take_reloaded_shaders(&mut self) -> Option<Result<()>> {
        self.passes.take_reloaded()
    }

    /// The content paths of the surface code that was drawn with.
    pub fn surface_code_paths(&self) -> impl Iterator<Item = &str> {
        let world = self.passes.world.iter();
        world.flat_map(|world| world.surfaces.code_paths())
    }

    /// How long the graphics card worked on the newest frame it has finished.
    pub fn gpu_times(&self) -> &GpuTimes {
        self.timer.latest()
    }

    /// Without it the scene has no traced shadows and no light from probes.
    pub fn traces_rays(&self) -> bool {
        self.gpu.ray_tracing == RayTracing::Supported
    }

    /// The next frame takes nothing from the ones before it.
    pub fn forget_last_frame(&mut self) {
        self.last_frame = None;
        if let Some(world) = &mut self.passes.world {
            world.fog.forget_last_frame();
            let targets = &mut self.targets.post_process;
            world.post_process.forget_last_frame(targets);
        }
    }

    /// Light and reflection probes start dark again, for a scene that may give its reflection probes the ids of others.
    pub fn forget_light_probes(&mut self) {
        if let Some(world) = &mut self.passes.world {
            if let Some(rays) = &mut world.rays {
                rays.probe_gi.forget();
            }
            world.reflection_probes.forget();
        }
        self.settled_light = SettledLight::default();
    }

    pub fn draw(
        &mut self,
        scene: &RenderScene,
        manager: &AssetManager,
        size: (u32, u32),
    ) -> Result<()> {
        self.draw_frame(scene, manager, size, FramePurpose::Shown)
    }

    /// Frames that `settle` draws at least before the finished picture.
    pub fn count_settle_frames(&self, scene: &RenderScene) -> u32 {
        self.light_settle_frames(scene).max(taa::JITTER_FRAMES)
    }

    fn light_settle_frames(&self, scene: &RenderScene) -> u32 {
        let rays = self
            .passes
            .world
            .as_ref()
            .and_then(|world| world.rays.as_ref());
        rays.map(|rays| &rays.probe_gi)
            .map_or(0, |probe_gi| probe_gi.settle_frames(scene))
    }

    /// Draws until the next `draw` of the same scene gives a finished still picture. Returns the number of frames.
    pub fn settle(
        &mut self,
        scene: &RenderScene,
        manager: &AssetManager,
        size: (u32, u32),
    ) -> Result<u32> {
        /// Each part of a pixel twice. More make no picture visibly smoother.
        const SMOOTH_PICTURE_FRAMES: u32 = 2 * taa::JITTER_FRAMES;
        // The first frame draws everything, as it also moves the particles and the water.
        self.draw_frame(scene, manager, size, FramePurpose::Settling)?;
        self.end_frame(None)?;
        let mut picture_frames = 1;
        let mut frames = 1;
        while frames.max(self.settled_light.frames) + 1 < self.light_settle_frames(scene) {
            self.draw_frame(scene, manager, size, FramePurpose::Light)?;
            self.end_frame(None)?;
            picture_frames = 0;
            frames += 1;
        }
        if picture_frames == 0 {
            self.forget_last_frame();
        }
        let needed = self.count_settle_frames(scene).min(SMOOTH_PICTURE_FRAMES);
        for _ in picture_frames + 1..needed {
            self.draw_frame(scene, manager, size, FramePurpose::Repeating)?;
            self.end_frame(None)?;
            frames += 1;
        }
        Ok(frames)
    }

    /// Draws a scene as it is drawn while the game runs, and waits for the graphics card.
    pub fn measure(
        &mut self,
        scene: &RenderScene,
        manager: &AssetManager,
        size: (u32, u32),
    ) -> Result<DrawingTime> {
        // A scene that stands still would not light its probes any more.
        self.settled_light.forget();
        let _measuring = Measuring::start();
        let start = Instant::now();
        self.draw(scene, manager, size)?;
        let cpu_ms = start.elapsed().as_secs_f64() * 1000.0;
        self.gpu.finish_frame(self.last_commands.take())?;
        Ok(DrawingTime {
            cpu_ms,
            gpu: self.timer.read_latest().clone(),
        })
    }

    /// The paths of the materials that the objects of the last frame have.
    pub fn drawn_materials(&self) -> impl Iterator<Item = &str> {
        self.assets.materials.drawn_paths()
    }

    fn draw_frame(
        &mut self,
        scene: &RenderScene,
        manager: &AssetManager,
        (width, height): (u32, u32),
        purpose: FramePurpose,
    ) -> Result<()> {
        let size = (width.max(1), height.max(1));
        self.resize(size);
        if self.passes.update(&self.gpu, manager.files().as_ref())? {
            self.start_anew();
        }
        let is_other_shot = |last: &LastFrame| last.camera_cut_key != scene.camera_cut_key;
        if self.last_frame.as_ref().is_some_and(is_other_shot) {
            self.forget_last_frame();
        }
        let anisotropy = scene.post_process.texture_max_anisotropy.clamp(1, 16);
        if self.gpu.set_material_anisotropy(anisotropy as u16) {
            self.assets.textures.forget_group();
        }
        let Some(world) = &mut self.passes.world else {
            return self.record_ui_alone(&scene.ui);
        };
        let last_view = self.last_frame.as_ref().map(|last| &last.view);
        let view = FrameView::new(scene, size, last_view);
        let mut encoder = self
            .gpu
            .device
            .create_command_encoder(&wgpu::CommandEncoderDescriptor::default());
        self.timer.start(&mut encoder);
        let frame = Frame {
            gpu: &self.gpu,
            scene,
            manager,
            view,
            is_first: self.last_frame.is_none(),
            world,
            ui_overlay: &mut self.passes.screen.ui_overlay,
            ui_textures: &mut self.ui_textures,
            assets: &mut self.assets,
            buffers: &mut self.buffers,
            light_buffers: &mut self.light_buffers,
            targets: &mut self.targets,
            timer: &mut self.timer,
            wind: &mut self.wind,
            settled_light: &mut self.settled_light,
            encoder,
            commands: Vec::new(),
        };
        let drawn = frame.draw(purpose)?;
        self.last_commands = drawn.commands;
        self.frame_counts = drawn.counts;
        self.waits_for_surface_code = drawn.waits_for_surface_code;
        if purpose != FramePurpose::Light {
            self.shows_tools = false;
        }
        if drawn.shows_scene {
            self.last_frame = Some(LastFrame {
                view,
                camera_cut_key: scene.camera_cut_key,
            });
        }
        Ok(())
    }

    fn resize(&mut self, size: (u32, u32)) {
        if self.targets.size != size {
            self.targets = Targets::new(&self.gpu, size);
            let display = &self.targets.post_process.display().texture;
            self.ui_textures.set(SCENE_PICTURE, display, false);
        }
    }

    /// Over black, for a loading screen. What the next scene needs is left as `prepare_assets` made it.
    pub fn draw_ui_alone(&mut self, ui: &UiDrawList, (width, height): (u32, u32)) -> Result<()> {
        self.resize((width.max(1), height.max(1)));
        self.forget_last_frame();
        self.record_ui_alone(ui)
    }

    fn record_ui_alone(&mut self, ui: &UiDrawList) -> Result<()> {
        let mut encoder = self
            .gpu
            .device
            .create_command_encoder(&wgpu::CommandEncoderDescriptor::default());
        self.passes.screen.ui_overlay.record(
            &self.gpu,
            &mut encoder,
            ui,
            &mut self.ui_textures,
            self.targets.post_process.display(),
            Some(wgpu::Color::BLACK),
        )?;
        self.last_commands = self.gpu.queue.submit([encoder.finish()]);
        self.shows_tools = false;
        Ok(())
    }

    /// The last frame left something out that is still loading, or that has to wait for a later frame.
    pub fn has_assets_left(&self) -> bool {
        let is_ready = self.passes.world.is_some() && !self.waits_for_surface_code;
        !is_ready || self.assets.has_assets_left()
    }

    /// Brings what the scene shows to the GPU, a limited amount in each call. Returns whether all of it is there, so
    /// that the first picture of the scene leaves nothing out.
    pub fn prepare_assets(&mut self, scene: &RenderScene, manager: &AssetManager) -> Result<bool> {
        let files = manager.files().as_ref();
        if self.passes.update(&self.gpu, files)? {
            self.start_anew();
        }
        let gpu = &self.gpu;
        let Some(world) = &mut self.passes.world else {
            return Ok(false);
        };
        let view = FrameView::new(scene, self.targets.size, None);
        let camera = view.camera;
        let freed_indices = self
            .assets
            .begin_frame(&self.gpu, scene, UploadPace::Loading);
        if let Some(rays) = &mut world.rays {
            rays.scene.forget_triangles(gpu, &freed_indices);
        }
        let environment = &scene.environment;
        let textures = self
            .assets
            .sky_textures(gpu, manager, environment, scene.urgency());
        let sky = Sky::new(scene, view.to_sun, textures);
        if let Some(panorama) = sky.panorama().filter(|_| !world.sky_light.shows(&sky)) {
            self.assets
                .sky_panorama(gpu, manager, panorama, scene.urgency());
        }
        let mut slots = SlotFinder {
            assets: &mut self.assets,
            gpu,
            manager,
            urgency: scene.urgency(),
        };
        LocalLights::of_scene(scene, &camera, None, &mut slots);
        Decals::of_scene(scene, &camera, &mut slots);
        let source = InstanceSource {
            gpu,
            scene,
            camera,
            previous_camera: camera.world_origin,
            picture_height: view.size.1,
            sight: Sight {
                camera: Frustum::new(&view.view_projection),
                to_sun: view.to_sun,
                lights_with_shadows: Vec::new(),
                reaches_everything: true,
            },
            captured_probe: None,
            manager,
        };
        let instances = Instances::new(&source, &mut self.assets);
        particles::prepare_assets(gpu, manager, &mut self.assets, scene);
        self.assets.stream_textures(gpu, manager, scene.urgency());
        let mode = scene.post_process.visualization_mode;
        self.waits_for_surface_code = !world.surfaces.prepare(gpu, files, &instances, mode, false);
        // wgpu keeps what is written until the next submit: that of the first picture would carry the whole scene.
        gpu.queue.submit([]);
        Ok(!self.has_assets_left())
    }

    /// Makes room for the meshes that a level brings in while it is played, once `prepare_assets` is done.
    pub fn leave_room(&mut self, room: Room) {
        self.assets.leave_room(&self.gpu, room);
    }

    /// The same for surface code by its content paths, so that nothing waits for it once it is drawn.
    pub fn prepare_surface_code<'a>(
        &mut self,
        paths: impl Iterator<Item = &'a Arc<str>>,
        files: &dyn Files,
    ) -> bool {
        let Some(world) = &mut self.passes.world else {
            return false;
        };
        world.surfaces.prepare_code(&self.gpu, files, paths)
    }

    pub fn asset_counts(&self) -> GpuAssetCounts {
        self.assets.counts()
    }

    /// `free_unused_assets` frees what no frame draws from here on.
    pub fn mark_assets_unused(&mut self) {
        self.assets.mark_all_unused();
    }

    /// `still_named`: paths that stay, with everything under them. Returns how many assets left the GPU.
    pub fn free_unused_assets(&mut self, still_named: &[String]) -> usize {
        self.assets.free_unused(still_named)
    }

    /// Draws the tools around the last picture of the scene, which they show as `SCENE_PICTURE`.
    pub fn draw_window(&mut self, tools: &UiDrawList, size: (u32, u32)) -> Result<()> {
        const BACKGROUND: wgpu::Color = wgpu::Color {
            r: 0.09,
            // A whole step of 255: graphics cards round 0.1, which lies between two, differently.
            g: 26.0 / 255.0,
            b: 0.12,
            a: 1.0,
        };
        let size = (size.0.max(1), size.1.max(1));
        let fits =
            |window: &TargetTexture| (window.texture.width(), window.texture.height()) == size;
        let window = self.window.take().filter(fits);
        let window = window.unwrap_or_else(|| self.gpu.target("window", size, DISPLAY_FORMAT));
        let window = self.window.insert(window);
        let mut encoder = self
            .gpu
            .device
            .create_command_encoder(&wgpu::CommandEncoderDescriptor::default());
        self.passes.screen.ui_overlay.record(
            &self.gpu,
            &mut encoder,
            tools,
            &mut self.ui_textures,
            window,
            Some(BACKGROUND),
        )?;
        self.last_commands = self.gpu.queue.submit([encoder.finish()]);
        self.shows_tools = true;
        Ok(())
    }

    /// One channel that a `UiDrawList` reads by this number, which must be larger than `SCENE_PICTURE`: letters or a
    /// plane of a video.
    pub fn set_ui_grey(&mut self, number: u32, size: (u32, u32), pixels: &[u8]) -> Result<()> {
        self.ui_textures.set_grey(&self.gpu, number, size, pixels)
    }

    /// The same for an image.
    pub fn set_ui_image(&mut self, number: u32, image: &Texture) -> Result<()> {
        self.ui_textures.set_image(&self.gpu, number, image)
    }

    pub fn remove_ui_texture(&mut self, texture: u32) {
        self.ui_textures.remove(texture);
    }

    /// Shows the last picture in a window of this size, the tools with the scene in them if they were drawn last. Then
    /// waits while the graphics card is too many frames behind.
    pub fn end_frame(&mut self, window: Option<(&mut WindowSurface, (u32, u32))>) -> Result<()> {
        if let Some((surface, size)) = window
            && let Some(picture) = surface.next_picture(&self.gpu, size)?
        {
            let shown = match &self.window {
                Some(window) if self.shows_tools => window,
                _ => self.targets.post_process.display(),
            };
            let mut encoder = self
                .gpu
                .device
                .create_command_encoder(&wgpu::CommandEncoderDescriptor::default());
            self.passes.screen.present.record(
                &self.gpu,
                &mut encoder,
                &shown.read_view,
                &picture.view,
                surface.format(),
            )?;
            self.last_commands = self.gpu.queue.submit([encoder.finish()]);
            picture.show(&self.gpu);
        }
        sections::time("render.wait_for_gpu", || {
            self.gpu.end_frame(self.last_commands.take())
        })
    }

    /// Captures the light around every reflection probe again.
    pub fn recapture_reflection_probes(&mut self) {
        if let Some(world) = &mut self.passes.world {
            world.reflection_probes.recapture();
        }
    }

    /// Of the last frame.
    pub fn frame_counts(&self) -> FrameCounts {
        self.frame_counts
    }

    pub fn reflection_probe_counts(&self) -> ReflectionProbeCounts {
        let world = self.passes.world.as_ref();
        world.map_or_else(ReflectionProbeCounts::default, |world| {
            world.reflection_probes.counts()
        })
    }

    pub fn gpu(&self) -> &Gpu {
        &self.gpu
    }

    /// The last frame.
    pub fn inspect(&self) -> Json {
        let (counts, probes) = (self.frame_counts, self.reflection_probe_counts());
        let particles = self.live_particle_counts();
        json_object! {
            "instances": counts.instances,
            "triangles": counts.triangles,
            "single_draws": counts.single_draws,
            "local_lights": counts.local_lights,
            "most_lights_in_cluster": self.light_buffers.most_lights_in_cluster(),
            "local_shadows": counts.local_shadows,
            "light_beams": counts.light_beams,
            "mesh_copies": counts.mesh_copies,
            "deformed_vertices": counts.deformed_vertices,
            "built_ray_meshes": counts.built_ray_meshes,
            "reflection_probes": json_object! {
                "in_use": probes.in_use, "captures": probes.captures,
            },
            "live_particles": particles.map(|counts| counts.values().sum::<u32>()),
            "assets_left": self.has_assets_left(),
        }
    }

    /// How full the buffers are that all meshes share.
    pub fn mesh_buffers(&self) -> Vec<BufferFill> {
        self.assets.mesh_buffers(&self.gpu)
    }

    /// The meshes that take the most memory of the graphics card, the largest first.
    pub fn largest_meshes(&self, most: usize) -> Vec<MeshSize> {
        self.assets.largest_meshes(most)
    }

    /// How many particles of each emitter were alive a few frames ago, by the key of the emitter.
    pub fn live_particle_counts(&self) -> Option<&HashMap<u64, u32>> {
        Some(self.passes.world.as_ref()?.particles.live_counts())
    }

    /// Waits for the last frame.
    pub fn read_picture(&self) -> Result<Picture> {
        self.read(self.targets.post_process.display())
    }

    /// The window of the tools, or `None` when there is none.
    pub fn read_window(&self) -> Result<Option<Picture>> {
        self.window
            .as_ref()
            .map(|window| self.read(window))
            .transpose()
    }

    /// How much occlusion culling left out. Waits for the last frame.
    pub fn read_occlusion_counts(&self) -> Result<OcclusionCounts> {
        match &self.passes.world {
            Some(world) => world.occlusion_culling.read_counts(&self.gpu),
            None => Ok(OcclusionCounts::default()),
        }
    }

    fn read(&self, TargetTexture { texture, .. }: &TargetTexture) -> Result<Picture> {
        Ok(Picture {
            width: texture.width(),
            height: texture.height(),
            rgba8: self.gpu.read_texture(texture)?,
        })
    }
}

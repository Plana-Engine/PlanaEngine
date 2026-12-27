use std::collections::HashMap;

use crate::pass_set::PassSet;
use plana_asset::asset_manager::AssetManager;
use plana_asset::texture::Texture;
use plana_core::engine_assets::CLOUD_TOWERS_TEXTURE;
use plana_core::error::Result;
use plana_core::math::{Vec2, Vec3, safe_normalize};
use plana_core::ui_draw::UiDrawList;
use plana_platform::files::Files;
use plana_rhi::wgpu;
use plana_rhi::{
    BindResource, Gpu, GpuTimer, GpuTimes, RayTracing, StorageBuffer, TargetTexture, WindowSurface,
};
use std::sync::Arc;

use crate::assets::{GpuAssetCounts, GpuAssets, SlotFinder};
use crate::camera::Projection;
use crate::decals::Decals;
use crate::draw_lists::{CasterKind, DrawList, Moment, SurfaceKind};
use crate::frustum::Frustum;
use crate::globals::{FrameView, PreviousView, scene_globals};
use crate::gpu_types::{GpuInstanceData, GpuSceneGlobals};
use crate::instances::{InstanceSource, Instances, Sight};
use crate::light_buffers::LightBuffers;
use crate::local_lights::{LocalLights, LocalShadowView};
use crate::passes::culling::CullView;
use crate::passes::occlusion_culling::OcclusionCounts;
use crate::passes::particle_refraction::SHIFT_FORMAT;
use crate::passes::particles::{ParticleSource, transparent_items};
use crate::passes::precipitation::falling_drops;
use crate::passes::probe_gi::ProbeGi;
use crate::passes::screen_occlusion::{ScreenOcclusion, ScreenOcclusionTargets};
use crate::passes::screen_reflections::{
    ReflectionInputs, ScreenReflectionTargets, ScreenReflections,
};
use crate::passes::sky_light::SkyTextures;
use crate::passes::sun_visibility::SunVisibilityTargets;
use crate::passes::surfaces::{SurfaceDraws, SurfaceTargets};
use crate::passes::taa;
use crate::passes::tone_mapping::DISPLAY_FORMAT;
use crate::passes::toon::{ToonTargets, record_eyes_through_hair};
use crate::passes::{SharedGroups, clear};
use crate::post_process::{PictureInputs, PostProcessTargets};
use crate::scene::{ParticleEmitter, RenderScene};
use crate::settings::AntiAliasingMode;
use crate::settled_light::SettledLight;
use crate::shadow_cascades::ShadowCascades;
use crate::toon::{ToonPasses, fill_toon_globals};
use crate::transparent_order::{TransparentRun, transparent_runs};
use crate::ui_textures::{SCENE_PICTURE, UiTextures};
use crate::uploads::Urgency;

/// Images in the size of the view.
struct Targets {
    size: (u32, u32),
    surfaces: SurfaceTargets,
    toon: ToonTargets,
    /// How far particles bend the view.
    shift: TargetTexture,
    sun_visibility: SunVisibilityTargets,
    gi_lookup: TargetTexture,
    occlusion: ScreenOcclusionTargets,
    reflections: ScreenReflectionTargets,
    post_process: PostProcessTargets,
}

impl Targets {
    fn new(gpu: &Gpu, size: (u32, u32)) -> Self {
        Self {
            size,
            surfaces: SurfaceTargets::new(gpu, size),
            toon: ToonTargets::default(),
            shift: gpu.target("particle shift", size, SHIFT_FORMAT),
            sun_visibility: SunVisibilityTargets::new(gpu, size),
            gi_lookup: ProbeGi::lookup_target(gpu, size),
            occlusion: ScreenOcclusionTargets::new(gpu, size),
            reflections: ScreenReflectionTargets::new(size),
            post_process: PostProcessTargets::new(gpu, size),
        }
    }
}

/// Buffers that are written anew for each frame.
struct FrameBuffers {
    globals: StorageBuffer<GpuSceneGlobals>,
    instances: StorageBuffer<GpuInstanceData>,
}

/// Rows from the top, 4 bytes for each pixel.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Picture {
    pub width: u32,
    pub height: u32,
    pub rgba8: Vec<u8>,
}

/// What the next frame of the same view goes on from.
#[derive(Clone, Copy)]
struct LastFrame {
    view: PreviousView,
    temporal_frame: u32,
    camera_cut_key: u64,
}

/// One ray for each pixel is noise until the frames are blended.
fn traces_shadows(scene: &RenderScene) -> bool {
    let post = &scene.post_process;
    post.ray_traced_shadows && post.anti_aliasing == AntiAliasingMode::Taa
}

/// What becomes of a frame.
#[derive(Clone, Copy, PartialEq, Eq)]
enum FramePurpose {
    Shown,
    /// Brings a later picture closer to its finished look.
    Settling,
    /// Does so only for what light probes know, without drawing a picture.
    Light,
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

    /// Takes in changed shaders of the engine and changed surface code. The next frames still draw with the old ones.
    pub fn reload_shaders(&mut self) {
        self.passes.reload();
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

    /// Without it the scene has no traced shadows and no light from GI volumes.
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

    pub fn draw(
        &mut self,
        scene: &RenderScene,
        manager: &AssetManager,
        size: (u32, u32),
    ) -> Result<()> {
        self.draw_frame(scene, manager, size, FramePurpose::Shown)
    }

    /// Frames until a picture shows nothing of what the scene looked like before.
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
        /// More make no picture smoother.
        const SMOOTH_PICTURE_FRAMES: u32 = 32;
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
            self.draw_frame(scene, manager, size, FramePurpose::Settling)?;
            self.end_frame(None)?;
            frames += 1;
        }
        Ok(frames)
    }

    fn draw_frame(
        &mut self,
        scene: &RenderScene,
        manager: &AssetManager,
        (width, height): (u32, u32),
        purpose: FramePurpose,
    ) -> Result<()> {
        let size = (width.max(1), height.max(1));
        if self.targets.size != size {
            self.targets = Targets::new(&self.gpu, size);
            let display = &self.targets.post_process.display().texture;
            self.ui_textures.set(SCENE_PICTURE, display);
        }
        if self.passes.update(&self.gpu, manager.files().as_ref())? {
            self.start_anew();
        }
        let is_other_shot = |last: LastFrame| last.camera_cut_key != scene.camera_cut_key;
        if self.last_frame.is_some_and(is_other_shot) {
            self.forget_last_frame();
        }
        let gpu = &self.gpu;
        let Some(world) = &mut self.passes.world else {
            return self.draw_ui_alone(&scene.ui);
        };
        let mut encoder = gpu
            .device
            .create_command_encoder(&wgpu::CommandEncoderDescriptor::default());
        self.timer.start(&mut encoder);
        let to_sun = safe_normalize(scene.direction_to_sun, Vec3::UP);
        world
            .sun_shadows
            .resize(gpu, scene.environment.shadow_map_resolution);

        let mut camera = scene.camera;
        camera.aspect_ratio = size.0 as f32 / size.1 as f32;
        let now = PreviousView {
            camera: camera.world_origin,
            view_projection: camera.camera_relative_view_projection(),
        };
        let temporal_frame = self
            .last_frame
            .map_or(0, |last| last.temporal_frame.wrapping_add(1));
        let view = FrameView {
            camera,
            size,
            to_sun,
            view_projection: now.view_projection,
            jitter_ndc: if scene.post_process.anti_aliasing == AntiAliasingMode::Taa {
                taa::jitter_ndc(temporal_frame, size)
            } else {
                Vec2::ZERO
            },
            temporal_frame,
            previous: self.last_frame.map_or(now, |last| last.view),
            shows_air: matches!(camera.projection, Projection::Perspective { .. })
                && !scene.post_process.visualization_mode.shows_values(),
        };
        let resolution = world.sun_shadows.resolution();
        let cascades = ShadowCascades::new(&camera, to_sun, &scene.environment, resolution);
        let traces_sun =
            world.rays.is_some() && traces_shadows(scene) && scene.environment.sun_intensity > 0.0;
        let rays_hit_characters =
            traces_sun && scene.environment.sun_intensity_below_clouds() > 0.0;
        self.assets.begin_frame(&scene.material_overrides);
        let mut slots = SlotFinder {
            assets: &mut self.assets,
            gpu,
            manager,
        };
        let lights = LocalLights::of_scene(scene, &camera, &mut slots);
        let decals = Decals::of_scene(scene, &camera, &mut slots);
        world.local_shadows.resize(gpu, lights.atlas_resolution());
        let source = InstanceSource {
            gpu,
            scene,
            camera,
            previous_camera: view.previous.camera,
            picture_height: size.1,
            sight: Sight {
                camera: Frustum::new(&view.view_projection),
                to_sun,
                lights_with_shadows: lights
                    .shadow_views
                    .iter()
                    .map(|light| Frustum::new(&light.view_projection))
                    .collect(),
                reaches_everything: rays_hit_characters || !scene.post_process.gpu_culling_enabled,
            },
            manager,
        };
        let mut instances = Instances::new(&source, &mut self.assets);
        let moved_count = instances.deform.vertex_count;
        let geometry = &mut self.assets.geometry;
        instances.place_deformed(world.deform.reserve(gpu, geometry, moved_count)?);
        world
            .deform
            .record(gpu, &mut encoder, geometry, scene, &instances.deform)?;
        let mode = scene.post_process.visualization_mode;
        let waits = scene.objects.iter().any(|object| object.wait_for_assets);
        let files = manager.files().as_ref();
        self.waits_for_surface_code = !world
            .surfaces
            .prepare(gpu, files, &instances, mode, waits)?;
        lights.order.apply_to(&mut instances.data);
        let emitters = transparent_items(&scene.particle_emitters, camera.world_origin);
        let runs = transparent_runs(instances.transparent().chain(emitters).collect());
        let source = ParticleSource {
            scene,
            view: &view,
            manager,
            runs: &runs,
        };
        world
            .particles
            .prepare(gpu, &mut encoder, &source, &mut self.assets, &mut instances)?;
        let environment = &scene.environment;
        let mut sky_texture = |is_wanted: bool, path| {
            let texture = is_wanted.then(|| self.assets.texture(gpu, manager, path, Urgency::Now));
            texture.flatten()
        };
        let has_air = environment.sky_atmosphere.is_some();
        let panorama = environment.sky_texture_path.as_str();
        let sky_textures = SkyTextures {
            cloud_towers: sky_texture(
                has_air && environment.cloud_cover > 0.0,
                CLOUD_TOWERS_TEXTURE,
            ),
            panorama: sky_texture(!has_air && !panorama.is_empty(), panorama),
        };

        let layouts = world.surfaces.lit_pipeline();
        let table = layouts.shared_group(0)?;
        let table = self.assets.textures.group(gpu, table)?;
        let first_frame = self.last_frame.is_none();
        world.sky_light.record(
            gpu,
            &mut encoder,
            &table,
            scene,
            to_sun,
            sky_textures,
            first_frame,
        )?;
        world.sky_cover.place(&scene.weather, camera.world_origin);
        world.fog.prepare(gpu, scene, &view);

        let mut singles = instances.singles.iter();
        let looks_behind = singles.any(|draw| draw.is_transparent && draw.custom_shader.is_some());
        let traces_sun = traces_sun && !instances.data.is_empty();
        let mut globals = scene_globals(scene, &view, &cascades, resolution, &world.sky_light);
        globals.has_sun_visibility = u32::from(traces_sun);
        let mut needed_light_frames = 0;
        if let Some(rays) = world.rays.as_mut().filter(|_| ProbeGi::is_wanted(scene)) {
            globals.gi_volume_count = rays.probe_gi.place(gpu, &mut encoder, scene, &camera);
            needed_light_frames = rays.probe_gi.settle_frames(scene);
            let materials_revision = self.assets.materials.revision;
            self.settled_light
                .check(scene, &instances, materials_revision);
        }
        let has_gi = globals.gi_volume_count > 0;
        let (mut ray_scene, ray_passes) = world
            .rays
            .as_mut()
            .filter(|_| traces_sun || has_gi)
            .map(|rays| (&mut rays.scene, (&rays.sun_visibility, &rays.probe_gi)))
            .unzip();
        let probe_gi = ray_passes.map(|(_, probe_gi)| probe_gi).filter(|_| has_gi);
        let looks_up_gi = has_gi && !instances.data.is_empty();
        globals.has_gi_lookup = u32::from(looks_up_gi);
        self.light_buffers
            .write(gpu, &camera, &lights, &decals, &mut globals);
        let has_occlusion = ScreenOcclusion::is_wanted(scene);
        globals.has_screen_occlusion = u32::from(has_occlusion);
        let reflected_picture = self
            .targets
            .post_process
            .last_picture()
            .filter(|_| ScreenReflections::is_wanted(scene));
        globals.has_screen_reflection = u32::from(reflected_picture.is_some());
        let singles = instances.singles.iter();
        let glass: Vec<_> = singles.filter(|draw| draw.is_transparent).collect();
        let glass_reflects = reflected_picture.is_some() && !glass.is_empty();
        globals.has_reflection_depth = u32::from(glass_reflects);
        let toon = &scene.toon.shading;
        let toon_passes = ToonPasses::of_frame(toon, &instances);
        fill_toon_globals(&mut globals, toon, toon_passes, size.1);
        world.toon_images.update(gpu, &scene.toon.ramp_rows);
        if glass_reflects {
            self.targets.surfaces.prepare_reflector_depth(gpu, size);
        }
        self.targets.toon.prepare(gpu, size, toon_passes);
        let has_toon = instances.toon_count > 0;
        world.sun_shadows.set_marks_characters(gpu, has_toon);
        world
            .local_shadows
            .set_marks_characters(gpu, has_toon && lights.has_shadowed_key_light());
        let local_characters = world.local_shadows.characters();
        globals.has_cascade_caster_maps = u32::from(has_toon);
        globals.has_local_caster_maps = u32::from(local_characters.is_some());
        globals.has_scene_behind_color = u32::from(looks_behind);
        world.sky_cover.fill(&mut globals);
        globals.has_fog_params = u32::from(world.fog.is_in_frame());
        self.buffers.globals.write(gpu, &[globals]);
        self.buffers.instances.write(gpu, &instances.data);
        let instance_buffer = &self.buffers.instances.buffer;
        world
            .particles
            .record_meshes(gpu, &mut encoder, instance_buffer)?;

        let mut of_scene = vec![
            ("Globals", (&self.buffers.globals.buffer).into()),
            ("Instances", instance_buffer.into()),
            ("Materials", self.assets.materials.upload(gpu).into()),
            (
                "ExtraVertices",
                (&self.assets.geometry.extra_vertices.buffer).into(),
            ),
            ("MeshCopies", (&self.assets.copies.buffer).into()),
            ("DeformedVertices", (&world.deform.moved.buffer).into()),
            ("FogParams", world.fog.params().into()),
            ("Exposure", world.post_process.exposure().into()),
        ];
        of_scene.extend(self.light_buffers.bindings());
        of_scene.extend(probe_gi.map(ProbeGi::volumes));
        let scene_group = layouts.shared_group(1)?.bind(gpu, "scene", &of_scene)?;
        let cubes = world.sky_light.cubes();
        let depth = &self.targets.surfaces.depth.read_view;
        let mut lighting = vec![
            ("ShadowArray", world.sun_shadows.maps().into()),
            ("SkyCube", (&cubes.sky.view).into()),
            ("IrradianceCube", (&cubes.irradiance.view).into()),
            ("PrefilteredCube", (&cubes.prefiltered.view).into()),
            ("BrdfLut", world.sky_light.brdf().into()),
            ("SkyTable", world.sky_light.sky_table().into()),
            ("AirTable", world.sky_light.air_table().into()),
            ("CloudNoise", world.sky_light.cloud_noise().into()),
            ("SkyCover", world.sky_cover.map().into()),
            ("FogIntegrated", world.fog.in_front_of_cells()),
            (
                "AreaLightTable",
                self.light_buffers.area_light_table().into(),
            ),
        ];
        if let Some(maps) = world.sun_shadows.characters() {
            lighting.push(("CascadeCasterMaps", maps.into()));
        }
        if let Some(map) = world.local_shadows.characters() {
            lighting.push(("LocalCasterMaps", map.into()));
        }
        lighting.push(("ToonRampAtlas", world.toon_images.ramps().into()));
        lighting.push(("ToonMatCap", world.toon_images.mat_cap().into()));
        if let Some(atlas) = world.local_shadows.atlas() {
            lighting.push(("LocalShadowAtlas", atlas.into()));
        }
        lighting.extend(probe_gi.iter().flat_map(|gi| gi.light()));
        let layout = layouts.shared_group(2)?;
        let shared = |lighting: &[(&str, BindResource<'_>)]| -> Result<SharedGroups> {
            let lighting = layout.bind(gpu, "lighting", lighting)?;
            Ok(SharedGroups {
                groups: [table.clone(), scene_group.clone(), lighting],
                rays: None,
            })
        };
        let mut before_view = shared(&lighting)?;
        lighting.push(("PrepassDepth", depth.into()));
        self.timer.lap(&mut encoder, "sky light");
        let post = &scene.post_process;
        let culls_hidden = post.gpu_culling_enabled
            && post.occlusion_culling_enabled
            && !instances.data.is_empty();
        let mut views = shadow_cull_views(&cascades, &lights.shadow_views);
        if !culls_hidden {
            views.extend(main_cull_views(&view, instances.has_kind));
        }
        views.extend(toon_cull_views(&view, toon_passes));
        views.extend(world.sky_cover.cull_views());
        world.culling.record(
            gpu,
            &mut encoder,
            &before_view,
            &views,
            instances.data.len() as u32,
            scene.post_process.gpu_culling_enabled,
        )?;
        if culls_hidden {
            world.occlusion_culling.record_early(
                gpu,
                &mut encoder,
                &before_view,
                &world.culling,
                &view,
            )?;
        }
        world.sun_shadows.record(
            &mut encoder,
            &before_view,
            &self.assets.geometry,
            &world.culling,
            &cascades,
        );
        world.sky_cover.record(
            &mut encoder,
            &before_view,
            &self.assets.geometry,
            &world.culling,
            world.sun_shadows.casters(),
        );
        world.local_shadows.record(
            &mut encoder,
            &before_view,
            &self.assets.geometry,
            &world.culling,
            &lights.shadow_views,
        );
        self.timer.lap(&mut encoder, "shadows");
        let draws = SurfaceDraws {
            geometry: &self.assets.geometry,
            culling: &world.culling,
            instances: &instances,
            has_late: culls_hidden,
            mode,
        };
        let targets = &self.targets.surfaces;
        let mut commands = Vec::new();
        if let (Some(ray_scene), Some((sun, probe_gi))) = (&mut ray_scene, ray_passes) {
            let built = ray_scene.record(
                gpu,
                &mut encoder,
                &self.assets.geometry,
                &instances,
                rays_hit_characters,
            )?;
            let next = gpu
                .device
                .create_command_encoder(&wgpu::CommandEncoderDescriptor::default());
            commands.extend([std::mem::replace(&mut encoder, next).finish(), built]);
            before_view.rays =
                Some(ray_scene.group(gpu, sun.trace_pipeline(), &self.assets.geometry)?);
            if has_gi && !self.settled_light.is_settled(needed_light_frames) {
                probe_gi.record(gpu, &mut encoder, &before_view)?;
            }
        }
        self.timer.lap(&mut encoder, "rays");
        if purpose == FramePurpose::Light {
            self.timer.finish(gpu, &mut encoder);
            commands.push(encoder.finish());
            self.last_commands = self.gpu.queue.submit(commands);
            self.timer.submitted();
            self.settled_light
                .count_frame(scene, &instances, self.assets.materials.revision);
            return Ok(());
        }
        world
            .surfaces
            .record_depth(&mut encoder, &before_view, &draws, targets, Moment::Early);
        if culls_hidden {
            world.occlusion_culling.record_late(
                gpu,
                &mut encoder,
                &before_view,
                &world.culling,
                depth,
                size,
            )?;
            world
                .surfaces
                .record_depth(&mut encoder, &before_view, &draws, targets, Moment::Late);
        }
        let toon_depths = &self.targets.toon;
        world.toon.record_depths(
            &mut encoder,
            &before_view,
            &draws,
            targets,
            toon_depths,
            toon_passes,
        );
        for (name, wanted, target) in [
            ("ToonHairDepth", toon_passes.hair_depth, &toon_depths.hair),
            ("ToonFaceDepth", toon_passes.face_depth, &toon_depths.face),
            ("ToonLidDepth", toon_passes.lid_depth, &toon_depths.lids),
        ] {
            if let Some(target) = target.as_ref().filter(|_| wanted) {
                lighting.push((name, (&target.read_view).into()));
            }
        }
        self.timer.lap(&mut encoder, "depth");
        if let Some((sun, _)) = ray_passes.filter(|_| traces_sun) {
            let own = &self.targets.sun_visibility;
            sun.record(gpu, &mut encoder, &before_view, &view, depth, own)?;
            lighting.push(("SunVisibility", own.finished().into()));
        }
        if has_occlusion {
            let own = &self.targets.occlusion;
            world
                .occlusion
                .record(gpu, &mut encoder, scene, &view, depth, own)?;
            lighting.push(("ScreenOcclusion", (&own.finished.read_view).into()));
        }
        let normal_roughness = &targets.normal_roughness.read_view;
        if reflected_picture.is_some() || looks_up_gi {
            world
                .surfaces
                .record_normal_roughness(&mut encoder, &before_view, &draws, targets);
        }
        if let Some(gi) = probe_gi.filter(|_| looks_up_gi) {
            let target = &self.targets.gi_lookup;
            gi.look_up(
                gpu,
                &mut encoder,
                &before_view,
                &view,
                depth,
                normal_roughness,
                target,
            )?;
            lighting.push(("GiLookup", (&target.read_view).into()));
        }
        if let Some(last_picture) = reflected_picture {
            let glass_depth = targets.reflector_depth.as_ref();
            let glass_depth = glass_depth.filter(|_| glass_reflects);
            if let Some(glass_depth) = glass_depth {
                world.surfaces.record_glass_normal_roughness(
                    &mut encoder,
                    &before_view,
                    &draws,
                    targets,
                    glass_depth,
                    &glass,
                );
                lighting.push(("ReflectionDepth", (&glass_depth.read_view).into()));
            }
            let inputs = ReflectionInputs {
                depth: glass_depth.map_or(depth, |glass| &glass.read_view),
                normal_roughness,
                last_picture,
            };
            world.reflections.record(
                gpu,
                &mut encoder,
                &before_view,
                scene,
                &view,
                &inputs,
                &mut self.targets.reflections,
            )?;
            lighting.push(("ScreenReflection", self.targets.reflections.newest().into()));
        } else {
            self.targets.reflections.forget();
        }
        self.timer.lap(&mut encoder, "screen lighting");
        let behind = &self.targets.surfaces.behind.view;
        lighting.push(("SceneBehindColor", behind.into()));
        let of_view = shared(&lighting)?;
        world
            .surfaces
            .record_lit(&mut encoder, &of_view, &draws, targets);
        if toon_passes.outline {
            world
                .toon
                .record_outline(&mut encoder, &before_view, &draws, targets);
        }
        let drops = if view.shows_air {
            falling_drops(&scene.weather)
        } else {
            Vec::new()
        };
        let lets_through = toon_passes.eyes_through_hair || !runs.is_empty() || !drops.is_empty();
        if lets_through {
            clear(&mut encoder, &targets.reactive.view);
        }
        if toon_passes.eyes_through_hair {
            record_eyes_through_hair(
                &mut encoder,
                &of_view,
                &draws,
                targets,
                world.surfaces.through_hair(mode),
            );
        }
        self.timer.lap(&mut encoder, "surfaces");
        let has_air = globals.has_air_table != 0;
        world.fog.record_cells(gpu, &mut encoder, &before_view)?;
        if world.fog.is_in_frame() || has_air {
            let color = &targets.color.view;
            world
                .fog
                .record(gpu, &mut encoder, &of_view, depth, color)?;
        }
        world
            .particles
            .record_sprites(gpu, &mut encoder, &of_view, depth)?;
        self.timer.lap(&mut encoder, "fog");
        if looks_behind {
            targets.copy_behind(&mut encoder);
        }
        let shift = &self.targets.shift;
        if !scene.particle_emitters.is_empty() {
            clear(&mut encoder, &shift.view);
        }
        let mut particle_runs = 0..;
        for run in &runs {
            match run {
                TransparentRun::Surfaces(places) => {
                    let run: Vec<_> = places
                        .iter()
                        .map(|&place| &instances.singles[place])
                        .collect();
                    world.surfaces.record_transparent(
                        &mut encoder,
                        &of_view,
                        &draws,
                        targets,
                        &run,
                    );
                }
                TransparentRun::Emitters(_) => {
                    if let Some(run) = particle_runs.next() {
                        world.particles.record_run(
                            &mut encoder,
                            &of_view,
                            run,
                            targets,
                            &shift.view,
                        );
                    }
                }
            }
        }
        let bends_view = |emitter: &ParticleEmitter| emitter.refraction_strength > 0.0;
        let color = if scene.particle_emitters.iter().any(bends_view) {
            world
                .particle_refraction
                .record(gpu, &mut encoder, &targets.color, &shift.read_view)?
        } else {
            &targets.color
        };
        world.precipitation.record(
            gpu,
            &mut encoder,
            &of_view,
            &drops,
            depth,
            &color.view,
            &targets.reactive.view,
        )?;
        self.timer.lap(&mut encoder, "transparent surfaces");
        let inputs = PictureInputs {
            view: &view,
            delta_sec: scene.delta_sec,
            depth: &targets.depth.read_view,
            velocity: &targets.velocity.read_view,
            reactive: lets_through.then_some(&targets.reactive.view),
        };
        world.post_process.record(
            &self.gpu,
            &mut encoder,
            &scene.post_process,
            &inputs,
            &color.read_view,
            &mut self.targets.post_process,
        )?;
        self.timer.lap(&mut encoder, "post processing");
        let display = self.targets.post_process.display();
        world.selection_outline.record(
            gpu,
            &mut encoder,
            &before_view,
            &self.assets.geometry,
            &instances,
            &view,
            display,
        )?;
        world.debug_lines.record(
            gpu,
            &mut encoder,
            &scene.debug_lines,
            &view,
            &targets.depth,
            display,
        );
        self.passes.screen.ui_overlay.record(
            gpu,
            &mut encoder,
            &scene.ui,
            &mut self.ui_textures,
            display,
            None,
        )?;
        self.timer.lap(&mut encoder, "overlays");
        self.timer.finish(gpu, &mut encoder);
        commands.push(encoder.finish());
        self.last_commands = self.gpu.queue.submit(commands);
        self.timer.submitted();
        self.shows_tools = false;
        if purpose == FramePurpose::Settling && has_gi {
            self.settled_light
                .count_frame(scene, &instances, self.assets.materials.revision);
        }
        self.last_frame = Some(LastFrame {
            view: now,
            temporal_frame,
            camera_cut_key: scene.camera_cut_key,
        });
        Ok(())
    }

    /// While there is nothing yet to draw the world with.
    fn draw_ui_alone(&mut self, ui: &UiDrawList) -> Result<()> {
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
            g: 0.10,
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
        self.gpu.end_frame(self.last_commands.take())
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

fn shadow_cull_views(
    cascades: &ShadowCascades,
    local_shadows: &[LocalShadowView],
) -> Vec<CullView> {
    let mut views = Vec::new();
    for (cascade, view_projection) in (0..).zip(&cascades.view_projections) {
        let frustum = Frustum::new(view_projection).without_near_side();
        for casters in [CasterKind::Solid, CasterKind::Shaded] {
            views.push(CullView {
                list: DrawList::SunShadow { cascade, casters },
                frustum,
                leaves_out_light_sources: false,
            });
        }
    }
    for (index, shadow) in (0..).zip(local_shadows) {
        let frustum = Frustum::new(&shadow.view_projection);
        for casters in [CasterKind::Solid, CasterKind::Shaded] {
            views.push(CullView {
                list: DrawList::LocalShadow { index, casters },
                frustum,
                leaves_out_light_sources: shadow.leaves_out_light_sources,
            });
        }
    }
    views
}

fn main_cull_views(
    view: &FrameView,
    has_kind: [bool; SurfaceKind::COUNT],
) -> impl Iterator<Item = CullView> {
    let frustum = Frustum::new(&view.view_projection);
    SurfaceKind::all()
        .filter(move |kind| has_kind[kind.index() as usize])
        .map(move |kind| CullView {
            list: DrawList::Surfaces(kind, Moment::Early),
            frustum,
            leaves_out_light_sources: false,
        })
}

fn toon_cull_views(view: &FrameView, passes: ToonPasses) -> impl Iterator<Item = CullView> {
    let frustum = Frustum::new(&view.view_projection);
    let lists = [
        (DrawList::ToonOutline, passes.outline),
        (DrawList::ToonHair, passes.hair_depth),
    ];
    let wanted = lists.into_iter().filter(|(_, is_wanted)| *is_wanted);
    wanted.map(move |(list, _)| CullView {
        list,
        frustum,
        leaves_out_light_sources: false,
    })
}

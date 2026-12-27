use std::collections::HashMap;

use crate::pass_set::PassSet;
use plana_asset::asset_manager::AssetManager;
use plana_asset::texture::Texture;
use plana_core::engine_assets::CLOUD_TOWERS_TEXTURE;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_object;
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
use crate::passes::ray_scene::SceneRays;
use crate::passes::rect_light_visibility::{RectLightVisibility, RectLightVisibilityTargets};
use crate::passes::reflection_probes::{CaptureInputs, ReflectionProbeCounts};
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
use crate::reflection_probes::AroundProbes;
use crate::scene::{ParticleEmitter, RenderScene};
use crate::settings::AntiAliasingMode;
use crate::settled_light::SettledLight;
use crate::shadow_cascades::ShadowCascades;
use crate::toon::{ToonPasses, fill_toon_globals};
use crate::transparent_order::{TransparentRun, transparent_runs};
use crate::ui_textures::{SCENE_PICTURE, UiTextures};
use crate::uploads::Urgency;
use crate::wind::BlowingWind;

/// Images in the size of the view.
struct Targets {
    size: (u32, u32),
    surfaces: SurfaceTargets,
    toon: ToonTargets,
    /// How far particles bend the view.
    shift: TargetTexture,
    sun_visibility: SunVisibilityTargets,
    /// Once there is such a light.
    rect_light_visibility: Option<RectLightVisibilityTargets>,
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
            rect_light_visibility: None,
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

/// How much there was to do in a frame.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct FrameCounts {
    pub instances: u32,
    /// Of meshes that stand in the scene many times, those near enough to be seen.
    pub mesh_copies: u32,
    /// Moved by bones and morph targets.
    pub deformed_vertices: u32,
    /// Structures for rays, without those that only follow a new pose.
    pub built_ray_meshes: u32,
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

    /// Light and reflection probes start dark again, for a scene that may give its volumes and probes the ids of others.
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
        let anisotropy = scene.post_process.texture_max_anisotropy.clamp(1, 16);
        if self.gpu.set_material_anisotropy(anisotropy as u16) {
            self.assets.textures.forget_group();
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
        let traces_shadows = world.rays.is_some() && traces_shadows(scene);
        let traces_sun = traces_shadows && scene.environment.sun_intensity > 0.0;
        let traces_rect_lights =
            traces_shadows && RectLightVisibility::is_wanted(&scene.local_lights);
        let traces_reflections = world.rays.is_some() && ScreenReflections::is_wanted(scene);
        // Those to the sun hit only what throws a shadow into the picture.
        let rays_go_anywhere = traces_rect_lights || traces_reflections;
        let rays_hit_characters =
            rays_go_anywhere || traces_sun && scene.environment.sun_intensity_below_clouds() > 0.0;
        self.assets.begin_frame(&scene.material_overrides);
        let mut slots = SlotFinder {
            assets: &mut self.assets,
            gpu,
            manager,
        };
        let captured_probe = world.reflection_probes.next(scene);
        let lights = LocalLights::of_scene(scene, &camera, captured_probe, &mut slots);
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
                reaches_everything: rays_go_anywhere || !scene.post_process.gpu_culling_enabled,
            },
            manager,
        };
        let mut instances = Instances::new(&source, &mut self.assets);
        let moved_count = instances.deform.vertex_count;
        let geometry = &mut self.assets.geometry;
        let first_moved = world.deform.reserve(gpu, geometry, moved_count)?;
        instances.place_deformed(first_moved);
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
        world.fog.prepare(gpu, scene, &view, &lights.beams);
        let water_steps = &scene.water_steps;
        world
            .water_ripples
            .record(gpu, &mut encoder, water_steps, camera.world_origin)?;

        let mut singles = instances.singles.iter();
        let looks_behind = singles.any(|draw| draw.is_transparent && draw.custom_shader.is_some());
        let copies = instances
            .data
            .iter()
            .filter(|one| one.first_copy != u32::MAX);
        self.frame_counts = FrameCounts {
            instances: instances.data.len() as u32,
            mesh_copies: copies.map(|group| group.copy_count).sum(),
            deformed_vertices: moved_count,
            built_ray_meshes: 0,
        };
        let has_objects = !instances.data.is_empty();
        let traces_sun = traces_sun && has_objects;
        let traces_rect_lights = traces_rect_lights && has_objects;
        let reflected_picture = self
            .targets
            .post_process
            .last_picture()
            .filter(|_| ScreenReflections::is_wanted(scene));
        let traces_reflections = traces_reflections && reflected_picture.is_some();
        let mut globals = scene_globals(scene, &view, &cascades, resolution, &world.sky_light);
        self.wind.blow(&scene.wind, !first_frame);
        self.wind.fill(&scene.wind, &mut globals);
        globals.rays_miss_casters = u32::from(instances.has_copies_with_shadows);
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
            .filter(|_| traces_sun || traces_rect_lights || traces_reflections || has_gi)
            .map(|rays| {
                let shadows = (&rays.sun_visibility, &rays.rect_light_visibility);
                (&mut rays.scene, (shadows, &rays.probe_gi))
            })
            .unzip();
        let (shadow_rays, probe_gi) = ray_passes.unzip();
        let probe_gi = probe_gi.filter(|_| has_gi);
        let looks_up_gi = has_gi && has_objects;
        self.light_buffers
            .write(gpu, &camera, &lights, &decals, &mut globals);
        world.sky_cover.fill(&mut globals);
        world.water_ripples.fill(&mut globals, camera.world_origin);
        let sea_vertices = instances.deform.sea_vertex_base;
        let sea_vertices = sea_vertices.map(|place| (first_moved + place, place));
        world
            .sea
            .prepare(gpu, scene, &view, sea_vertices, &mut globals);
        let around = AroundProbes {
            to_sun,
            sky_changes: world.sky_light.changes,
            has_new_assets: self.assets.has_uploaded(),
            gi: probe_gi.and_then(ProbeGi::around_reflection_probes),
        };
        // From here on the globals get what only this view has, and captures do not.
        world.reflection_probes.prepare(
            gpu,
            scene,
            &around,
            &lights.lights_around_probe,
            &mut globals,
        );
        globals.has_sun_visibility = u32::from(traces_sun);
        globals.has_rect_light_diffuse = u32::from(traces_rect_lights);
        globals.has_gi_lookup = u32::from(looks_up_gi);
        globals.has_prepass_depth = 1;
        let has_occlusion = ScreenOcclusion::is_wanted(scene);
        globals.has_screen_occlusion = u32::from(has_occlusion);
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
        globals.has_fog_params = u32::from(world.fog.is_in_frame());
        self.buffers.globals.write(gpu, &[globals]);
        self.buffers.instances.write(gpu, &instances.data);
        let instance_buffer = &self.buffers.instances.buffer;
        if let Some(ray_scene) = &mut ray_scene {
            ray_scene.place(gpu, &self.assets.geometry, &instances, rays_hit_characters);
        }
        let ray_instances = ray_scene.as_deref().map(SceneRays::instances);
        world
            .particles
            .record_meshes(gpu, &mut encoder, instance_buffer, ray_instances)?;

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
        of_scene.push(world.reflection_probes.table());
        let scene_layout = layouts.shared_group(1)?;
        let scene_group = scene_layout.bind(gpu, "scene", &of_scene)?;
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
            ("WaterRipple", world.water_ripples.heights().into()),
            ("FogIntegrated", world.fog.in_front_of_cells()),
            (
                "AreaLightTable",
                self.light_buffers.area_light_table().into(),
            ),
        ];
        lighting.extend(world.sea.bindings());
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
        lighting.extend(world.reflection_probes.light());
        let layout = layouts.shared_group(2)?;
        let shared = |lighting: &[(&str, BindResource<'_>)]| -> Result<SharedGroups> {
            let lighting = layout.bind(gpu, "lighting", lighting)?;
            Ok(SharedGroups {
                groups: [table.clone(), scene_group.clone(), lighting],
                rays: None,
            })
        };
        let mut before_view = shared(&lighting)?;
        world.sea.record(
            gpu,
            &mut encoder,
            &before_view,
            &self.assets.geometry,
            &world.deform.moved.buffer,
        )?;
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
        views.extend(world.reflection_probes.cull_views());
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
        if let (Some(ray_scene), Some((sun, _))) = (&mut ray_scene, shadow_rays) {
            let built = ray_scene.build(gpu, &mut encoder, &self.assets.geometry)?;
            self.frame_counts.built_ray_meshes = ray_scene.built_count;
            let next = gpu
                .device
                .create_command_encoder(&wgpu::CommandEncoderDescriptor::default());
            commands.extend([std::mem::replace(&mut encoder, next).finish(), built]);
            before_view.rays =
                Some(ray_scene.group(gpu, sun.trace_pipeline(), &self.assets.geometry)?);
            if let Some(probe_gi) = probe_gi
                && !self.settled_light.is_settled(needed_light_frames)
            {
                probe_gi.record(gpu, &mut encoder, &before_view)?;
            }
        }
        self.timer.lap(&mut encoder, "rays");
        let capture = CaptureInputs {
            shared: &before_view,
            scene_layout,
            of_scene: &of_scene,
            surfaces: &world.surfaces,
            draws: &draws,
            sky_light: &world.sky_light,
            sample_count: scene.post_process.advanced.sky_light_sample_count * 4,
        };
        world
            .reflection_probes
            .record(gpu, &mut encoder, &capture)?;
        self.timer.lap(&mut encoder, "reflection probes");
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
        if let Some((sun, _)) = shadow_rays.filter(|_| traces_sun) {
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
        if reflected_picture.is_some() || looks_up_gi || traces_rect_lights {
            world
                .surfaces
                .record_normal_roughness(&mut encoder, &before_view, &draws, targets);
        }
        if let Some((_, rect_lights)) = shadow_rays.filter(|_| traces_rect_lights) {
            let own = self
                .targets
                .rect_light_visibility
                .get_or_insert_with(|| RectLightVisibilityTargets::new(gpu, size));
            rect_lights.record(
                gpu,
                &mut encoder,
                &before_view,
                &view,
                depth,
                normal_roughness,
                own,
            )?;
            lighting.push(("RectLightDiffuse", own.diffuse().into()));
            lighting.push(("RectLightSpecular", own.specular().into()));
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
        let camera = scene.camera;
        self.assets.begin_frame(&scene.material_overrides);
        let mut slots = SlotFinder {
            assets: &mut self.assets,
            gpu,
            manager,
        };
        LocalLights::of_scene(scene, &camera, None, &mut slots);
        Decals::of_scene(scene, &camera, &mut slots);
        let source = InstanceSource {
            gpu,
            scene,
            camera,
            previous_camera: camera.world_origin,
            picture_height: self.targets.size.1,
            sight: Sight {
                camera: Frustum::new(&camera.camera_relative_view_projection()),
                to_sun: safe_normalize(scene.direction_to_sun, Vec3::UP),
                lights_with_shadows: Vec::new(),
                reaches_everything: true,
            },
            manager,
        };
        let instances = Instances::new(&source, &mut self.assets);
        let mode = scene.post_process.visualization_mode;
        self.waits_for_surface_code = !world
            .surfaces
            .prepare(gpu, files, &instances, mode, false)?;
        Ok(!self.has_assets_left())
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
            "Instances": counts.instances,
            "MeshCopies": counts.mesh_copies,
            "DeformedVertices": counts.deformed_vertices,
            "BuiltRayMeshes": counts.built_ray_meshes,
            "ReflectionProbes": json_object! {
                "InUse": probes.in_use, "Captures": probes.captures,
            },
            "LiveParticles": particles.map(|counts| counts.values().sum::<u32>()),
            "AssetsLeft": self.has_assets_left(),
        }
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

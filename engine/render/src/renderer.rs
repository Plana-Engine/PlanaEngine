use plana_asset::asset_manager::AssetManager;
use plana_asset::texture::Texture;
use plana_core::error::Result;
use plana_core::math::{Vec2, Vec3, safe_normalize};
use plana_core::ui_draw::UiDrawList;
use plana_rhi::wgpu;
use plana_rhi::{BindResource, Gpu, StorageBuffer, TargetTexture};

use crate::assets::GpuAssets;
use crate::draw_lists::{CasterKind, DrawList, SurfaceKind};
use crate::frustum::Frustum;
use crate::globals::{FrameView, PreviousView, scene_globals};
use crate::gpu_types::{GpuInstanceData, GpuSceneGlobals};
use crate::instances::{InstanceSource, Instances, Sight};
use crate::passes::SharedGroups;
use crate::passes::culling::{CullView, Culling};
use crate::passes::debug_lines::DebugLines;
use crate::passes::deform::Deform;
use crate::passes::selection_outline::SelectionOutline;
use crate::passes::shadows::SunShadows;
use crate::passes::sky_light::SkyLight;
use crate::passes::surfaces::{SurfaceDraws, SurfaceTargets, Surfaces};
use crate::passes::taa;
use crate::passes::tone_mapping::DISPLAY_FORMAT;
use crate::passes::ui_overlay::UiOverlay;
use crate::post_process::{PictureInputs, PostProcess, PostProcessTargets};
use crate::scene::RenderScene;
use crate::settings::AntiAliasingMode;
use crate::shadow_cascades::ShadowCascades;
use crate::ui_textures::{SCENE_PICTURE, UiTextures};

/// Images in the size of the view.
struct Targets {
    size: (u32, u32),
    surfaces: SurfaceTargets,
    post_process: PostProcessTargets,
}

impl Targets {
    fn new(gpu: &Gpu, size: (u32, u32)) -> Self {
        Self {
            size,
            surfaces: SurfaceTargets::new(gpu, size),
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

pub struct Renderer {
    gpu: Gpu,
    assets: GpuAssets,
    deform: Deform,
    buffers: FrameBuffers,
    sky_light: SkyLight,
    culling: Culling,
    sun_shadows: SunShadows,
    surfaces: Surfaces,
    post_process: PostProcess,
    selection_outline: SelectionOutline,
    debug_lines: DebugLines,
    ui_overlay: UiOverlay,
    ui_textures: UiTextures,
    targets: Targets,
    /// The window of the tools, once they draw one.
    window: Option<TargetTexture>,
    last_frame: Option<LastFrame>,
}

impl Renderer {
    pub fn new(gpu: Gpu) -> Result<Self> {
        Ok(Self {
            assets: GpuAssets::new(&gpu)?,
            deform: Deform::new(&gpu)?,
            buffers: FrameBuffers {
                globals: StorageBuffer::new(&gpu, "globals"),
                instances: StorageBuffer::new(&gpu, "instances"),
            },
            sky_light: SkyLight::new(&gpu)?,
            culling: Culling::new(&gpu)?,
            sun_shadows: SunShadows::new(&gpu)?,
            surfaces: Surfaces::new(&gpu)?,
            post_process: PostProcess::new(&gpu)?,
            selection_outline: SelectionOutline::new(&gpu)?,
            debug_lines: DebugLines::new(&gpu)?,
            ui_overlay: UiOverlay::new(&gpu)?,
            ui_textures: UiTextures::new(&gpu),
            targets: Targets::new(&gpu, (1, 1)),
            window: None,
            last_frame: None,
            gpu,
        })
    }

    /// The next frame takes nothing from the ones before it.
    pub fn forget_last_frame(&mut self) {
        self.last_frame = None;
        self.post_process
            .forget_last_frame(&mut self.targets.post_process);
    }

    pub fn draw(
        &mut self,
        scene: &RenderScene,
        manager: &AssetManager,
        (width, height): (u32, u32),
    ) -> Result<()> {
        let size = (width.max(1), height.max(1));
        if self.targets.size != size {
            self.targets = Targets::new(&self.gpu, size);
            let display = &self.targets.post_process.display().texture;
            self.ui_textures.set(SCENE_PICTURE, display);
        }
        let is_other_shot = |last: LastFrame| last.camera_cut_key != scene.camera_cut_key;
        if self.last_frame.is_some_and(is_other_shot) {
            self.forget_last_frame();
        }
        let gpu = &self.gpu;
        let mut encoder = gpu
            .device
            .create_command_encoder(&wgpu::CommandEncoderDescriptor::default());
        let to_sun = safe_normalize(scene.direction_to_sun, Vec3::UP);
        let first_frame = self.last_frame.is_none();
        self.sky_light
            .record(gpu, &mut encoder, scene, to_sun, first_frame)?;
        self.sun_shadows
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
        };
        let resolution = self.sun_shadows.resolution();
        let cascades = ShadowCascades::new(&camera, to_sun, &scene.environment, resolution);
        self.assets.begin_frame(&scene.material_overrides);
        let source = InstanceSource {
            gpu,
            scene,
            camera,
            previous_camera: view.previous.camera,
            picture_height: size.1,
            sight: Sight {
                camera: Frustum::new(&view.view_projection),
                to_sun,
                lights_with_shadows: Vec::new(),
                reaches_everything: !scene.post_process.gpu_culling_enabled,
            },
            manager,
        };
        let mut instances = Instances::new(&source, &mut self.assets);
        let moved_count = instances.deform.vertex_count;
        let geometry = &mut self.assets.geometry;
        instances.place_deformed(self.deform.reserve(gpu, geometry, moved_count)?);
        self.deform
            .record(gpu, &mut encoder, geometry, scene, &instances.deform)?;
        self.surfaces
            .prepare(gpu, manager.files().as_ref(), &instances);
        let transparent = instances.transparent();
        let looks_behind = transparent.iter().any(|draw| draw.custom_shader.is_some());
        let mut globals = scene_globals(scene, &view, &cascades, resolution, &self.sky_light);
        globals.has_prepass_depth = 1;
        globals.has_scene_behind_color = u32::from(looks_behind);
        self.buffers.globals.write(gpu, &[globals]);
        self.buffers.instances.write(gpu, &instances.data);

        let layouts = self.surfaces.lit_pipeline();
        let table = layouts.shared_group(0)?;
        let table = self.assets.textures.group(gpu, table)?;
        let scene_group = layouts.shared_group(1)?.bind(
            gpu,
            "scene",
            &[
                ("Globals", (&self.buffers.globals.buffer).into()),
                ("Instances", (&self.buffers.instances.buffer).into()),
                ("Materials", self.assets.materials.upload(gpu).into()),
                (
                    "ExtraVertices",
                    (&self.assets.geometry.extra_vertices.buffer).into(),
                ),
                ("MeshCopies", (&self.assets.copies.buffer).into()),
                ("DeformedVertices", (&self.deform.moved.buffer).into()),
                ("Exposure", self.post_process.exposure().into()),
            ],
        )?;
        let cubes = self.sky_light.cubes();
        let depth = &self.targets.surfaces.depth.read_view;
        let lighting = [
            ("ShadowArray", self.sun_shadows.maps().into()),
            ("SkyCube", (&cubes.sky.view).into()),
            ("IrradianceCube", (&cubes.irradiance.view).into()),
            ("PrefilteredCube", (&cubes.prefiltered.view).into()),
            ("BrdfLut", self.sky_light.brdf().into()),
            ("SkyTable", self.sky_light.sky_table().into()),
            ("AirTable", self.sky_light.air_table().into()),
            ("PrepassDepth", depth.into()),
            (
                "SceneBehindColor",
                (&self.targets.surfaces.behind.view).into(),
            ),
        ];
        let layout = layouts.shared_group(2)?;
        let images_of_view = 2;
        let shared = |lighting: &[(&str, BindResource<'_>)]| -> Result<SharedGroups> {
            let lighting = layout.bind(gpu, "lighting", lighting)?;
            Ok(SharedGroups {
                groups: [table.clone(), scene_group.clone(), lighting],
            })
        };
        let before_view = shared(&lighting[..lighting.len() - images_of_view])?;
        let of_view = shared(&lighting)?;
        let views = cull_views(&view, &cascades, instances.has_kind);
        self.culling.record(
            gpu,
            &mut encoder,
            &before_view,
            &views,
            instances.data.len() as u32,
            scene.post_process.gpu_culling_enabled,
        )?;
        self.sun_shadows.record(
            &mut encoder,
            &before_view,
            &self.assets.geometry,
            &self.culling,
            &cascades,
        );
        let draws = SurfaceDraws {
            geometry: &self.assets.geometry,
            culling: &self.culling,
            instances: &instances,
        };
        let targets = &self.targets.surfaces;
        self.surfaces
            .record_depth(&mut encoder, &before_view, &draws, targets);
        self.surfaces
            .record_lit(&mut encoder, &of_view, &draws, targets);
        if !transparent.is_empty() {
            targets.start_transparent(&mut encoder, looks_behind);
            self.surfaces
                .record_transparent(&mut encoder, &of_view, &draws, targets, &transparent);
        }
        let inputs = PictureInputs {
            view: &view,
            delta_sec: scene.delta_sec,
            depth: &targets.depth.read_view,
            velocity: &targets.velocity.read_view,
            reactive: (!transparent.is_empty()).then_some(&targets.reactive.view),
        };
        self.post_process.record(
            &self.gpu,
            &mut encoder,
            &scene.post_process,
            &inputs,
            &targets.color.read_view,
            &mut self.targets.post_process,
        )?;
        let display = self.targets.post_process.display();
        self.selection_outline.record(
            gpu,
            &mut encoder,
            &before_view,
            &self.assets.geometry,
            &instances,
            &view,
            display,
        )?;
        self.debug_lines.record(
            gpu,
            &mut encoder,
            &scene.debug_lines,
            &view,
            &targets.depth,
            display,
        );
        self.ui_overlay.record(
            gpu,
            &mut encoder,
            &scene.ui,
            &mut self.ui_textures,
            display,
            None,
        )?;
        self.gpu.queue.submit([encoder.finish()]);
        self.last_frame = Some(LastFrame {
            view: now,
            temporal_frame,
            camera_cut_key: scene.camera_cut_key,
        });
        Ok(())
    }

    /// The last frame left something out that is still loading, or that has to wait for a later frame.
    pub fn has_assets_left(&self) -> bool {
        self.assets.has_assets_left()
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
        self.ui_overlay.record(
            &self.gpu,
            &mut encoder,
            tools,
            &mut self.ui_textures,
            window,
            Some(BACKGROUND),
        )?;
        self.gpu.queue.submit([encoder.finish()]);
        Ok(())
    }

    /// A texture for a `UiDrawList`: one channel, black until something is written, for letters and videos.
    pub fn add_ui_texture(&mut self, size: (u32, u32)) -> u32 {
        self.ui_textures.add_grey(&self.gpu, size)
    }

    pub fn write_ui_texture(&self, texture: u32, pixels: &[u8]) -> Result<()> {
        self.ui_textures.write_grey(&self.gpu, texture, pixels)
    }

    pub fn add_ui_image(&mut self, image: &Texture) -> Result<u32> {
        self.ui_textures.add_image(&self.gpu, image)
    }

    pub fn remove_ui_texture(&mut self, texture: u32) {
        self.ui_textures.remove(texture);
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

    fn read(&self, TargetTexture { texture, .. }: &TargetTexture) -> Result<Picture> {
        Ok(Picture {
            width: texture.width(),
            height: texture.height(),
            rgba8: self.gpu.read_texture(texture)?,
        })
    }
}

fn cull_views(
    view: &FrameView,
    cascades: &ShadowCascades,
    has_kind: [bool; SurfaceKind::COUNT],
) -> Vec<CullView> {
    let mut views = Vec::new();
    for (cascade, view_projection) in (0..).zip(&cascades.view_projections) {
        let frustum = Frustum::new(view_projection).without_near_side();
        for casters in [CasterKind::Solid, CasterKind::Shaded] {
            let list = DrawList::SunShadow { cascade, casters };
            views.push(CullView { list, frustum });
        }
    }
    let frustum = Frustum::new(&view.view_projection);
    let present = |kind: &SurfaceKind| has_kind[kind.index() as usize];
    views.extend(SurfaceKind::all().filter(present).map(|kind| CullView {
        list: DrawList::Surfaces(kind),
        frustum,
    }));
    views
}

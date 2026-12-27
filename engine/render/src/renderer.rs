use plana_asset::texture::Texture;
use plana_core::error::Result;
use plana_core::math::{Vec2, Vec3, safe_normalize};
use plana_core::ui_draw::UiDrawList;
use plana_rhi::wgpu;
use plana_rhi::{BindResource, Gpu, StorageBuffer, TargetTexture};

use crate::camera::Projection;
use crate::draw_lists::{CasterKind, DrawList, SurfaceKind};
use crate::frustum::Frustum;
use crate::geometry::Geometry;
use crate::globals::{FrameView, PreviousView, scene_globals};
use crate::gpu_types::{GpuInstanceData, GpuSceneGlobals};
use crate::instances::Instances;
use crate::materials::MaterialTable;
use crate::passes::SharedGroups;
use crate::passes::culling::{CullView, Culling};
use crate::passes::debug_lines::DebugLines;
use crate::passes::fog::Fog;
use crate::passes::precipitation::Precipitation;
use crate::passes::reactive::ReactiveImage;
use crate::passes::selection_outline::SelectionOutline;
use crate::passes::shadows::SunShadows;
use crate::passes::sky_cover::SkyCover;
use crate::passes::sky_light::SkyLight;
use crate::passes::surfaces::{SurfaceTargets, Surfaces};
use crate::passes::taa;
use crate::passes::tone_mapping::DISPLAY_FORMAT;
use crate::passes::ui_overlay::UiOverlay;
use crate::post_process::{PictureInputs, PostProcess, PostProcessTargets};
use crate::scene::RenderScene;
use crate::settings::AntiAliasingMode;
use crate::shadow_cascades::ShadowCascades;
use crate::textures::TextureTable;
use crate::ui_textures::{SCENE_PICTURE, UiTextures};

/// Images in the size of the view.
struct Targets {
    size: (u32, u32),
    surfaces: SurfaceTargets,
    reactive: ReactiveImage,
    post_process: PostProcessTargets,
}

impl Targets {
    fn new(gpu: &Gpu, size: (u32, u32)) -> Self {
        Self {
            size,
            surfaces: SurfaceTargets::new(gpu, size),
            reactive: ReactiveImage::new(gpu, size),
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
    geometry: Geometry,
    materials: MaterialTable,
    textures: TextureTable,
    buffers: FrameBuffers,
    sky_light: SkyLight,
    culling: Culling,
    sun_shadows: SunShadows,
    sky_cover: SkyCover,
    surfaces: Surfaces,
    fog: Fog,
    precipitation: Precipitation,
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
            geometry: Geometry::new(&gpu),
            materials: MaterialTable::new(&gpu),
            textures: TextureTable::new(&gpu),
            buffers: FrameBuffers {
                globals: StorageBuffer::new(&gpu, "globals"),
                instances: StorageBuffer::new(&gpu, "instances"),
            },
            sky_light: SkyLight::new(&gpu)?,
            culling: Culling::new(&gpu)?,
            sun_shadows: SunShadows::new(&gpu)?,
            sky_cover: SkyCover::new(&gpu),
            surfaces: Surfaces::new(&gpu)?,
            fog: Fog::new(&gpu)?,
            precipitation: Precipitation::new(&gpu)?,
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
        self.fog.forget_last_frame();
        self.post_process
            .forget_last_frame(&mut self.targets.post_process);
    }

    pub fn draw(&mut self, scene: &RenderScene, (width, height): (u32, u32)) -> Result<()> {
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
        self.targets.reactive.begin_frame();
        let gpu = &self.gpu;
        let mut encoder = gpu
            .device
            .create_command_encoder(&wgpu::CommandEncoderDescriptor::default());
        let to_sun = safe_normalize(scene.direction_to_sun, Vec3::UP);
        let layouts = self.surfaces.lit_pipeline();
        let textures = self.textures.group(gpu, layouts.shared_group(0)?)?;
        let first_frame = self.last_frame.is_none();
        self.sky_light
            .record(gpu, &mut encoder, &textures, scene, to_sun, first_frame)?;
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
            shows_air: matches!(camera.projection, Projection::Perspective { .. })
                && !scene.post_process.visualization_mode.shows_values(),
        };
        let resolution = self.sun_shadows.resolution();
        let cascades = ShadowCascades::new(&camera, to_sun, &scene.environment, resolution);
        let instances =
            Instances::of_scene(scene, view.previous.camera, &self.geometry, &self.materials);
        self.sky_cover.place(&scene.weather, camera.world_origin);
        self.fog.prepare(gpu, scene, &view);
        let mut globals = scene_globals(scene, &view, &cascades, resolution, &self.sky_light);
        self.sky_cover.fill(&mut globals);
        globals.has_fog_params = u32::from(self.fog.is_in_frame());
        self.buffers.globals.write(gpu, &[globals]);
        self.buffers.instances.write(gpu, &instances.data);

        let scene_group = layouts.shared_group(1)?.bind(
            gpu,
            "scene",
            &[
                ("Globals", (&self.buffers.globals.buffer).into()),
                ("Instances", (&self.buffers.instances.buffer).into()),
                ("Materials", self.materials.buffer().into()),
                ("FogParams", self.fog.params().into()),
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
            ("CloudNoise", self.sky_light.cloud_noise().into()),
            ("SkyCover", self.sky_cover.map().into()),
            ("FogIntegrated", self.fog.in_front_of_cells()),
            ("PrepassDepth", depth.into()),
        ];
        let layout = layouts.shared_group(2)?;
        let images_of_view = 1;
        let shared = |lighting: &[(&str, BindResource<'_>)]| -> Result<SharedGroups> {
            let lighting = layout.bind(gpu, "lighting", lighting)?;
            Ok(SharedGroups {
                groups: [textures.clone(), scene_group.clone(), lighting],
            })
        };
        let before_view = shared(&lighting[..lighting.len() - images_of_view])?;
        let of_view = shared(&lighting)?;
        let mut views = cull_views(&view, &cascades, instances.has_kind);
        views.extend(self.sky_cover.cull_views());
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
            &self.geometry,
            &self.culling,
            &cascades,
        );
        self.sky_cover.record(
            &mut encoder,
            &before_view,
            &self.geometry,
            &self.culling,
            self.sun_shadows.casters(),
        );
        self.surfaces.record_depth(
            &mut encoder,
            &before_view,
            &self.geometry,
            &self.culling,
            &self.targets.surfaces,
            instances.has_kind,
        );
        self.surfaces.record_lit(
            &mut encoder,
            &of_view,
            &self.geometry,
            &self.culling,
            &self.targets.surfaces,
            instances.has_kind,
        );
        let surfaces = &self.targets.surfaces;
        self.fog.record_cells(gpu, &mut encoder, &before_view)?;
        if self.fog.is_in_frame() || globals.has_air_table != 0 {
            let (depth, color) = (&surfaces.depth.read_view, &surfaces.color.view);
            self.fog.record(gpu, &mut encoder, &of_view, depth, color)?;
        }
        if view.shows_air {
            self.precipitation.record(
                gpu,
                &mut encoder,
                &of_view,
                &scene.weather,
                &surfaces.depth.read_view,
                &surfaces.color,
                &mut self.targets.reactive,
            )?;
        }
        let inputs = PictureInputs {
            view: &view,
            delta_sec: scene.delta_sec,
            depth: &surfaces.depth.read_view,
            velocity: &surfaces.velocity.read_view,
            reactive: self.targets.reactive.view(),
        };
        self.post_process.record(
            &self.gpu,
            &mut encoder,
            &scene.post_process,
            &inputs,
            &surfaces.color.read_view,
            &mut self.targets.post_process,
        )?;
        let display = self.targets.post_process.display();
        self.selection_outline.record(
            gpu,
            &mut encoder,
            &before_view,
            &self.geometry,
            &instances,
            &view,
            display,
        )?;
        self.debug_lines.record(
            gpu,
            &mut encoder,
            &scene.debug_lines,
            &view,
            &surfaces.depth,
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

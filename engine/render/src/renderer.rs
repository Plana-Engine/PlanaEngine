use plana_asset::asset_manager::AssetManager;
use plana_core::error::Result;
use plana_core::math::{Vec2, Vec3, safe_normalize};
use plana_rhi::wgpu;
use plana_rhi::{BindResource, Gpu, RayTracing, StorageBuffer};

use crate::assets::GpuAssets;
use crate::draw_lists::{CasterKind, DrawList, SurfaceKind};
use crate::frustum::Frustum;
use crate::globals::{FrameView, PreviousView, scene_globals};
use crate::gpu_types::{GpuInstanceData, GpuSceneGlobals};
use crate::instances::{InstanceSource, Instances, Sight};
use crate::passes::SharedGroups;
use crate::passes::culling::{CullView, Culling};
use crate::passes::deform::Deform;
use crate::passes::ray_scene::SceneRays;
use crate::passes::shadows::SunShadows;
use crate::passes::sky_light::SkyLight;
use crate::passes::sun_visibility::{SunVisibility, SunVisibilityTargets};
use crate::passes::surfaces::{SurfaceTargets, Surfaces};
use crate::passes::taa;
use crate::post_process::{PictureInputs, PostProcess, PostProcessTargets};
use crate::scene::RenderScene;
use crate::settings::AntiAliasingMode;
use crate::shadow_cascades::ShadowCascades;

/// Images in the size of the view.
struct Targets {
    size: (u32, u32),
    surfaces: SurfaceTargets,
    sun_visibility: SunVisibilityTargets,
    post_process: PostProcessTargets,
}

impl Targets {
    fn new(gpu: &Gpu, size: (u32, u32)) -> Self {
        Self {
            size,
            surfaces: SurfaceTargets::new(gpu, size),
            sun_visibility: SunVisibilityTargets::new(gpu, size),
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

/// The passes that trace rays, on graphics cards that can.
struct RayPasses {
    scene: SceneRays,
    sun_visibility: SunVisibility,
}

impl RayPasses {
    fn new(gpu: &Gpu) -> Result<Self> {
        Ok(Self {
            scene: SceneRays::new(gpu)?,
            sun_visibility: SunVisibility::new(gpu)?,
        })
    }
}

/// One ray for each pixel is noise until the frames are blended.
fn traces_shadows(scene: &RenderScene) -> bool {
    let post = &scene.post_process;
    post.ray_traced_shadows && post.anti_aliasing == AntiAliasingMode::Taa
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
    rays: Option<RayPasses>,
    post_process: PostProcess,
    targets: Targets,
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
            rays: match gpu.ray_tracing {
                RayTracing::Supported => Some(RayPasses::new(&gpu)?),
                RayTracing::Unsupported => None,
            },
            post_process: PostProcess::new(&gpu)?,
            targets: Targets::new(&gpu, (1, 1)),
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
        let traces_sun =
            self.rays.is_some() && traces_shadows(scene) && scene.environment.sun_intensity > 0.0;
        let rays_hit_characters =
            traces_sun && scene.environment.sun_intensity_below_clouds() > 0.0;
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
                reaches_everything: rays_hit_characters || !scene.post_process.gpu_culling_enabled,
            },
            manager,
        };
        let mut instances = Instances::new(&source, &mut self.assets);
        let moved_count = instances.deform.vertex_count;
        let geometry = &mut self.assets.geometry;
        instances.place_deformed(self.deform.reserve(gpu, geometry, moved_count)?);
        self.deform
            .record(gpu, &mut encoder, geometry, scene, &instances.deform)?;
        let traces_sun = traces_sun && !instances.data.is_empty();
        let mut globals = scene_globals(scene, &view, &cascades, resolution, &self.sky_light);
        globals.has_sun_visibility = u32::from(traces_sun);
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
        let sun_visibility = self.targets.sun_visibility.finished();
        let lighting = [
            ("ShadowArray", self.sun_shadows.maps().into()),
            ("SkyCube", (&cubes.sky.view).into()),
            ("IrradianceCube", (&cubes.irradiance.view).into()),
            ("PrefilteredCube", (&cubes.prefiltered.view).into()),
            ("BrdfLut", self.sky_light.brdf().into()),
            ("SkyTable", self.sky_light.sky_table().into()),
            ("AirTable", self.sky_light.air_table().into()),
            ("PrepassDepth", depth.into()),
            ("SunVisibility", sun_visibility.into()),
        ];
        let layout = layouts.shared_group(2)?;
        let images_of_view = 2;
        let shared = |lighting: &[(&str, BindResource<'_>)]| -> Result<SharedGroups> {
            let lighting = layout.bind(gpu, "lighting", lighting)?;
            Ok(SharedGroups {
                groups: [table.clone(), scene_group.clone(), lighting],
                rays: None,
            })
        };
        let mut before_view = shared(&lighting[..lighting.len() - images_of_view])?;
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
        self.surfaces.record_depth(
            &mut encoder,
            &before_view,
            &self.assets.geometry,
            &self.culling,
            &self.targets.surfaces,
            instances.has_kind,
        );
        let mut commands = Vec::new();
        if let Some(rays) = self.rays.as_mut().filter(|_| traces_sun) {
            let built = rays.scene.record(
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
            let sun = &rays.sun_visibility;
            before_view.rays = Some(rays.scene.group(
                gpu,
                sun.trace_pipeline(),
                &self.assets.geometry,
            )?);
            sun.record(
                gpu,
                &mut encoder,
                &before_view,
                &view,
                depth,
                &self.targets.sun_visibility,
            )?;
        }
        self.surfaces.record_lit(
            &mut encoder,
            &of_view,
            &self.assets.geometry,
            &self.culling,
            &self.targets.surfaces,
            instances.has_kind,
        );
        let surfaces = &self.targets.surfaces;
        let inputs = PictureInputs {
            view: &view,
            delta_sec: scene.delta_sec,
            depth: &surfaces.depth.read_view,
            velocity: &surfaces.velocity.read_view,
            reactive: None,
        };
        self.post_process.record(
            &self.gpu,
            &mut encoder,
            &scene.post_process,
            &inputs,
            &surfaces.color.read_view,
            &mut self.targets.post_process,
        )?;
        commands.push(encoder.finish());
        self.gpu.queue.submit(commands);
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

    /// Waits for the last frame.
    pub fn read_picture(&self) -> Result<Picture> {
        let display = &self.targets.post_process.display().texture;
        Ok(Picture {
            width: display.width(),
            height: display.height(),
            rgba8: self.gpu.read_texture(display)?,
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

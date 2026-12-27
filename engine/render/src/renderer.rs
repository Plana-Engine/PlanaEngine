use plana_core::error::Result;
use plana_core::math::{Vec2, Vec3, safe_normalize};
use plana_rhi::wgpu;
use plana_rhi::{BindResource, Gpu, StorageBuffer, TargetTexture};

use crate::decals::Decals;
use crate::draw_lists::{CasterKind, DrawList, SurfaceKind};
use crate::frustum::Frustum;
use crate::geometry::Geometry;
use crate::globals::{FrameView, PreviousView, scene_globals};
use crate::gpu_types::{GpuInstanceData, GpuSceneGlobals};
use crate::instances::Instances;
use crate::light_buffers::LightBuffers;
use crate::local_lights::{LocalLights, LocalShadowView};
use crate::materials::MaterialTable;
use crate::passes::SharedGroups;
use crate::passes::culling::{CullView, Culling};
use crate::passes::local_shadows::LocalShadows;
use crate::passes::normal_roughness::NormalRoughness;
use crate::passes::screen_occlusion::{ScreenOcclusion, ScreenOcclusionTargets};
use crate::passes::screen_reflections::{
    ReflectionInputs, ScreenReflectionTargets, ScreenReflections,
};
use crate::passes::shadows::SunShadows;
use crate::passes::sky_light::SkyLight;
use crate::passes::surfaces::{SurfaceTargets, Surfaces};
use crate::passes::taa;
use crate::post_process::{PictureInputs, PostProcess, PostProcessTargets};
use crate::scene::RenderScene;
use crate::settings::AntiAliasingMode;
use crate::shadow_cascades::ShadowCascades;
use crate::textures::TextureTable;

/// Images in the size of the view.
struct Targets {
    size: (u32, u32),
    surfaces: SurfaceTargets,
    normal_roughness: TargetTexture,
    occlusion: ScreenOcclusionTargets,
    reflections: ScreenReflectionTargets,
    post_process: PostProcessTargets,
}

impl Targets {
    fn new(gpu: &Gpu, size: (u32, u32)) -> Self {
        Self {
            size,
            surfaces: SurfaceTargets::new(gpu, size),
            normal_roughness: NormalRoughness::target(gpu, size),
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
    exposure: StorageBuffer<[f32; 4]>,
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
    light_buffers: LightBuffers,
    sky_light: SkyLight,
    culling: Culling,
    sun_shadows: SunShadows,
    local_shadows: LocalShadows,
    surfaces: Surfaces,
    normal_roughness: NormalRoughness,
    occlusion: ScreenOcclusion,
    reflections: ScreenReflections,
    post_process: PostProcess,
    targets: Targets,
    last_frame: Option<LastFrame>,
}

impl Renderer {
    pub fn new(gpu: Gpu) -> Result<Self> {
        let mut exposure = StorageBuffer::new(&gpu, "exposure");
        exposure.write(&gpu, &[[1.0, 1.0, 0.0, 0.0]]);
        Ok(Self {
            geometry: Geometry::new(&gpu),
            materials: MaterialTable::new(&gpu),
            textures: TextureTable::new(&gpu),
            buffers: FrameBuffers {
                globals: StorageBuffer::new(&gpu, "globals"),
                instances: StorageBuffer::new(&gpu, "instances"),
                exposure,
            },
            light_buffers: LightBuffers::new(&gpu),
            sky_light: SkyLight::new(&gpu)?,
            culling: Culling::new(&gpu)?,
            sun_shadows: SunShadows::new(&gpu)?,
            local_shadows: LocalShadows::new(&gpu)?,
            surfaces: Surfaces::new(&gpu)?,
            normal_roughness: NormalRoughness::new(&gpu)?,
            occlusion: ScreenOcclusion::new(&gpu)?,
            reflections: ScreenReflections::new(&gpu)?,
            post_process: PostProcess::new(&gpu)?,
            targets: Targets::new(&gpu, (1, 1)),
            last_frame: None,
            gpu,
        })
    }

    /// The next frame takes nothing from the ones before it.
    pub fn forget_last_frame(&mut self) {
        self.last_frame = None;
        self.targets.post_process.forget_last_frame();
    }

    pub fn draw(&mut self, scene: &RenderScene, (width, height): (u32, u32)) -> Result<()> {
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
        let lights = LocalLights::of_scene(scene, &camera);
        let decals = Decals::of_scene(scene, &camera);
        self.local_shadows.resize(gpu, lights.atlas_resolution());
        let mut instances =
            Instances::of_scene(scene, view.previous.camera, &self.geometry, &self.materials);
        lights.order.apply_to(&mut instances.data);
        let mut globals = scene_globals(scene, &view, &cascades, resolution, &self.sky_light);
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
        self.buffers.globals.write(gpu, &[globals]);
        self.buffers.instances.write(gpu, &instances.data);

        let layouts = self.surfaces.lit_pipeline();
        let table = layouts.shared_group(0)?;
        let table = self.textures.group(gpu, table)?;
        let mut of_scene = vec![
            ("Globals", (&self.buffers.globals.buffer).into()),
            ("Instances", (&self.buffers.instances.buffer).into()),
            ("Materials", self.materials.buffer().into()),
            ("Exposure", (&self.buffers.exposure.buffer).into()),
        ];
        of_scene.extend(self.light_buffers.bindings());
        let scene_group = layouts.shared_group(1)?.bind(gpu, "scene", &of_scene)?;
        let cubes = self.sky_light.cubes();
        let depth = &self.targets.surfaces.depth.read_view;
        let mut lighting = vec![
            ("ShadowArray", self.sun_shadows.maps().into()),
            ("SkyCube", (&cubes.sky.view).into()),
            ("IrradianceCube", (&cubes.irradiance.view).into()),
            ("PrefilteredCube", (&cubes.prefiltered.view).into()),
            ("BrdfLut", self.sky_light.brdf().into()),
            ("SkyTable", self.sky_light.sky_table().into()),
            ("AirTable", self.sky_light.air_table().into()),
            (
                "AreaLightTable",
                self.light_buffers.area_light_table().into(),
            ),
        ];
        if let Some(atlas) = self.local_shadows.atlas() {
            lighting.push(("LocalShadowAtlas", atlas.into()));
        }
        let layout = layouts.shared_group(2)?;
        let shared = |lighting: &[(&str, BindResource<'_>)]| -> Result<SharedGroups> {
            let lighting = layout.bind(gpu, "lighting", lighting)?;
            Ok(SharedGroups {
                groups: [table.clone(), scene_group.clone(), lighting],
            })
        };
        let before_view = shared(&lighting)?;
        lighting.push(("PrepassDepth", depth.into()));
        let views = cull_views(&view, &cascades, &lights.shadow_views, instances.has_kind);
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
        self.local_shadows.record(
            &mut encoder,
            &before_view,
            &self.geometry,
            &self.culling,
            &lights.shadow_views,
        );
        self.surfaces.record_depth(
            &mut encoder,
            &before_view,
            &self.geometry,
            &self.culling,
            &self.targets.surfaces,
            instances.has_kind,
        );
        if has_occlusion {
            let targets = &self.targets.occlusion;
            self.occlusion
                .record(gpu, &mut encoder, scene, &view, depth, targets)?;
            lighting.push(("ScreenOcclusion", (&targets.finished.read_view).into()));
        }
        if let Some(last_picture) = reflected_picture {
            let target = &self.targets.normal_roughness;
            self.normal_roughness.record(
                &mut encoder,
                &before_view,
                &self.geometry,
                &self.culling,
                &self.targets.surfaces,
                instances.has_kind,
                target,
            );
            let inputs = ReflectionInputs {
                depth,
                normal_roughness: &target.read_view,
                last_picture,
            };
            self.reflections.record(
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
        let of_view = shared(&lighting)?;
        self.surfaces.record_lit(
            &mut encoder,
            &of_view,
            &self.geometry,
            &self.culling,
            &self.targets.surfaces,
            instances.has_kind,
        );
        let surfaces = &self.targets.surfaces;
        let inputs = PictureInputs {
            view: &view,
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
            &self.buffers.exposure.buffer,
            &mut self.targets.post_process,
        )?;
        self.gpu.queue.submit([encoder.finish()]);
        self.last_frame = Some(LastFrame {
            view: now,
            temporal_frame,
            camera_cut_key: scene.camera_cut_key,
        });
        Ok(())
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
    local_shadows: &[LocalShadowView],
    has_kind: [bool; SurfaceKind::COUNT],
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
    let frustum = Frustum::new(&view.view_projection);
    let present = |kind: &SurfaceKind| has_kind[kind.index() as usize];
    views.extend(SurfaceKind::all().filter(present).map(|kind| CullView {
        list: DrawList::Surfaces(kind),
        frustum,
        leaves_out_light_sources: false,
    }));
    views
}

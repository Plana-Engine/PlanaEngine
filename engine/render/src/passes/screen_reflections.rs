//! Reflections: a ray for each pixel goes through the scene where the graphics card can trace rays, elsewhere along the
//! depth of the picture, and takes the light of the last frame where it hits something that the picture shows. The noise
//! of the few rays is spread over the neighbours and the frames before.

use plana_core::error::Result;
use plana_rhi::wgpu;
use plana_rhi::{
    BindResource, ComputePipeline, Gpu, RayTracing, RenderPipeline, RenderRecipe, ShaderEntry,
    TargetTexture,
};

use super::{SharedGroups, dispatch_with, draw_fullscreen_with};
use crate::globals::FrameView;
use crate::gpu_types::ScreenReflectionPushConstants;
use crate::scene::RenderScene;
use crate::settings::{AntiAliasingMode, ScreenReflectionQuality};

const COLOR_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rgba16Float;
const DISTANCE_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::R32Float;

struct AlongDepth {
    trace: RenderPipeline,
    resolve: RenderPipeline,
}

/// Lists the pixels that have a ray of their own, then traces the list, so that no part of the graphics card waits for
/// pixels without one.
struct ThroughScene {
    list: ComputePipeline,
    trace: ComputePipeline,
    resolve: RenderPipeline,
}

pub struct ScreenReflections {
    along_depth: AlongDepth,
    through_scene: Option<ThroughScene>,
}

struct RayList {
    /// Two halves of a number for each pixel.
    pixels: wgpu::Buffer,
    /// The dispatch that traces the list, then the length of the list.
    size: wgpu::Buffer,
    /// The same, as a buffer cannot be read by the dispatch that it starts.
    dispatch: wgpu::Buffer,
}

const RAY_LIST_SIZE_BYTES: u64 = 16;

impl RayList {
    fn new(gpu: &Gpu, (width, height): (u32, u32)) -> Self {
        let buffer = |label, size, usage| {
            gpu.device.create_buffer(&wgpu::BufferDescriptor {
                label: Some(label),
                size,
                usage,
                mapped_at_creation: false,
            })
        };
        use wgpu::BufferUsages as Usages;
        let pixels = u64::from(width) * u64::from(height);
        let of_size = Usages::STORAGE | Usages::COPY_SRC | Usages::COPY_DST;
        let of_dispatch = Usages::INDIRECT | Usages::COPY_DST;
        Self {
            pixels: buffer("pixels with a reflection ray", pixels * 4, Usages::STORAGE),
            size: buffer("number of reflection rays", RAY_LIST_SIZE_BYTES, of_size),
            dispatch: buffer("reflection dispatch", RAY_LIST_SIZE_BYTES, of_dispatch),
        }
    }
}

/// The images of the surfaces, which the passes read.
pub struct ReflectionInputs<'a> {
    pub depth: &'a wgpu::TextureView,
    pub normal_roughness: &'a wgpu::TextureView,
    /// The light of the last frame.
    pub last_picture: &'a wgpu::TextureView,
}

/// The reflections of one frame, added up over the ones before it.
struct Accumulated {
    /// Over many frames, for the picture.
    color: TargetTexture,
    /// Over a few, with the depth, to find out what is still true.
    recent: TargetTexture,
}

struct Images {
    quality: ScreenReflectionQuality,
    traced: TargetTexture,
    hit_distance: TargetTexture,
    rays: RayList,
    /// Of this frame and the last one, in turn.
    accumulated: [Accumulated; 2],
}

/// Empty until something is reflected.
pub struct ScreenReflectionTargets {
    view_size: (u32, u32),
    images: Option<Images>,
    /// The place in `accumulated` of the last frame, when it had reflections.
    newest: Option<usize>,
}

fn resolution_divisor(quality: ScreenReflectionQuality) -> u32 {
    match quality {
        ScreenReflectionQuality::High => 1,
        _ => 2,
    }
}

fn step_count(quality: ScreenReflectionQuality) -> u32 {
    match quality {
        ScreenReflectionQuality::Off | ScreenReflectionQuality::Low => 16,
        ScreenReflectionQuality::Medium => 32,
        ScreenReflectionQuality::High => 48,
    }
}

impl Images {
    fn new(gpu: &Gpu, (width, height): (u32, u32), quality: ScreenReflectionQuality) -> Self {
        let divisor = resolution_divisor(quality);
        let size = ((width / divisor).max(1), (height / divisor).max(1));
        Self {
            quality,
            traced: gpu.written_target("traced reflections", size, COLOR_FORMAT),
            hit_distance: gpu.written_target("reflection distance", size, DISTANCE_FORMAT),
            rays: RayList::new(gpu, size),
            accumulated: std::array::from_fn(|_| Accumulated {
                color: gpu.target("reflections", size, COLOR_FORMAT),
                recent: gpu.target("recent reflections", size, COLOR_FORMAT),
            }),
        }
    }
}

impl ScreenReflectionTargets {
    pub fn new(view_size: (u32, u32)) -> Self {
        Self {
            view_size,
            images: None,
            newest: None,
        }
    }

    /// The next frame starts anew.
    pub fn forget(&mut self) {
        self.newest = None;
    }

    pub fn newest(&self) -> Option<&wgpu::TextureView> {
        let accumulated = &self.images.as_ref()?.accumulated;
        Some(&accumulated[self.newest?].color.read_view)
    }
}

/// Then surfaces above the roughness limit get rays too, at one pixel in four.
fn traces_rough_surfaces(quality: ScreenReflectionQuality, through_scene: bool) -> bool {
    through_scene && quality == ScreenReflectionQuality::High
}

fn constants_of(
    scene: &RenderScene,
    view: &FrameView,
    output: &TargetTexture,
    through_scene: bool,
) -> ScreenReflectionPushConstants {
    let settings = &scene.post_process.screen_reflections;
    let advanced = &scene.post_process.advanced;
    let camera = &view.camera;
    let moved = camera.world_origin.offset_from(view.previous.camera);
    let output = output.texture.size();
    ScreenReflectionPushConstants {
        screen: view.screen_shape(),
        has_history: 1,
        step_count: step_count(settings.quality),
        noise_frame: view.temporal_frame % 64,
        max_roughness: if traces_rough_surfaces(settings.quality, through_scene) {
            1.0
        } else {
            settings.max_roughness.clamp(0.0, 1.0)
        },
        output_inverse_resolution: [1.0 / output.width as f32, 1.0 / output.height as f32],
        max_distance_m: settings.max_distance_m.max(0.0),
        thickness_m: settings.thickness_m.max(0.0),
        camera_origin_delta: moved.as_vec3().extend(0.0).to_array(),
        refine_step_count: advanced.screen_reflection_refine_steps.min(16),
        screen_edge_fade: advanced.screen_reflection_edge_fade_fraction.max(0.001),
        thickness_per_m: advanced.screen_reflection_thickness_per_m,
    }
}

impl ThroughScene {
    fn record(
        &self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        shared: &SharedGroups,
        reads: [(&str, BindResource<'_>); 3],
        constants: &ScreenReflectionPushConstants,
        images: &Images,
    ) -> Result<()> {
        let RayList {
            pixels,
            size,
            dispatch,
        } = &images.rays;
        encoder.clear_buffer(size, 0, None);
        let written = [
            ("TracedColor", (&images.traced.view).into()),
            ("TracedDistance", (&images.hit_distance.view).into()),
            ("RayPixels", pixels.into()),
            ("RayListSize", size.into()),
        ];
        let group = self.list.bind(gpu, 3, &[&reads[..], &written].concat())?;
        let image = images.traced.texture.size();
        let groups = (image.width.div_ceil(8), image.height.div_ceil(8), 1);
        dispatch_with(encoder, &self.list, shared, &group, constants, groups);
        encoder.copy_buffer_to_buffer(size, 0, dispatch, 0, None);

        let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor::default());
        shared.set_for_computing(&mut pass, &self.trace);
        pass.set_bind_group(3, &group, &[]);
        pass.set_immediates(0, bytemuck::bytes_of(constants));
        pass.dispatch_workgroups_indirect(dispatch, 0);
        Ok(())
    }
}

impl ScreenReflections {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        let pipeline = |module, entry, formats: [wgpu::TextureFormat; 2]| {
            gpu.render_pipeline(&RenderRecipe {
                targets: &formats.map(|format| Some(format.into())),
                ..RenderRecipe::fullscreen(module, entry)
            })
        };
        let trace = |module, entry| pipeline(module, entry, [COLOR_FORMAT, DISTANCE_FORMAT]);
        let compute =
            |entry| gpu.compute_pipeline(&ShaderEntry::new("ScreenReflectionRays", entry));
        let resolve = |entry| pipeline("ScreenReflections", entry, [COLOR_FORMAT; 2]);
        Ok(Self {
            along_depth: AlongDepth {
                trace: trace("ScreenReflections", "TraceMain")?,
                resolve: resolve("ResolveMain")?,
            },
            through_scene: match gpu.ray_tracing {
                RayTracing::Supported => Some(ThroughScene {
                    list: compute("ListRaysMain")?,
                    trace: compute("TraceRaysMain")?,
                    resolve: resolve("ResolveRaysMain")?,
                }),
                RayTracing::Unsupported => None,
            },
        })
    }

    /// They also need the picture of the last frame.
    pub fn is_wanted(scene: &RenderScene) -> bool {
        let settings = &scene.post_process.screen_reflections;
        !scene.objects.is_empty()
            && scene.post_process.anti_aliasing == AntiAliasingMode::Taa
            && settings.quality != ScreenReflectionQuality::Off
            && settings.max_roughness > 0.0
    }

    /// With rays in `shared` they go through the scene.
    pub fn record(
        &self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        shared: &SharedGroups,
        scene: &RenderScene,
        view: &FrameView,
        inputs: &ReflectionInputs<'_>,
        targets: &mut ScreenReflectionTargets,
    ) -> Result<()> {
        let quality = scene.post_process.screen_reflections.quality;
        if targets
            .images
            .as_ref()
            .is_none_or(|images| images.quality != quality)
        {
            targets.images = None;
            targets.newest = None;
        }
        let images = targets
            .images
            .get_or_insert_with(|| Images::new(gpu, targets.view_size, quality));

        let through_scene = self
            .through_scene
            .as_ref()
            .filter(|_| shared.rays.is_some());
        let constants = constants_of(scene, view, &images.traced, through_scene.is_some());
        let depth = ("Depth", inputs.depth.into());
        let normal_roughness = ("NormalRoughness", inputs.normal_roughness.into());
        let history = ("History", inputs.last_picture.into());
        let resolve = if let Some(passes) = through_scene {
            let reads = [depth, normal_roughness, history];
            passes.record(gpu, encoder, shared, reads, &constants, images)?;
            &passes.resolve
        } else {
            let AlongDepth { trace, resolve } = &self.along_depth;
            let group = trace.bind(gpu, 3, &[depth, normal_roughness, history])?;
            let into = [&images.traced.view, &images.hit_distance.view];
            draw_fullscreen_with(encoder, into, trace, shared, &group, &constants);
            resolve
        };

        let last = targets.newest.map(|index| &images.accumulated[index]);
        let current = targets.newest.map_or(0, |index| 1 - index);
        let constants = ScreenReflectionPushConstants {
            has_history: u32::from(last.is_some()),
            ..constants
        };
        let reads = [
            depth,
            normal_roughness,
            ("Source", (&images.traced.read_view).into()),
            ("HitDistance", (&images.hit_distance.read_view).into()),
            ("History", last.map(|last| &last.color.read_view).into()),
            ("Recent", last.map(|last| &last.recent.read_view).into()),
        ];
        let group = resolve.bind(gpu, 3, &reads)?;
        let Accumulated { color, recent } = &images.accumulated[current];
        let into = [&color.view, &recent.view];
        draw_fullscreen_with(encoder, into, resolve, shared, &group, &constants);
        targets.newest = Some(current);
        Ok(())
    }
}

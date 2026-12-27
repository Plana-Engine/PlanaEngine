//! Reflections of what the picture itself shows: a ray for each pixel goes along the depth of the picture and takes the
//! light of the last frame where it hits. The noise of the few rays is spread over the neighbours and the frames before.

use plana_core::error::Result;
use plana_rhi::wgpu;
use plana_rhi::{Gpu, RenderPipeline, RenderRecipe, TargetTexture};

use super::{SharedGroups, draw_fullscreen_with};
use crate::globals::FrameView;
use crate::gpu_types::ScreenReflectionPushConstants;
use crate::scene::RenderScene;
use crate::settings::{AntiAliasingMode, ScreenReflectionQuality};

const COLOR_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rgba16Float;
const DISTANCE_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::R16Float;

pub struct ScreenReflections {
    trace: RenderPipeline,
    resolve: RenderPipeline,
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
            traced: gpu.target("traced reflections", size, COLOR_FORMAT),
            hit_distance: gpu.target("reflection distance", size, DISTANCE_FORMAT),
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

fn constants_of(
    scene: &RenderScene,
    view: &FrameView,
    output: &TargetTexture,
) -> ScreenReflectionPushConstants {
    let settings = &scene.post_process.screen_reflections;
    let advanced = &scene.post_process.advanced;
    let camera = &view.camera;
    let shape = camera.view_shape();
    let moved = camera.world_origin.offset_from(view.previous.camera);
    let output = output.texture.size();
    ScreenReflectionPushConstants {
        has_history: 1,
        step_count: step_count(settings.quality),
        noise_frame: view.temporal_frame % 64,
        max_roughness: settings.max_roughness.clamp(0.0, 1.0),
        depth_inverse_resolution: view.inverse_size(),
        output_inverse_resolution: [1.0 / output.width as f32, 1.0 / output.height as f32],
        near_plane: camera.near_plane_m,
        far_plane: camera.far_plane_m,
        half_slope_x: shape.half_slope.x,
        half_slope_y: shape.half_slope.y,
        half_offset_x: shape.half_offset.x,
        half_offset_y: shape.half_offset.y,
        orthographic: u32::from(camera.is_orthographic()),
        max_distance_m: settings.max_distance_m.max(0.0),
        thickness_m: settings.thickness_m.max(0.0),
        jitter_ndc: view.jitter_ndc.to_array(),
        camera_origin_delta: moved.to_f32().extend(0.0).to_array(),
        refine_step_count: advanced.screen_reflection_refine_steps.min(16),
        screen_edge_fade: advanced.screen_reflection_edge_fade_fraction.max(0.001),
        thickness_per_m: advanced.screen_reflection_thickness_per_m,
    }
}

impl ScreenReflections {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        let pipeline = |entry, formats: [wgpu::TextureFormat; 2]| {
            gpu.render_pipeline(&RenderRecipe {
                targets: &formats.map(|format| Some(format.into())),
                ..RenderRecipe::fullscreen("ScreenReflections", entry)
            })
        };
        Ok(Self {
            trace: pipeline("TraceMain", [COLOR_FORMAT, DISTANCE_FORMAT])?,
            resolve: pipeline("ResolveMain", [COLOR_FORMAT, COLOR_FORMAT])?,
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

        let constants = constants_of(scene, view, &images.traced);
        let depth = ("Depth", inputs.depth.into());
        let normal_roughness = ("NormalRoughness", inputs.normal_roughness.into());
        let history = ("History", inputs.last_picture.into());
        let group = self
            .trace
            .bind(gpu, 3, &[depth, normal_roughness, history])?;
        let into = [&images.traced.view, &images.hit_distance.view];
        draw_fullscreen_with(encoder, into, &self.trace, shared, &group, &constants);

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
        let group = self.resolve.bind(gpu, 3, &reads)?;
        let Accumulated { color, recent } = &images.accumulated[current];
        let into = [&color.view, &recent.view];
        draw_fullscreen_with(encoder, into, &self.resolve, shared, &group, &constants);
        targets.newest = Some(current);
        Ok(())
    }
}

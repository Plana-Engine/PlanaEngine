//! Temporal anti-aliasing: adds up the pictures of the last frames, each of them moved by a part of a pixel.

use plana_core::error::Result;
use plana_core::math::Vec2;
use plana_rhi::wgpu;
use plana_rhi::{Gpu, RenderPipeline, RenderRecipe, TargetTexture};

use super::draw_fullscreen;
use crate::gpu_types::TaaPushConstants;
use crate::post_process::PictureInputs;
use crate::settings::PostProcessSettings;
use crate::surface_pipelines::HDR_FORMAT;

/// The picture moves evenly over a pixel in this many frames.
pub const JITTER_FRAMES: u32 = 8;

/// Of the picture in this frame.
pub fn jitter_ndc(temporal_frame: u32, (width, height): (u32, u32)) -> Vec2 {
    let sample = temporal_frame % JITTER_FRAMES + 1;
    let offset = |base, size: u32| (0.5 - halton(sample, base)) * 2.0 / size as f32;
    Vec2::new(offset(2, width), offset(3, height))
}

/// The digits of `index` in this base, mirrored behind the point.
pub fn halton(mut index: u32, base: u32) -> f32 {
    let mut result = 0.0;
    let mut fraction = 1.0 / base as f32;
    while index > 0 {
        result += fraction * (index % base) as f32;
        index /= base;
        fraction /= base as f32;
    }
    result
}

pub struct Taa {
    resolve: RenderPipeline,
}

/// The finished pictures of this frame and the last one, in turn.
pub struct TaaHistory {
    pictures: [TargetTexture; 2],
    newest: usize,
    /// How many frames the newest picture is made of.
    frames: u32,
}

impl TaaHistory {
    pub fn new(gpu: &Gpu, size: (u32, u32)) -> Self {
        Self {
            pictures: ["taa a", "taa b"].map(|label| gpu.target(label, size, HDR_FORMAT)),
            newest: 0,
            frames: 0,
        }
    }

    pub fn forget(&mut self) {
        self.frames = 0;
    }

    pub fn newest(&self) -> Option<&wgpu::TextureView> {
        (self.frames > 0).then(|| &self.pictures[self.newest].read_view)
    }
}

impl Taa {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        let recipe = RenderRecipe {
            targets: &[Some(HDR_FORMAT.into())],
            ..RenderRecipe::fullscreen("TaaResolve", "FragmentMain")
        };
        Ok(Self {
            resolve: gpu.render_pipeline(&recipe)?,
        })
    }

    pub fn record<'a>(
        &self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        settings: &PostProcessSettings,
        inputs: &PictureInputs<'_>,
        color: &wgpu::TextureView,
        history: &'a mut TaaHistory,
    ) -> Result<&'a wgpu::TextureView> {
        let reads = [
            ("CurrentHdr", color.into()),
            ("PreviousHistory", history.newest().into()),
            ("Velocity", inputs.velocity.into()),
            ("Depth", inputs.depth.into()),
            ("Reactive", inputs.reactive.into()),
        ];
        let group = self.resolve.bind(gpu, 3, &reads)?;
        let constants = TaaPushConstants {
            history_frames: history.frames,
            inverse_resolution: inputs.inverse_resolution(),
            current_weight: settings.advanced.taa_current_weight,
            has_reactive: u32::from(inputs.reactive.is_some()),
            reactive_current_weight: settings.taa_reactive_current_weight,
            motion_current_weight: settings.advanced.taa_motion_current_weight,
            history_clamp_scale: settings.advanced.taa_history_clamp_scale,
        };
        history.newest = 1 - history.newest;
        history.frames = history.frames.saturating_add(1);
        let target = &history.pictures[history.newest];
        draw_fullscreen(encoder, &target.view, &self.resolve, &group, &constants);
        Ok(&target.read_view)
    }
}

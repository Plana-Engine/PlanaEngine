//! Bends the picture where particles of hot air and water let one see through them.

use plana_core::error::Result;
use plana_rhi::wgpu;
use plana_rhi::{Gpu, RenderPipeline, TargetTexture};

use super::{draw_fullscreen, fullscreen_light_pipeline};
use crate::gpu_types::ParticleRefractionPushConstants;
use crate::surface_pipelines::HDR_FORMAT;

/// How far particles bend the view behind them.
pub const SHIFT_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rg16Float;

pub struct ParticleRefraction {
    pipeline: RenderPipeline,
    /// Made when a frame needs it for the first time.
    bent: Option<TargetTexture>,
}

impl ParticleRefraction {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        Ok(Self {
            pipeline: fullscreen_light_pipeline(gpu, "ParticleRefraction", "FragmentMain")?,
            bent: None,
        })
    }

    /// Gives back the bent picture, which takes the place of the straight one.
    pub fn record(
        &mut self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        color: &TargetTexture,
        shift: &wgpu::TextureView,
    ) -> Result<&TargetTexture> {
        let size = (color.texture.width(), color.texture.height());
        let fits = |bent: &TargetTexture| (bent.texture.width(), bent.texture.height()) == size;
        let bent = self.bent.take().filter(fits);
        let bent = bent.unwrap_or_else(|| gpu.target("refracted color", size, HDR_FORMAT));
        let bent = self.bent.insert(bent);
        let reads = [("Hdr", (&color.read_view).into()), ("Shift", shift.into())];
        let own = self.pipeline.bind(gpu, 3, &reads)?;
        let constants = ParticleRefractionPushConstants {
            aspect_scale: [size.1 as f32 / size.0 as f32, 1.0],
        };
        draw_fullscreen(encoder, &bent.view, &self.pipeline, &own, &constants);
        Ok(bent)
    }
}

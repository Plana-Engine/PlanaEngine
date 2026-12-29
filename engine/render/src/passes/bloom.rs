//! The glow around bright places, and the soft light of a diffusion filter before the lens. Both blur the picture by
//! making it smaller step by step and adding the steps up again.

use plana_core::error::Result;
use plana_rhi::wgpu;
use plana_rhi::{BindResource, Gpu, RenderPipeline, TargetTexture};

use super::{draw_fullscreen, fullscreen_light_pipeline};
use crate::gpu_types::BloomPushConstants;
use crate::settings::BloomSettings;
use crate::surface_pipelines::HDR_FORMAT;

pub struct Bloom {
    prefilter: RenderPipeline,
    downsample: RenderPipeline,
    upsample: RenderPipeline,
}

/// Each level has half the size of the one before, the first one half the size of the picture.
struct BloomLevel {
    down: TargetTexture,
    up: TargetTexture,
}

impl BloomLevel {
    fn texel_size(&self) -> [f32; 2] {
        texel_size(&self.down.texture)
    }
}

fn texel_size(texture: &wgpu::Texture) -> [f32; 2] {
    [1.0 / texture.width() as f32, 1.0 / texture.height() as f32]
}

pub struct BloomChain {
    levels: Vec<BloomLevel>,
}

impl BloomChain {
    pub fn new(gpu: &Gpu, (width, height): (u32, u32)) -> Self {
        const MAX_LEVELS: u32 = 6;
        const SMALLEST_SIDE: u32 = 4;
        let size_of = |level: u32| {
            (
                (width >> (level + 1)).max(1),
                (height >> (level + 1)).max(1),
            )
        };
        let levels = (0..MAX_LEVELS)
            .map(size_of)
            .enumerate()
            .take_while(|&(level, (width, height))| {
                level == 0 || width.min(height) >= SMALLEST_SIDE
            })
            .map(|(_, size)| BloomLevel {
                down: gpu.target("bloom down", size, HDR_FORMAT),
                up: gpu.target("bloom up", size, HDR_FORMAT),
            })
            .collect();
        Self { levels }
    }

    pub fn used_levels(&self, settings: &BloomSettings) -> usize {
        (settings.mip_count as usize).clamp(1, self.levels.len())
    }
}

/// What tells the two uses of a chain apart.
#[derive(Clone, Copy)]
pub struct Glow {
    pub threshold: f32,
    pub soft_knee: f32,
    /// How much of a level goes into the next larger one.
    pub scatter: f32,
}

impl Glow {
    pub fn around_bright_places(settings: &BloomSettings) -> Self {
        Self {
            threshold: settings.threshold_ratio.max(0.0),
            soft_knee: settings.soft_knee_ratio,
            scatter: settings.scatter_fraction,
        }
    }

    pub fn of_a_diffusion_filter(settings: &BloomSettings) -> Self {
        Self {
            threshold: 0.0,
            soft_knee: 0.0,
            scatter: settings.diffusion_scatter_fraction,
        }
    }

    /// Makes an even picture as bright after the levels are added up as it was before.
    pub fn even_scale(&self, levels: usize) -> f32 {
        let scatter = self.scatter.clamp(0.0, 1.0);
        let weights = std::iter::successors(Some(1.0), |weight| Some(weight * scatter));
        1.0 / weights.take(levels).sum::<f32>()
    }
}

impl Bloom {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        let pipeline = |entry| fullscreen_light_pipeline(gpu, "Bloom", entry);
        Ok(Self {
            prefilter: pipeline("PrefilterMain")?,
            downsample: pipeline("DownsampleMain")?,
            upsample: pipeline("UpsampleMain")?,
        })
    }

    pub fn record<'a>(
        &self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        glow: Glow,
        color: &wgpu::TextureView,
        exposure: &wgpu::Buffer,
        chain: &'a BloomChain,
        used_levels: usize,
    ) -> Result<&'a wgpu::TextureView> {
        let mut draw = |pipeline: &RenderPipeline,
                        reads: &[(&str, BindResource<'_>)],
                        source_texel_size: [f32; 2],
                        target: &TargetTexture|
         -> Result<()> {
            let constants = BloomPushConstants {
                source_texel_size,
                threshold: glow.threshold,
                soft_knee: glow.soft_knee,
                scatter: glow.scatter,
                padding0: [0; 1],
            };
            let group = pipeline.bind(gpu, 3, reads)?;
            draw_fullscreen(encoder, &target.view, pipeline, &group, &constants);
            Ok(())
        };
        let levels = &chain.levels[..used_levels];
        let reads = [("Source", color.into()), ("Exposure", exposure.into())];
        let of_picture = texel_size(color.texture());
        draw(&self.prefilter, &reads, of_picture, &levels[0].down)?;
        for pair in levels.windows(2) {
            let reads = [("Source", (&pair[0].down.read_view).into())];
            draw(
                &self.downsample,
                &reads,
                pair[0].texel_size(),
                &pair[1].down,
            )?;
        }
        let mut sum = &levels[levels.len() - 1].down;
        for pair in levels.windows(2).rev() {
            let reads = [
                ("Source", (&sum.read_view).into()),
                ("Add", (&pair[0].down.read_view).into()),
            ];
            draw(&self.upsample, &reads, pair[1].texel_size(), &pair[0].up)?;
            sum = &pair[0].up;
        }
        Ok(&sum.read_view)
    }
}

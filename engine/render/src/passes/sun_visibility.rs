//! Shadows of the sun by one ray for each pixel to a random point of its disc, averaged where the edge is soft.

use plana_core::error::Result;
use plana_rhi::wgpu;
use plana_rhi::wgpu::TextureFormat;
use plana_rhi::{Gpu, RenderPipeline, RenderRecipe, TargetTexture};

use super::{SharedGroups, draw_fullscreen_with};
use crate::globals::FrameView;
use crate::gpu_types::SunVisibilityPushConstants;

const TRACED_FORMAT: TextureFormat = TextureFormat::Rg8Unorm;
const FILTERED_FORMAT: TextureFormat = TextureFormat::R8Unorm;

pub struct SunVisibilityTargets {
    traced: TargetTexture,
    filtered: TargetTexture,
}

impl SunVisibilityTargets {
    pub fn new(gpu: &Gpu, size: (u32, u32)) -> Self {
        Self {
            traced: gpu.target("traced sun visibility", size, TRACED_FORMAT),
            filtered: gpu.target("sun visibility", size, FILTERED_FORMAT),
        }
    }

    pub fn finished(&self) -> &wgpu::TextureView {
        &self.filtered.read_view
    }
}

pub struct SunVisibility {
    trace: RenderPipeline,
    filter: RenderPipeline,
}

impl SunVisibility {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        let pipeline = |fragment, format: TextureFormat| {
            gpu.render_pipeline(&RenderRecipe {
                targets: &[Some(format.into())],
                ..RenderRecipe::fullscreen("SunVisibility", fragment)
            })
        };
        Ok(Self {
            trace: pipeline("TraceMain", TRACED_FORMAT)?,
            filter: pipeline("FilterMain", FILTERED_FORMAT)?,
        })
    }

    pub fn trace_pipeline(&self) -> &RenderPipeline {
        &self.trace
    }

    pub fn record(
        &self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        shared: &SharedGroups,
        view: &FrameView,
        depth: &wgpu::TextureView,
        targets: &SunVisibilityTargets,
    ) -> Result<()> {
        let constants = SunVisibilityPushConstants {
            screen: view.screen_shape(),
            noise_frame: view.temporal_frame % 64,
            padding0: [0; 1],
        };
        let traced = &targets.traced;
        for (pipeline, source, target) in [
            (&self.trace, None, traced),
            (&self.filter, Some(&traced.read_view), &targets.filtered),
        ] {
            let mut reads = vec![("Depth", depth.into())];
            reads.extend(source.map(|source| ("Source", source.into())));
            let own_group = pipeline.bind(gpu, 3, &reads)?;
            let into = [&target.view];
            draw_fullscreen_with(encoder, into, pipeline, shared, &own_group, &constants);
        }
        Ok(())
    }
}

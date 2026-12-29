//! Shadows of the lights that are rectangles, by one ray for each pixel and light to a random point of the light,
//! averaged where the edge is soft.

use plana_core::error::Result;
use plana_rhi::wgpu;
use plana_rhi::wgpu::TextureFormat;
use plana_rhi::{Gpu, RenderPipeline, RenderRecipe, TargetTexture};

use super::{SharedGroups, draw_fullscreen_with};
use crate::globals::FrameView;
use crate::gpu_types::RectLightVisibilityPushConstants;
use crate::scene::{LocalLight, LocalLightShape};

const FORMAT: TextureFormat = TextureFormat::Rgba8Unorm;

/// By colour channel, over all lights: once for what a surface scatters, once for its highlights.
struct Shares {
    diffuse: TargetTexture,
    specular: TargetTexture,
}

pub struct RectLightVisibilityTargets {
    /// What is blocked.
    traced: Shares,
    /// What arrives.
    filtered: Shares,
}

impl Shares {
    fn new(gpu: &Gpu, size: (u32, u32), label: &str) -> Self {
        Self {
            diffuse: gpu.target(label, size, FORMAT),
            specular: gpu.target(label, size, FORMAT),
        }
    }

    fn views(&self) -> [&wgpu::TextureView; 2] {
        [&self.diffuse.view, &self.specular.view]
    }
}

impl RectLightVisibilityTargets {
    pub fn new(gpu: &Gpu, size: (u32, u32)) -> Self {
        Self {
            traced: Shares::new(gpu, size, "traced rectangle light visibility"),
            filtered: Shares::new(gpu, size, "rectangle light visibility"),
        }
    }

    pub fn diffuse(&self) -> &wgpu::TextureView {
        &self.filtered.diffuse.read_view
    }

    pub fn specular(&self) -> &wgpu::TextureView {
        &self.filtered.specular.read_view
    }
}

pub struct RectLightVisibility {
    trace: RenderPipeline,
    filter: RenderPipeline,
}

impl RectLightVisibility {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        let pipeline = |fragment| {
            gpu.render_pipeline(&RenderRecipe {
                targets: &[Some(FORMAT.into()), Some(FORMAT.into())],
                ..RenderRecipe::fullscreen("RectLightVisibility", fragment)
            })
        };
        Ok(Self {
            trace: pipeline("TraceMain")?,
            filter: pipeline("FilterMain")?,
        })
    }

    pub fn is_wanted(lights: &[LocalLight]) -> bool {
        lights
            .iter()
            .any(|light| light.cast_shadows && matches!(light.shape, LocalLightShape::Rect { .. }))
    }

    pub fn record(
        &self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        shared: &SharedGroups,
        view: &FrameView,
        depth: &wgpu::TextureView,
        normal_roughness: &wgpu::TextureView,
        targets: &RectLightVisibilityTargets,
    ) -> Result<()> {
        let constants = RectLightVisibilityPushConstants {
            screen: view.screen_shape(),
            noise_frame: view.temporal_frame % 64,
            padding0: [0; 1],
        };
        let RectLightVisibilityTargets { traced, filtered } = targets;
        let depth = ("Depth", depth.into());
        let reads = [depth, ("NormalRoughness", normal_roughness.into())];
        let own = self.trace.bind(gpu, 3, &reads)?;
        let into = traced.views();
        draw_fullscreen_with(encoder, into, &self.trace, shared, &own, &constants);
        let reads = [
            depth,
            ("Diffuse", (&traced.diffuse.read_view).into()),
            ("Specular", (&traced.specular.read_view).into()),
        ];
        let own = self.filter.bind(gpu, 3, &reads)?;
        let into = filtered.views();
        draw_fullscreen_with(encoder, into, &self.filter, shared, &own, &constants);
        Ok(())
    }
}

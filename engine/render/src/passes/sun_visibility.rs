//! Shadows of the sun by one ray for each pixel to a random point of its disc, averaged where the edge is soft.

use plana_core::error::Result;
use plana_rhi::wgpu;
use plana_rhi::wgpu::TextureFormat;
use plana_rhi::{Gpu, RenderPipeline, RenderRecipe, TargetTexture};

use super::{SharedGroups, color_attachment};
use crate::camera::Projection;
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
        let shape = view.camera.view_shape();
        let constants = SunVisibilityPushConstants {
            noise_frame: view.temporal_frame % 64,
            depth_inverse_resolution: [1.0 / view.size.0 as f32, 1.0 / view.size.1 as f32],
            jitter_ndc: view.jitter_ndc.to_array(),
            near_plane: view.camera.near_plane_m,
            far_plane: view.camera.far_plane_m,
            half_slope_x: shape.half_slope.x,
            half_slope_y: shape.half_slope.y,
            half_offset_x: shape.half_offset.x,
            half_offset_y: shape.half_offset.y,
            orthographic: u32::from(matches!(
                view.camera.projection,
                Projection::Orthographic { .. }
            )),
        };
        let traced = &targets.traced;
        for (pipeline, source, target) in [
            (&self.trace, None, traced),
            (&self.filter, Some(&traced.read_view), &targets.filtered),
        ] {
            let mut reads = vec![("Depth", depth.into())];
            reads.extend(source.map(|source| ("Source", source.into())));
            let own_group = pipeline.bind(gpu, 3, &reads)?;
            let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
                label: Some("sun visibility"),
                color_attachments: &[Some(color_attachment(
                    &target.view,
                    Some(wgpu::Color::BLACK),
                ))],
                ..Default::default()
            });
            shared.set_for_drawing(&mut pass, pipeline);
            pass.set_bind_group(3, &own_group, &[]);
            pass.set_immediates(0, bytemuck::bytes_of(&constants));
            pass.draw(0..3, 0..1);
        }
        Ok(())
    }
}

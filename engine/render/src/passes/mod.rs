//! One file for each pass, with its pipelines and what it draws into.

pub mod bloom;
pub mod culling;
pub mod debug_lines;
pub mod deform;
pub mod depth_of_field;
pub mod effect_image;
pub mod exposure;
pub mod fog;
pub mod motion_blur;
pub mod particle_refraction;
pub mod particles;
pub mod precipitation;
pub mod selection_outline;
pub mod shadows;
pub mod sky_cover;
pub mod sky_light;
pub mod surfaces;
pub mod taa;
pub mod tone_mapping;
pub mod ui_overlay;

use plana_core::error::Result;
use plana_rhi::wgpu;
use plana_rhi::{ComputePipeline, Gpu, Pipeline, RenderPipeline, RenderRecipe};

/// What the shaders of many passes read. SceneBindings.slang has the names.
pub struct SharedGroups {
    /// In the order of the sets in the shaders.
    pub groups: [wgpu::BindGroup; 3],
}

impl SharedGroups {
    /// Binds what the pipeline reads, and nothing else: a pass may be drawing into the rest.
    pub fn set_for_drawing(&self, pass: &mut wgpu::RenderPass<'_>, pipeline: &RenderPipeline) {
        pass.set_pipeline(&pipeline.pipeline);
        for (index, group) in self.read_by(pipeline) {
            pass.set_bind_group(index, group, &[]);
        }
    }

    /// Like `set_for_drawing`, for a compute shader.
    pub fn set_for_computing(&self, pass: &mut wgpu::ComputePass<'_>, pipeline: &ComputePipeline) {
        pass.set_pipeline(&pipeline.pipeline);
        for (index, group) in self.read_by(pipeline) {
            pass.set_bind_group(index, group, &[]);
        }
    }

    fn read_by<P>(&self, pipeline: &Pipeline<P>) -> impl Iterator<Item = (u32, &wgpu::BindGroup)> {
        let reads = |&(index, _): &(u32, _)| pipeline.group(index).is_some();
        (0..).zip(&self.groups).filter(reads)
    }
}

/// Adds the light of something in the air, and keeps the share in alpha of what lies behind it.
pub const TRANSMITTANCE_BLEND: wgpu::BlendState = wgpu::BlendState {
    color: wgpu::BlendComponent {
        src_factor: wgpu::BlendFactor::One,
        dst_factor: wgpu::BlendFactor::SrcAlpha,
        operation: wgpu::BlendOperation::Add,
    },
    alpha: wgpu::BlendComponent {
        src_factor: wgpu::BlendFactor::Zero,
        dst_factor: wgpu::BlendFactor::One,
        operation: wgpu::BlendOperation::Add,
    },
};

/// Clears a color target, or keeps what is in it without a color.
pub fn color_attachment(
    view: &wgpu::TextureView,
    clear: Option<wgpu::Color>,
) -> wgpu::RenderPassColorAttachment<'_> {
    wgpu::RenderPassColorAttachment {
        view,
        depth_slice: None,
        resolve_target: None,
        ops: wgpu::Operations {
            load: clear.map_or(wgpu::LoadOp::Load, wgpu::LoadOp::Clear),
            store: wgpu::StoreOp::Store,
        },
    }
}

/// Draws the fullscreen triangle of Fullscreen.slang over a whole target.
pub fn draw_fullscreen<'a, T: bytemuck::NoUninit>(
    encoder: &mut wgpu::CommandEncoder,
    target: &wgpu::TextureView,
    pipeline: &RenderPipeline,
    own_group: impl Into<Option<&'a wgpu::BindGroup>>,
    constants: &T,
) {
    let groups = own_group.into().map(|group| (3, group));
    draw_fullscreen_with(encoder, target, pipeline, groups.as_slice(), constants);
}

/// Like `draw_fullscreen`, with every group that the shaders read and its place.
pub fn draw_fullscreen_with<T: bytemuck::NoUninit>(
    encoder: &mut wgpu::CommandEncoder,
    target: &wgpu::TextureView,
    pipeline: &RenderPipeline,
    groups: &[(u32, &wgpu::BindGroup)],
    constants: &T,
) {
    let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
        // The triangle covers everything, so what was there need not be read.
        color_attachments: &[Some(color_attachment(target, Some(wgpu::Color::BLACK)))],
        ..Default::default()
    });
    pass.set_pipeline(&pipeline.pipeline);
    for &(place, group) in groups {
        pass.set_bind_group(place, group, &[]);
    }
    pass.set_immediates(0, bytemuck::bytes_of(constants));
    pass.draw(0..3, 0..1);
}

/// A fullscreen pass that writes the light of the picture anew.
pub fn fullscreen_light_pipeline(
    gpu: &Gpu,
    module: &str,
    fragment: &'static str,
) -> Result<RenderPipeline> {
    gpu.render_pipeline(&RenderRecipe {
        targets: &[Some(surfaces::HDR_FORMAT.into())],
        ..RenderRecipe::fullscreen(module, fragment)
    })
}

/// Runs a compute shader that reads its own group alone.
pub fn dispatch<T: bytemuck::NoUninit>(
    encoder: &mut wgpu::CommandEncoder,
    pipeline: &ComputePipeline,
    own_group: &wgpu::BindGroup,
    constants: &T,
    (x, y, z): (u32, u32, u32),
) {
    let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor::default());
    pass.set_pipeline(&pipeline.pipeline);
    pass.set_bind_group(3, own_group, &[]);
    pass.set_immediates(0, bytemuck::bytes_of(constants));
    pass.dispatch_workgroups(x, y, z);
}

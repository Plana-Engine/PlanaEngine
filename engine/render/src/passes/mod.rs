//! One file for each pass, with its pipelines and what it draws into.

pub mod bloom;
pub mod culling;
pub mod deform;
pub mod depth_of_field;
pub mod exposure;
pub mod motion_blur;
pub mod ray_scene;
pub mod shadows;
pub mod sky_light;
pub mod sun_visibility;
pub mod surfaces;
pub mod taa;
pub mod tone_mapping;

use plana_core::error::Result;
use plana_rhi::wgpu;
use plana_rhi::{ComputePipeline, Gpu, Pipeline, RenderPipeline, RenderRecipe};

/// What the shaders of many passes read. SceneBindings.slang has the names.
pub struct SharedGroups {
    /// In the order of the sets in the shaders.
    pub groups: [wgpu::BindGroup; 3],
    /// Only for passes that trace, after the ray scene is built.
    pub rays: Option<wgpu::BindGroup>,
}

impl SharedGroups {
    /// Binds what the pipeline reads, and nothing else: a pass may be drawing into the rest.
    pub fn set_for_drawing(&self, pass: &mut wgpu::RenderPass<'_>, pipeline: &RenderPipeline) {
        pass.set_pipeline(&pipeline.pipeline);
        for (index, group) in self.read_by(pipeline) {
            pass.set_bind_group(index, group, &[]);
        }
    }

    pub fn read_by<P>(
        &self,
        pipeline: &Pipeline<P>,
    ) -> impl Iterator<Item = (u32, &wgpu::BindGroup)> {
        let reads = |&(index, _): &(u32, _)| pipeline.group(index).is_some();
        let rays = self.rays.iter().map(|group| (ray_scene::GROUP, group));
        (0..).zip(&self.groups).chain(rays).filter(reads)
    }
}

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
    let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
        // The triangle covers everything, so what was there need not be read.
        color_attachments: &[Some(color_attachment(target, Some(wgpu::Color::BLACK)))],
        ..Default::default()
    });
    pass.set_pipeline(&pipeline.pipeline);
    if let Some(group) = own_group.into() {
        pass.set_bind_group(3, group, &[]);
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

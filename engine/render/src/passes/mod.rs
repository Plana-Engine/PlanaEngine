//! One file for each pass, with its pipelines and what it draws into.

pub mod culling;
pub mod local_shadows;
pub mod normal_roughness;
pub mod screen_occlusion;
pub mod screen_reflections;
pub mod shadows;
pub mod sky_light;
pub mod surfaces;
pub mod taa;
pub mod tone_mapping;

use plana_rhi::wgpu;
use plana_rhi::{Pipeline, RenderPipeline};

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

    pub fn read_by<P>(
        &self,
        pipeline: &Pipeline<P>,
    ) -> impl Iterator<Item = (u32, &wgpu::BindGroup)> {
        let reads = |&(index, _): &(u32, _)| pipeline.group(index).is_some();
        (0..).zip(&self.groups).filter(reads)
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
    let mut pass = begin_fullscreen(encoder, [target]);
    pass.set_pipeline(&pipeline.pipeline);
    finish_fullscreen(&mut pass, own_group.into(), constants);
}

/// The same for shaders that also read what passes share.
pub fn draw_fullscreen_with<T: bytemuck::NoUninit, const N: usize>(
    encoder: &mut wgpu::CommandEncoder,
    targets: [&wgpu::TextureView; N],
    pipeline: &RenderPipeline,
    shared: &SharedGroups,
    own_group: &wgpu::BindGroup,
    constants: &T,
) {
    let mut pass = begin_fullscreen(encoder, targets);
    shared.set_for_drawing(&mut pass, pipeline);
    finish_fullscreen(&mut pass, Some(own_group), constants);
}

fn begin_fullscreen<'a, const N: usize>(
    encoder: &'a mut wgpu::CommandEncoder,
    targets: [&wgpu::TextureView; N],
) -> wgpu::RenderPass<'a> {
    // The triangle covers everything, so what was there need not be read.
    let cleared = targets.map(|target| Some(color_attachment(target, Some(wgpu::Color::BLACK))));
    encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
        color_attachments: &cleared,
        ..Default::default()
    })
}

fn finish_fullscreen<T: bytemuck::NoUninit>(
    pass: &mut wgpu::RenderPass<'_>,
    own_group: Option<&wgpu::BindGroup>,
    constants: &T,
) {
    if let Some(group) = own_group {
        pass.set_bind_group(3, group, &[]);
    }
    pass.set_immediates(0, bytemuck::bytes_of(constants));
    pass.draw(0..3, 0..1);
}

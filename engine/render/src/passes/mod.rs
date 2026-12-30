//! One file for each pass, with its pipelines and what it draws into.

pub mod bloom;
pub mod culling;
pub mod debug_lines;
pub mod deform;
pub mod depth_of_field;
pub mod exposure;
pub mod fog;
pub mod ground_marks;
pub mod light_glows;
pub mod local_shadows;
pub mod mix_cloth_folds;
pub mod motion_blur;
pub mod occlusion_culling;
pub mod particle_refraction;
pub mod particles;
pub mod precipitation;
pub mod present;
pub mod probe_gi;
pub mod ray_scene;
pub mod rect_light_visibility;
pub mod reflection_probes;
pub mod screen_occlusion;
pub mod screen_reflections;
pub mod sea;
pub mod selection_outline;
pub mod shadows;
pub mod sky_cover;
pub mod sky_light;
pub mod snow_mesh;
pub mod sun_visibility;
pub mod surfaces;
pub mod taa;
pub mod tone_mapping;
pub mod toon;
pub mod ui_overlay;
pub mod water_ripples;

use plana_core::error::Result;
use plana_rhi::OWN_GROUP;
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

    /// For a pass that has none of them yet.
    pub fn for_pass(&self) -> GroupsOfPass<'_> {
        GroupsOfPass {
            shared: self,
            is_set: [false; 5],
        }
    }

    /// Like `set_for_drawing`, for a compute shader.
    pub fn set_for_computing(&self, pass: &mut wgpu::ComputePass<'_>, pipeline: &ComputePipeline) {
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

/// Shared groups for a pass that draws many things. It sets each only once, because wgpu looks at all textures of a group
/// whenever it is set.
pub struct GroupsOfPass<'a> {
    shared: &'a SharedGroups,
    is_set: [bool; 5],
}

impl GroupsOfPass<'_> {
    /// Like `SharedGroups::set_for_drawing`.
    pub fn set_for_drawing(&mut self, pass: &mut wgpu::RenderPass<'_>, pipeline: &RenderPipeline) {
        pass.set_pipeline(&pipeline.pipeline);
        for (index, group) in self.shared.read_by(pipeline) {
            if !std::mem::replace(&mut self.is_set[index as usize], true) {
                pass.set_bind_group(index, group, &[]);
            }
        }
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

/// Makes a color target black and see-through.
pub fn clear(encoder: &mut wgpu::CommandEncoder, target: &wgpu::TextureView) {
    let nothing = Some(wgpu::Color::TRANSPARENT);
    encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
        label: Some("clear"),
        color_attachments: &[Some(color_attachment(target, nothing))],
        ..Default::default()
    });
}

/// Draws the fullscreen triangle of Fullscreen.slang over a whole target.
pub fn draw_fullscreen<'a, T: bytemuck::NoUninit>(
    encoder: &mut wgpu::CommandEncoder,
    target: &wgpu::TextureView,
    pipeline: &RenderPipeline,
    own_group: impl Into<Option<&'a wgpu::BindGroup>>,
    constants: &T,
) {
    let mut pass = begin_fullscreen(encoder, &pipeline.label, [target]);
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
    let mut pass = begin_fullscreen(encoder, &pipeline.label, targets);
    shared.set_for_drawing(&mut pass, pipeline);
    finish_fullscreen(&mut pass, Some(own_group), constants);
}

fn begin_fullscreen<'a, const N: usize>(
    encoder: &'a mut wgpu::CommandEncoder,
    label: &str,
    targets: [&wgpu::TextureView; N],
) -> wgpu::RenderPass<'a> {
    // The triangle covers everything, so what was there need not be read.
    let cleared = targets.map(|target| Some(color_attachment(target, Some(wgpu::Color::BLACK))));
    encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
        label: Some(label),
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
        pass.set_bind_group(OWN_GROUP, group, &[]);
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
        targets: &[Some(crate::surface_pipelines::HDR_FORMAT.into())],
        ..RenderRecipe::fullscreen(module, fragment)
    })
}

/// Runs a compute shader that reads its own group alone.
pub fn dispatch<T: bytemuck::NoUninit>(
    encoder: &mut wgpu::CommandEncoder,
    pipeline: &ComputePipeline,
    own_group: &wgpu::BindGroup,
    constants: &T,
    groups: (u32, u32, u32),
) {
    let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor {
        label: Some(&pipeline.label),
        ..Default::default()
    });
    pass.set_pipeline(&pipeline.pipeline);
    finish_dispatch(&mut pass, own_group, constants, groups);
}

/// The same for shaders that also read what passes share.
pub fn dispatch_with<T: bytemuck::NoUninit>(
    encoder: &mut wgpu::CommandEncoder,
    pipeline: &ComputePipeline,
    shared: &SharedGroups,
    own_group: &wgpu::BindGroup,
    constants: &T,
    groups: (u32, u32, u32),
) {
    let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor {
        label: Some(&pipeline.label),
        ..Default::default()
    });
    shared.set_for_computing(&mut pass, pipeline);
    finish_dispatch(&mut pass, own_group, constants, groups);
}

fn finish_dispatch<T: bytemuck::NoUninit>(
    pass: &mut wgpu::ComputePass<'_>,
    own_group: &wgpu::BindGroup,
    constants: &T,
    (x, y, z): (u32, u32, u32),
) {
    pass.set_bind_group(OWN_GROUP, own_group, &[]);
    pass.set_immediates(0, bytemuck::bytes_of(constants));
    pass.dispatch_workgroups(x, y, z);
}

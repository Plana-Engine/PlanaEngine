//! The line around the objects that are selected in the tools.

use plana_core::error::Result;
use plana_rhi::OWN_GROUP;
use plana_rhi::wgpu;
use plana_rhi::{Gpu, RenderPipeline, RenderRecipe, ShaderEntry, TargetTexture};

use super::tone_mapping::DISPLAY_FORMAT;
use super::{SharedGroups, color_attachment};
use crate::geometry::{Geometry, SHADOW_VERTICES};
use crate::globals::FrameView;
use crate::gpu_types::{SelectionOutlinePushConstants, ShadowPushConstants, columns};
use crate::instances::Instances;

const MASK_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::R8Unorm;

pub struct SelectionOutline {
    mask: RenderPipeline,
    outline: RenderPipeline,
    /// White where a selected object is. Only the tools need it.
    mask_target: Option<TargetTexture>,
}

impl SelectionOutline {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        Ok(Self {
            // An object covers the same pixels as its shadow does from the camera.
            mask: gpu.render_pipeline(&RenderRecipe {
                vertex: ShaderEntry::new("ShadowDepth", "VertexMain"),
                vertex_buffers: &[Some(SHADOW_VERTICES)],
                targets: &[Some(MASK_FORMAT.into())],
                ..RenderRecipe::fullscreen("ShadowDepth", "FragmentMainMask")
            })?,
            outline: gpu.render_pipeline(&RenderRecipe {
                targets: &[Some(wgpu::ColorTargetState {
                    format: DISPLAY_FORMAT,
                    blend: Some(wgpu::BlendState::ALPHA_BLENDING),
                    write_mask: wgpu::ColorWrites::ALL,
                })],
                ..RenderRecipe::fullscreen("SelectionOutline", "FragmentMain")
            })?,
            mask_target: None,
        })
    }

    pub fn record(
        &mut self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        shared: &SharedGroups,
        geometry: &Geometry,
        instances: &Instances,
        view: &FrameView,
        target: &TargetTexture,
    ) -> Result<()> {
        if instances.selected.is_empty() {
            self.mask_target = None;
            return Ok(());
        }
        let fits =
            |mask: &TargetTexture| (mask.texture.width(), mask.texture.height()) == view.size;
        let mask = self
            .mask_target
            .take()
            .filter(fits)
            .unwrap_or_else(|| gpu.target("selection mask", view.size, MASK_FORMAT));
        let mask = self.mask_target.insert(mask);

        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("selection mask"),
            color_attachments: &[Some(color_attachment(&mask.view, Some(wgpu::Color::BLACK)))],
            ..Default::default()
        });
        geometry.set_on(&mut pass);
        shared.set_for_drawing(&mut pass, &self.mask);
        let constants = ShadowPushConstants {
            light_view_proj: columns(&view.view_projection),
            holds_plants_still: 0,
            padding0: [0; 3],
        };
        pass.set_immediates(0, bytemuck::bytes_of(&constants));
        for &index in &instances.selected {
            let instance = &instances.data[index as usize];
            let indices = instance.first_index..instance.first_index + instance.index_count;
            pass.draw_indexed(indices, instance.base_vertex, index..index + 1);
        }
        drop(pass);

        let reads = [("Mask", (&mask.read_view).into())];
        let group = self.outline.bind(gpu, &reads)?;
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("selection outline"),
            color_attachments: &[Some(color_attachment(&target.view, None))],
            ..Default::default()
        });
        pass.set_pipeline(&self.outline.pipeline);
        pass.set_bind_group(OWN_GROUP, &group, &[]);
        let constants = SelectionOutlinePushConstants {
            inverse_resolution: [1.0 / view.size.0 as f32, 1.0 / view.size.1 as f32],
            ..Default::default()
        };
        pass.set_immediates(0, bytemuck::bytes_of(&constants));
        pass.draw(0..3, 0..1);
        Ok(())
    }
}

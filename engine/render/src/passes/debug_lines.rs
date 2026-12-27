//! Lines that show what cannot be seen in the picture, such as colliders and paths.

use bytemuck::{Pod, Zeroable};
use plana_core::error::Result;
use plana_rhi::wgpu;
use plana_rhi::{Gpu, RenderPipeline, RenderRecipe, ShaderEntry, StorageBuffer, TargetTexture};

use super::color_attachment;
use super::tone_mapping::DISPLAY_FORMAT;
use crate::globals::FrameView;
use crate::gpu_types::{LinePushConstants, columns};
use crate::scene::DebugLine;
use crate::surface_pipelines::depth_state;

#[derive(Clone, Copy, Pod, Zeroable)]
#[repr(C)]
struct LineVertex {
    position: [f32; 3],
    color: [f32; 4],
}

const LINE_VERTICES: wgpu::VertexBufferLayout<'static> = wgpu::VertexBufferLayout {
    array_stride: size_of::<LineVertex>() as u64,
    step_mode: wgpu::VertexStepMode::Vertex,
    attributes: &wgpu::vertex_attr_array![0 => Float32x3, 1 => Float32x4],
};

pub struct DebugLines {
    behind_surfaces: RenderPipeline,
    over_everything: RenderPipeline,
    vertices: StorageBuffer<LineVertex>,
}

impl DebugLines {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        let pipeline = |depth_compare| {
            gpu.render_pipeline(&RenderRecipe {
                vertex: ShaderEntry::new("DebugLine", "VertexMain"),
                vertex_buffers: &[Some(LINE_VERTICES)],
                targets: &[Some(DISPLAY_FORMAT.into())],
                primitive: wgpu::PrimitiveState {
                    topology: wgpu::PrimitiveTopology::LineList,
                    ..Default::default()
                },
                depth: Some(wgpu::DepthStencilState {
                    depth_compare: Some(depth_compare),
                    ..depth_state(false)
                }),
                ..RenderRecipe::fullscreen("DebugLine", "FragmentMain")
            })
        };
        Ok(Self {
            behind_surfaces: pipeline(wgpu::CompareFunction::LessEqual)?,
            over_everything: pipeline(wgpu::CompareFunction::Always)?,
            vertices: StorageBuffer::with_usage(gpu, "debug lines", wgpu::BufferUsages::VERTEX),
        })
    }

    pub fn record(
        &mut self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        lines: &[DebugLine],
        view: &FrameView,
        depth: &TargetTexture,
        target: &TargetTexture,
    ) {
        if lines.is_empty() {
            return;
        }
        let (tested, over): (Vec<&DebugLine>, Vec<&DebugLine>) =
            lines.iter().partition(|line| line.depth_test);
        let vertices: Vec<_> = tested
            .iter()
            .chain(&over)
            .flat_map(|line| {
                [line.start, line.end].map(|position| LineVertex {
                    position: position.to_array(),
                    color: line.color.to_array(),
                })
            })
            .collect();
        self.vertices.write(gpu, &vertices);
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("debug lines"),
            color_attachments: &[Some(color_attachment(&target.view, None))],
            depth_stencil_attachment: Some(wgpu::RenderPassDepthStencilAttachment {
                view: &depth.view,
                depth_ops: None,
                stencil_ops: None,
            }),
            ..Default::default()
        });
        pass.set_vertex_buffer(0, self.vertices.buffer.slice(..));
        let constants = LinePushConstants {
            camera_relative_view_proj: columns(&view.view_projection),
        };
        let tested_end = tested.len() as u32 * 2;
        for (pipeline, range) in [
            (&self.behind_surfaces, 0..tested_end),
            (&self.over_everything, tested_end..vertices.len() as u32),
        ] {
            pass.set_pipeline(&pipeline.pipeline);
            pass.set_immediates(0, bytemuck::bytes_of(&constants));
            pass.draw(range, 0..1);
        }
    }
}

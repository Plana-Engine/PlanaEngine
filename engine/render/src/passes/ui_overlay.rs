//! Draws the UI over a finished picture.

use plana_core::error::Result;
use plana_core::ui_draw::{UiDrawCommand, UiDrawList, UiRect, UiScissor, UiShape, UiVertex};
use plana_rhi::OWN_GROUP;
use plana_rhi::wgpu;
use plana_rhi::{Gpu, RenderPipeline, RenderRecipe, ShaderEntry, StorageBuffer, TargetTexture};

use super::color_attachment;
use super::tone_mapping::DISPLAY_FORMAT;
use crate::gpu_types::{OverlayPushConstants, UiShapeKind};
use crate::ui_textures::{UiTextureSet, UiTextures};

const UI_VERTICES: wgpu::VertexBufferLayout<'static> = wgpu::VertexBufferLayout {
    array_stride: size_of::<UiVertex>() as u64,
    step_mode: wgpu::VertexStepMode::Vertex,
    attributes: &wgpu::vertex_attr_array![0 => Float32x2, 1 => Float32x2, 2 => Unorm8x4],
};

pub struct UiOverlay {
    pipeline: RenderPipeline,
    vertices: StorageBuffer<UiVertex>,
    indices: StorageBuffer<u32>,
}

/// The part that lies in the target, as x, y, width and height. `None` when nothing does.
fn part_in_target(scissor: UiScissor, target: &wgpu::Texture) -> Option<[u32; 4]> {
    let side = |start: i32, length: u32, end: u32| {
        let clamped = |at: i64| at.clamp(0, i64::from(end)) as u32;
        let first = clamped(i64::from(start));
        (first, clamped(i64::from(start) + i64::from(length)) - first)
    };
    let (x, width) = side(scissor.x, scissor.width, target.width());
    let (y, height) = side(scissor.y, scissor.height, target.height());
    (width > 0 && height > 0).then_some([x, y, width, height])
}

fn textures_of(command: &UiDrawCommand) -> UiTextureSet {
    let picture = command.texture;
    let (chroma_blue, chroma_red) = match command.shape {
        UiShape::Video {
            chroma_blue_texture,
            chroma_red_texture,
            ..
        } => (chroma_blue_texture, chroma_red_texture),
        _ => (picture, picture),
    };
    UiTextureSet {
        picture,
        chroma_blue,
        chroma_red,
    }
}

fn constants_of(shape: &UiShape, clip_per_pixel: [f32; 2]) -> OverlayPushConstants {
    let of_rect = |shape_kind, rect: &UiRect| OverlayPushConstants {
        shape_kind,
        clip_per_pixel,
        corner_radii: rect.corner_radii.to_array(),
        rect_min: rect.min.to_array(),
        rect_size: rect.size.to_array(),
        gradient_direction: rect.gradient_direction.to_array(),
        border_width: rect.border_width,
        border_color_rgba8: rect.border_color,
        gradient_end_color_rgba8: rect.gradient_end_color,
        rect_rotation_radians: rect.rotation.0,
        radial_fraction: rect.radial_fraction,
        radial_start_radians: rect.radial_start.0,
        ..Default::default()
    };
    match shape {
        UiShape::Triangles => OverlayPushConstants {
            clip_per_pixel,
            ..Default::default()
        },
        UiShape::Rect(rect) => of_rect(UiShapeKind::Rect, rect),
        UiShape::Video { rect, .. } => of_rect(UiShapeKind::Video, rect),
        UiShape::SdfText { grow_pixels } => OverlayPushConstants {
            shape_kind: UiShapeKind::SdfText,
            clip_per_pixel,
            text_grow_pixels: *grow_pixels,
            ..Default::default()
        },
    }
}

impl UiOverlay {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        Ok(Self {
            pipeline: gpu.render_pipeline(&RenderRecipe {
                vertex: ShaderEntry::new("Overlay2D", "VertexMain"),
                vertex_buffers: &[Some(UI_VERTICES)],
                targets: &[Some(wgpu::ColorTargetState {
                    format: DISPLAY_FORMAT,
                    blend: Some(wgpu::BlendState::ALPHA_BLENDING),
                    write_mask: wgpu::ColorWrites::ALL,
                })],
                ..RenderRecipe::fullscreen("Overlay2D", "FragmentMain")
            })?,
            vertices: StorageBuffer::with_usage(gpu, "ui vertices", wgpu::BufferUsages::VERTEX),
            indices: StorageBuffer::with_usage(gpu, "ui indices", wgpu::BufferUsages::INDEX),
        })
    }

    /// Clears the target first when it gets a color.
    pub fn record(
        &mut self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        list: &UiDrawList,
        textures: &mut UiTextures,
        target: &TargetTexture,
        clear: Option<wgpu::Color>,
    ) -> Result<()> {
        if list.is_empty() && clear.is_none() {
            return Ok(());
        }
        self.vertices.write(gpu, &list.vertices);
        self.indices.write(gpu, &list.indices);
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("ui"),
            color_attachments: &[Some(color_attachment(&target.view, clear))],
            ..Default::default()
        });
        pass.set_pipeline(&self.pipeline.pipeline);
        pass.set_vertex_buffer(0, self.vertices.buffer.slice(..));
        pass.set_index_buffer(self.indices.buffer.slice(..), wgpu::IndexFormat::Uint32);
        let clip_per_pixel = [
            2.0 / list.display_width as f32,
            2.0 / list.display_height as f32,
        ];
        for command in &list.commands {
            let part = part_in_target(command.scissor, &target.texture);
            let group = textures.group(gpu, &self.pipeline, textures_of(command))?;
            let (Some([x, y, width, height]), Some(group)) = (part, group) else {
                continue;
            };
            pass.set_scissor_rect(x, y, width, height);
            pass.set_bind_group(OWN_GROUP, &group, &[]);
            let constants = constants_of(&command.shape, clip_per_pixel);
            pass.set_immediates(0, bytemuck::bytes_of(&constants));
            let indices = command.first_index..command.first_index + command.index_count;
            pass.draw_indexed(indices, command.vertex_offset, 0..1);
        }
        Ok(())
    }
}

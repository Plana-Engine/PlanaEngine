//! The lamps of the parts of a level that are far away, each as a round glow that is never smaller than the pixels can
//! show.

use std::f32::consts::PI;

use bytemuck::{Pod, Zeroable};
use plana_core::error::Result;
use plana_rhi::wgpu;
use plana_rhi::{Gpu, RenderPipeline, RenderRecipe, ShaderEntry, StorageBuffer, TargetTexture};

use super::{SharedGroups, TRANSMITTANCE_BLEND, color_attachment};
use crate::globals::FrameView;
use crate::scene::LightGlow;
use crate::surface_pipelines::{HDR_FORMAT, depth_state};

/// Of a glow, in pixels: smaller ones would flicker as they move.
const LEAST_RADIUS: f32 = 1.0;
const VERTICES_OF_GLOW: u32 = 6;

#[derive(Clone, Copy, Debug, PartialEq, Pod, Zeroable)]
#[repr(C)]
pub struct GlowInstance {
    /// From the camera.
    pub position_and_radius: [f32; 4],
    /// In the middle, before the air in between.
    pub radiance: [f32; 3],
}

const GLOW_INSTANCES: wgpu::VertexBufferLayout<'static> = wgpu::VertexBufferLayout {
    array_stride: size_of::<GlowInstance>() as u64,
    step_mode: wgpu::VertexStepMode::Instance,
    attributes: &wgpu::vertex_attr_array![0 => Float32x4, 1 => Float32x3],
};

/// Those in the view. However small a lamp is in the picture, its light arrives.
pub fn place_glows(glows: &[LightGlow], view: &FrameView) -> Vec<GlowInstance> {
    let camera = &view.camera;
    let shape = camera.view_shape();
    let (forward, up) = (camera.forward, camera.up);
    let right = forward.cross(up);
    let placed = glows.iter().filter_map(|glow| {
        let position = glow.position.offset_from(camera.world_origin).as_vec3();
        let depth_m = position.dot(forward);
        if depth_m < camera.near_plane_m || depth_m > camera.far_plane_m {
            return None;
        }
        let half = shape.half_extent_at(depth_m);
        let pixel_m = 2.0 * half.y / view.size.1 as f32;
        let radius_m = (0.5 * glow.size_m).max(LEAST_RADIUS * pixel_m);
        if position.dot(right).abs() > half.x + radius_m
            || position.dot(up).abs() > half.y + radius_m
        {
            return None;
        }
        // What (1 - r^2)^2, the shape of a glow, adds up to over its disc.
        let area_m2 = PI * radius_m * radius_m / 3.0;
        let radiance = glow.intensity / area_m2;
        // Anti-aliasing mixes the colors of the screen: of a lamp that fills a part of a pixel no more than that part
        // is bright. Without this a lamp would grow where its glow takes the place of its mesh.
        let share_filled = (0.25 * PI * glow.size_m * glow.size_m / area_m2).min(0.99);
        let brightest = 1.0 / (1.0 - share_filled);
        let limit = brightest / radiance.max_element().max(brightest);
        Some(GlowInstance {
            position_and_radius: position.extend(radius_m).to_array(),
            radiance: (radiance * limit).to_array(),
        })
    });
    placed.collect()
}

pub struct LightGlows {
    pipeline: RenderPipeline,
    instances: StorageBuffer<GlowInstance>,
}

impl LightGlows {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        let target = wgpu::ColorTargetState {
            format: HDR_FORMAT,
            blend: Some(TRANSMITTANCE_BLEND),
            write_mask: wgpu::ColorWrites::ALL,
        };
        let recipe = RenderRecipe {
            vertex: ShaderEntry::new("LightGlow", "VertexMain"),
            vertex_buffers: &[Some(GLOW_INSTANCES)],
            targets: &[Some(target)],
            depth: Some(depth_state(false)),
            ..RenderRecipe::fullscreen("LightGlow", "FragmentMain")
        };
        Ok(Self {
            pipeline: gpu.render_pipeline(&recipe)?,
            instances: StorageBuffer::with_usage(gpu, "light glows", wgpu::BufferUsages::VERTEX),
        })
    }

    pub fn record(
        &mut self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        shared: &SharedGroups,
        glows: &[LightGlow],
        view: &FrameView,
        depth: &TargetTexture,
        color: &TargetTexture,
    ) {
        let instances = place_glows(glows, view);
        if instances.is_empty() {
            return;
        }
        self.instances.write(gpu, &instances);
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("light glows"),
            color_attachments: &[Some(color_attachment(&color.view, None))],
            depth_stencil_attachment: Some(wgpu::RenderPassDepthStencilAttachment {
                view: &depth.view,
                depth_ops: None,
                stencil_ops: None,
            }),
            ..Default::default()
        });
        shared.set_for_drawing(&mut pass, &self.pipeline);
        pass.set_vertex_buffer(0, self.instances.buffer.slice(..));
        pass.draw(0..VERTICES_OF_GLOW, 0..instances.len() as u32);
    }
}

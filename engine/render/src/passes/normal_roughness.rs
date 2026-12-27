//! The direction and the roughness of each surface that the picture shows, for passes that work on the picture.

use plana_core::error::Result;
use plana_rhi::wgpu;
use plana_rhi::{Gpu, RenderRecipe, ShaderEntry, TargetTexture};

use super::culling::Culling;
use super::surfaces::{
    PipelinesOfKinds, SurfaceTargets, depth_state, draw_kinds, pipelines_of_kinds,
};
use super::{SharedGroups, color_attachment};
use crate::draw_lists::SurfaceKind;
use crate::geometry::Geometry;
use crate::gpu_types::{PASS_FLAG_NO_SCENE_DEPTH, PbrPushConstants};

const FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rgba16Float;

pub struct NormalRoughness {
    pipelines: PipelinesOfKinds,
}

impl NormalRoughness {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        let recipe = |_| RenderRecipe {
            fragment: Some(ShaderEntry::new("PbrLit", "FragmentMainNormalRoughness")),
            targets: &[Some(wgpu::ColorTargetState {
                format: FORMAT,
                blend: None,
                write_mask: wgpu::ColorWrites::ALL,
            })],
            depth: Some(depth_state(false)),
            ..RenderRecipe::fullscreen("PbrLit", "FragmentMain")
        };
        Ok(Self {
            pipelines: pipelines_of_kinds(gpu, recipe)?,
        })
    }

    pub fn target(gpu: &Gpu, size: (u32, u32)) -> TargetTexture {
        gpu.target("normal and roughness", size, FORMAT)
    }

    /// Behind the depth of the same surfaces.
    pub fn record(
        &self,
        encoder: &mut wgpu::CommandEncoder,
        shared: &SharedGroups,
        geometry: &Geometry,
        culling: &Culling,
        surfaces: &SurfaceTargets,
        has_kind: [bool; SurfaceKind::COUNT],
        target: &TargetTexture,
    ) {
        /// Up, and fully rough.
        const NOTHING: wgpu::Color = wgpu::Color {
            r: 0.0,
            g: 1.0,
            b: 0.0,
            a: 1.0,
        };
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("normal and roughness"),
            color_attachments: &[Some(color_attachment(&target.view, Some(NOTHING)))],
            depth_stencil_attachment: Some(wgpu::RenderPassDepthStencilAttachment {
                view: &surfaces.depth.view,
                depth_ops: None,
                stencil_ops: None,
            }),
            ..Default::default()
        });
        geometry.set_on(&mut pass);
        let constants = PbrPushConstants {
            pass_flags: PASS_FLAG_NO_SCENE_DEPTH,
            ..Default::default()
        };
        draw_kinds(
            &mut pass,
            &self.pipelines,
            shared,
            culling,
            has_kind,
            &constants,
        );
    }
}

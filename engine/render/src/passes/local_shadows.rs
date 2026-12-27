//! The shadow map that the local lights share.

use plana_core::error::Result;
use plana_rhi::wgpu;
use plana_rhi::{Gpu, RenderPipeline};

use super::SharedGroups;
use super::culling::Culling;
use super::shadows::caster_pipeline;
use crate::draw_lists::{CasterKind, DrawList};
use crate::geometry::Geometry;
use crate::gpu_types::{ShadowPushConstants, columns};
use crate::local_lights::LocalShadowView;

pub struct LocalShadows {
    solid: RenderPipeline,
    shaded: RenderPipeline,
    /// None until a light throws a shadow.
    atlas: Option<Atlas>,
}

struct Atlas {
    resolution: u32,
    layer: wgpu::TextureView,
    /// The shaders read the maps of all lights as arrays.
    array: wgpu::TextureView,
}

impl Atlas {
    fn new(gpu: &Gpu, resolution: u32) -> Self {
        let texture = gpu.target(
            "local shadow atlas",
            (resolution, resolution),
            wgpu::TextureFormat::Depth32Float,
        );
        Self {
            resolution,
            layer: texture.view,
            array: texture.texture.create_view(&wgpu::TextureViewDescriptor {
                dimension: Some(wgpu::TextureViewDimension::D2Array),
                ..Default::default()
            }),
        }
    }
}

impl LocalShadows {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        let pipeline = |casters| caster_pipeline(gpu, casters, wgpu::PrimitiveState::default());
        Ok(Self {
            solid: pipeline(CasterKind::Solid)?,
            shaded: pipeline(CasterKind::Shaded)?,
            atlas: None,
        })
    }

    pub fn atlas(&self) -> Option<&wgpu::TextureView> {
        self.atlas.as_ref().map(|atlas| &atlas.array)
    }

    /// `wanted_resolution` is none for a frame without local shadows.
    pub fn resize(&mut self, gpu: &Gpu, wanted_resolution: Option<u32>) {
        if let Some(wanted) = wanted_resolution
            && self
                .atlas
                .as_ref()
                .is_none_or(|atlas| atlas.resolution != wanted)
        {
            self.atlas = Some(Atlas::new(gpu, wanted));
        }
    }

    pub fn record(
        &self,
        encoder: &mut wgpu::CommandEncoder,
        shared: &SharedGroups,
        geometry: &Geometry,
        culling: &Culling,
        views: &[LocalShadowView],
    ) {
        let Some(atlas) = self.atlas.as_ref().filter(|_| !views.is_empty()) else {
            return;
        };
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("local shadows"),
            depth_stencil_attachment: Some(wgpu::RenderPassDepthStencilAttachment {
                view: &atlas.layer,
                depth_ops: Some(wgpu::Operations {
                    load: wgpu::LoadOp::Clear(1.0),
                    store: wgpu::StoreOp::Store,
                }),
                stencil_ops: None,
            }),
            ..Default::default()
        });
        geometry.set_on(&mut pass);
        for (casters, pipeline) in [
            (CasterKind::Solid, &self.solid),
            (CasterKind::Shaded, &self.shaded),
        ] {
            shared.set_for_drawing(&mut pass, pipeline);
            for (
                index,
                LocalShadowView {
                    view_projection,
                    tile,
                    ..
                },
            ) in (0..).zip(views)
            {
                let [x, y, size] = [tile.x, tile.y, tile.size].map(|texels| texels as f32);
                pass.set_viewport(x, y, size, size, 0.0, 1.0);
                let constants = ShadowPushConstants {
                    light_view_proj: columns(view_projection),
                };
                pass.set_immediates(0, bytemuck::bytes_of(&constants));
                culling.draw(&mut pass, DrawList::LocalShadow { index, casters });
            }
        }
    }
}

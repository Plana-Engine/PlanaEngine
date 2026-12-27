//! The shadow maps of the sun.

use plana_core::error::Result;
use plana_core::math::Mat4;
use plana_rhi::wgpu;
use plana_rhi::{Gpu, RenderPipeline, RenderRecipe, ShaderEntry};

use super::SharedGroups;
use super::culling::Culling;
use crate::draw_lists::{CasterKind, DrawList};
use crate::geometry::{Geometry, SHADOW_VERTICES};
use crate::gpu_types::{ShadowPushConstants, columns};
use crate::shadow_cascades::{MAX_SHADOW_CASCADES, ShadowCascades};

/// Draws the depth of what stands in the way of light or rain.
pub struct Casters {
    solid: RenderPipeline,
    shaded: RenderPipeline,
}

pub struct SunShadows {
    casters: Casters,
    maps: ShadowMaps,
}

/// One layer for each cascade.
struct ShadowMaps {
    resolution: u32,
    layers: Vec<wgpu::TextureView>,
    all: wgpu::TextureView,
}

impl ShadowMaps {
    fn new(gpu: &Gpu, resolution: u32) -> Self {
        let texture = gpu.device.create_texture(&wgpu::TextureDescriptor {
            label: Some("sun shadow maps"),
            size: wgpu::Extent3d {
                width: resolution,
                height: resolution,
                depth_or_array_layers: MAX_SHADOW_CASCADES as u32,
            },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: wgpu::TextureFormat::Depth32Float,
            usage: wgpu::TextureUsages::RENDER_ATTACHMENT | wgpu::TextureUsages::TEXTURE_BINDING,
            view_formats: &[],
            texture_binding_view_dimension: None,
        });
        let layer = |layer| {
            texture.create_view(&wgpu::TextureViewDescriptor {
                dimension: Some(wgpu::TextureViewDimension::D2),
                base_array_layer: layer,
                array_layer_count: Some(1),
                ..Default::default()
            })
        };
        Self {
            resolution,
            layers: (0..MAX_SHADOW_CASCADES as u32).map(layer).collect(),
            all: texture.create_view(&wgpu::TextureViewDescriptor::default()),
        }
    }
}

/// Draws casters into a shadow map.
pub fn caster_pipeline(
    gpu: &Gpu,
    casters: CasterKind,
    primitive: wgpu::PrimitiveState,
) -> Result<RenderPipeline> {
    gpu.render_pipeline(&RenderRecipe {
        vertex: ShaderEntry::new("ShadowDepth", "VertexMain"),
        fragment: match casters {
            CasterKind::Solid => None,
            CasterKind::Shaded => Some(ShaderEntry::new("ShadowDepth", "FragmentMain")),
        },
        vertex_buffers: &[Some(SHADOW_VERTICES)],
        targets: &[],
        depth: Some(wgpu::DepthStencilState {
            format: wgpu::TextureFormat::Depth32Float,
            depth_write_enabled: Some(true),
            depth_compare: Some(wgpu::CompareFunction::LessEqual),
            stencil: wgpu::StencilState::default(),
            bias: wgpu::DepthBiasState {
                constant: 1,
                slope_scale: 1.75,
                clamp: 0.0,
            },
        }),
        primitive,
    })
}

impl Casters {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        let primitive = wgpu::PrimitiveState {
            // Casters in front of the map still throw their shadow into it.
            unclipped_depth: true,
            ..Default::default()
        };
        Ok(Self {
            solid: caster_pipeline(gpu, CasterKind::Solid, primitive)?,
            shaded: caster_pipeline(gpu, CasterKind::Shaded, primitive)?,
        })
    }

    pub fn record(
        &self,
        encoder: &mut wgpu::CommandEncoder,
        shared: &SharedGroups,
        geometry: &Geometry,
        culling: &Culling,
        map: &wgpu::TextureView,
        view_projection: &Mat4,
        list_of: impl Fn(CasterKind) -> DrawList,
    ) {
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("casters"),
            depth_stencil_attachment: Some(wgpu::RenderPassDepthStencilAttachment {
                view: map,
                depth_ops: Some(wgpu::Operations {
                    load: wgpu::LoadOp::Clear(1.0),
                    store: wgpu::StoreOp::Store,
                }),
                stencil_ops: None,
            }),
            ..Default::default()
        });
        geometry.set_on(&mut pass);
        let constants = ShadowPushConstants {
            light_view_proj: columns(view_projection),
        };
        for (casters, pipeline) in [
            (CasterKind::Solid, &self.solid),
            (CasterKind::Shaded, &self.shaded),
        ] {
            shared.set_for_drawing(&mut pass, pipeline);
            pass.set_immediates(0, bytemuck::bytes_of(&constants));
            culling.draw(&mut pass, list_of(casters));
        }
    }
}

impl SunShadows {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        Ok(Self {
            casters: Casters::new(gpu)?,
            maps: ShadowMaps::new(gpu, 256),
        })
    }

    /// For other maps of depth.
    pub fn casters(&self) -> &Casters {
        &self.casters
    }
    pub fn maps(&self) -> &wgpu::TextureView {
        &self.maps.all
    }
    pub fn resolution(&self) -> u32 {
        self.maps.resolution
    }

    pub fn resize(&mut self, gpu: &Gpu, wanted_resolution: u32) {
        let resolution = wanted_resolution.clamp(256, 4096);
        if resolution != self.maps.resolution {
            self.maps = ShadowMaps::new(gpu, resolution);
        }
    }

    pub fn record(
        &self,
        encoder: &mut wgpu::CommandEncoder,
        shared: &SharedGroups,
        geometry: &Geometry,
        culling: &Culling,
        cascades: &ShadowCascades,
    ) {
        let maps = (0..).zip(&self.maps.layers).zip(&cascades.view_projections);
        for ((cascade, map), view_projection) in maps {
            let list_of = |casters| DrawList::SunShadow { cascade, casters };
            self.casters.record(
                encoder,
                shared,
                geometry,
                culling,
                map,
                view_projection,
                list_of,
            );
        }
    }
}

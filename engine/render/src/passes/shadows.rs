//! The shadow maps of the sun.

use plana_core::error::Result;
use plana_rhi::wgpu;
use plana_rhi::{Gpu, RenderPipeline, RenderRecipe, ShaderEntry};

use super::culling::Culling;
use super::{SharedGroups, color_attachment};
use crate::draw_lists::{CasterKind, DrawList};
use crate::geometry::{Geometry, SHADOW_VERTICES};
use crate::gpu_types::{ShadowPushConstants, columns};
use crate::shadow_cascades::{MAX_SHADOW_CASCADES, ShadowCascades};

pub struct SunShadows {
    casters: CasterPipelines,
    maps: ShadowMaps,
    /// None while there are no toon characters.
    characters: Option<ShadowMaps>,
}

/// One layer for each cascade.
struct ShadowMaps {
    resolution: u32,
    layers: Vec<wgpu::TextureView>,
    all: wgpu::TextureView,
}

const DEPTH_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Depth32Float;
/// Names the character that the nearest caster belongs to, beside a shadow map of the same size.
pub const CHARACTER_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::R8Unorm;

impl ShadowMaps {
    fn new(gpu: &Gpu, label: &str, resolution: u32, format: wgpu::TextureFormat) -> Self {
        let texture = gpu.device.create_texture(&wgpu::TextureDescriptor {
            label: Some(label),
            size: wgpu::Extent3d {
                width: resolution,
                height: resolution,
                depth_or_array_layers: MAX_SHADOW_CASCADES as u32,
            },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format,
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

const DEPTH_LABEL: &str = "sun shadow maps";

/// Draw casters into a shadow map.
pub struct CasterPipelines {
    solid: RenderPipeline,
    shaded: RenderPipeline,
    /// The same as `shaded`, and names the character.
    with_character: RenderPipeline,
}

impl CasterPipelines {
    pub fn new(gpu: &Gpu, primitive: wgpu::PrimitiveState) -> Result<Self> {
        let pipeline = |vertex, fragment: Option<&'static str>, targets: &[_]| {
            gpu.render_pipeline(&RenderRecipe {
                vertex: ShaderEntry::new("ShadowDepth", vertex),
                fragment: fragment.map(|name| ShaderEntry::new("ShadowDepth", name)),
                vertex_buffers: &[Some(SHADOW_VERTICES)],
                targets,
                depth: Some(wgpu::DepthStencilState {
                    format: DEPTH_FORMAT,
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
        };
        Ok(Self {
            solid: pipeline("VertexMain", None, &[])?,
            shaded: pipeline("VertexMain", Some("FragmentMain"), &[])?,
            with_character: pipeline(
                "VertexMainWithCaster",
                Some("FragmentMainWithCaster"),
                &[Some(CHARACTER_FORMAT.into())],
            )?,
        })
    }

    /// Fills one shadow map and, where there is one, the map of characters beside it. `draw` draws all casters of a
    /// kind.
    pub fn record(
        &self,
        encoder: &mut wgpu::CommandEncoder,
        depth: &wgpu::TextureView,
        characters: Option<&wgpu::TextureView>,
        draw: impl Fn(&mut wgpu::RenderPass<'_>, &RenderPipeline, CasterKind),
    ) {
        let onto = |load| wgpu::RenderPassDepthStencilAttachment {
            view: depth,
            depth_ops: Some(wgpu::Operations {
                load,
                store: wgpu::StoreOp::Store,
            }),
            stencil_ops: None,
        };
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("shadow"),
            depth_stencil_attachment: Some(onto(wgpu::LoadOp::Clear(1.0))),
            ..Default::default()
        });
        draw(&mut pass, &self.solid, CasterKind::Solid);
        let Some(characters) = characters else {
            draw(&mut pass, &self.shaded, CasterKind::Shaded);
            return;
        };
        drop(pass);
        // After the solid casters, so that a character is named only where nothing solid is nearer to the light.
        let nobody = Some(wgpu::Color::TRANSPARENT);
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("shadow of characters"),
            color_attachments: &[Some(color_attachment(characters, nobody))],
            depth_stencil_attachment: Some(onto(wgpu::LoadOp::Load)),
            ..Default::default()
        });
        draw(&mut pass, &self.with_character, CasterKind::Shaded);
    }
}

impl SunShadows {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        let primitive = wgpu::PrimitiveState {
            // Casters in front of the map still throw their shadow into it.
            unclipped_depth: true,
            ..Default::default()
        };
        Ok(Self {
            casters: CasterPipelines::new(gpu, primitive)?,
            maps: ShadowMaps::new(gpu, DEPTH_LABEL, 256, DEPTH_FORMAT),
            characters: None,
        })
    }

    /// For other maps of depth.
    pub fn casters(&self) -> &CasterPipelines {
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
            self.maps = ShadowMaps::new(gpu, DEPTH_LABEL, resolution, DEPTH_FORMAT);
        }
    }

    /// Makes room to tell the casters of the characters apart, or gives it back.
    pub fn set_marks_characters(&mut self, gpu: &Gpu, marks: bool) {
        let resolution = self.maps.resolution;
        let old = self.characters.take().filter(|_| marks);
        let old = old.filter(|maps| maps.resolution == resolution);
        self.characters = old.or_else(|| {
            marks.then(|| {
                ShadowMaps::new(gpu, "sun shadow characters", resolution, CHARACTER_FORMAT)
            })
        });
    }

    pub fn characters(&self) -> Option<&wgpu::TextureView> {
        self.characters.as_ref().map(|maps| &maps.all)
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
            let characters = self.characters.as_ref();
            let characters = characters.map(|maps| &maps.layers[cascade as usize]);
            let constants = ShadowPushConstants {
                light_view_proj: columns(view_projection),
            };
            self.casters
                .record(encoder, map, characters, |pass, pipeline, casters| {
                    geometry.set_on(pass);
                    shared.set_for_drawing(pass, pipeline);
                    pass.set_immediates(0, bytemuck::bytes_of(&constants));
                    culling.draw(pass, DrawList::SunShadow { cascade, casters });
                });
        }
    }
}

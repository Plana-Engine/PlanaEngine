//! The shadow map that the local lights share.

use plana_core::error::Result;
use plana_rhi::Gpu;
use plana_rhi::wgpu;

use super::SharedGroups;
use super::culling::Culling;
use super::shadows::{CHARACTER_FORMAT, CasterPipelines, EMPTY};
use crate::draw_lists::DrawList;
use crate::geometry::Geometry;
use crate::gpu_types::{ShadowPushConstants, columns};
use crate::local_lights::LocalShadowView;

pub struct LocalShadows {
    casters: CasterPipelines,
    /// None until a light throws a shadow.
    atlas: Option<Atlas>,
    /// None unless a light shines on toon characters as the sun does.
    characters: Option<Atlas>,
}

struct Atlas {
    resolution: u32,
    layer: wgpu::TextureView,
    /// The shaders read the maps of all lights as arrays.
    array: wgpu::TextureView,
}

impl Atlas {
    fn new(gpu: &Gpu, label: &str, resolution: u32, format: wgpu::TextureFormat) -> Self {
        let texture = gpu.target(label, (resolution, resolution), format);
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
        Ok(Self {
            casters: CasterPipelines::new(gpu, wgpu::PrimitiveState::default())?,
            atlas: None,
            characters: None,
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
            let format = wgpu::TextureFormat::Depth32Float;
            self.atlas = Some(Atlas::new(gpu, "local shadow atlas", wanted, format));
        }
    }

    /// Makes room to tell the casters of the characters apart, or gives it back.
    pub fn set_marks_characters(&mut self, gpu: &Gpu, marks: bool) {
        let Some(resolution) = self.atlas.as_ref().map(|atlas| atlas.resolution) else {
            return;
        };
        let old = self.characters.take().filter(|_| marks);
        let old = old.filter(|atlas| atlas.resolution == resolution);
        self.characters = old.or_else(|| {
            let label = "local shadow characters";
            marks.then(|| Atlas::new(gpu, label, resolution, CHARACTER_FORMAT))
        });
    }

    pub fn characters(&self) -> Option<&wgpu::TextureView> {
        self.characters.as_ref().map(|atlas| &atlas.array)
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
        let characters = self.characters.as_ref().map(|atlas| &atlas.layer);
        self.casters.record(
            encoder,
            &atlas.layer,
            characters,
            EMPTY,
            |pass, pipeline, casters| {
                geometry.set_on(pass);
                shared.set_for_drawing(pass, pipeline);
                for (index, view) in (0..).zip(views) {
                    let tile = &view.tile;
                    let [x, y, size] = [tile.x, tile.y, tile.size].map(|texels| texels as f32);
                    pass.set_viewport(x, y, size, size, 0.0, 1.0);
                    let constants = ShadowPushConstants {
                        light_view_proj: columns(&view.view_projection),
                        holds_plants_still: 0,
                        padding0: [0; 3],
                    };
                    pass.set_immediates(0, bytemuck::bytes_of(&constants));
                    culling.draw(pass, DrawList::LocalShadow { index, casters });
                }
            },
        );
    }
}

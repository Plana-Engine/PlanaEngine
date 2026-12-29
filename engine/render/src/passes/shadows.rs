//! The shadow maps of the sun.

use plana_core::error::Result;
use plana_rhi::wgpu;
use plana_rhi::{Gpu, RenderPipeline, RenderRecipe, ShaderEntry};

use super::culling::Culling;
use super::{SharedGroups, color_attachment};
use crate::camera::Camera;
use crate::draw_lists::{CasterKind, DrawList};
use crate::geometry::{Geometry, SHADOW_VERTICES};
use crate::gpu_types::{ShadowPushConstants, columns};
use crate::settings::EnvironmentSettings;
use crate::shadow_cascades::{FIRST_FAR_CASCADE, KeptPlaces, MAX_SHADOW_CASCADES, ShadowCascades};
use plana_core::math::Vec3;

pub struct SunShadows {
    casters: CasterPipelines,
    maps: ShadowMaps,
    /// None while there are no toon characters.
    characters: Option<ShadowMaps>,
    /// None while there are no plants with shadows.
    far_plants: Option<FarPlants>,
}

/// The shadows of grass and reeds alone in the far cascades, drawn once for several frames.
struct FarPlants {
    maps: ShadowMaps,
    places: KeptPlaces,
    frame: u64,
}

/// One layer for each cascade.
struct ShadowMaps {
    texture: wgpu::Texture,
    resolution: u32,
    layers: Vec<wgpu::TextureView>,
    all: wgpu::TextureView,
}

const DEPTH_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Depth32Float;
/// Names the character that the nearest caster belongs to, beside a shadow map of the same size.
pub const CHARACTER_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::R8Unorm;

impl ShadowMaps {
    fn new(
        gpu: &Gpu,
        label: &str,
        resolution: u32,
        format: wgpu::TextureFormat,
        layer_count: usize,
    ) -> Self {
        let texture = gpu.device.create_texture(&wgpu::TextureDescriptor {
            label: Some(label),
            size: wgpu::Extent3d {
                width: resolution,
                height: resolution,
                depth_or_array_layers: layer_count as u32,
            },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format,
            usage: wgpu::TextureUsages::RENDER_ATTACHMENT
                | wgpu::TextureUsages::TEXTURE_BINDING
                | wgpu::TextureUsages::COPY_SRC
                | wgpu::TextureUsages::COPY_DST,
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
            texture: texture.clone(),
            layers: (0..layer_count as u32).map(layer).collect(),
            all: texture.create_view(&wgpu::TextureViewDescriptor::default()),
        }
    }

    fn copy_layer(&self, encoder: &mut wgpu::CommandEncoder, from: u32, onto: (&Self, u32)) {
        let in_layer = |texture, layer| wgpu::TexelCopyTextureInfo {
            texture,
            mip_level: 0,
            origin: wgpu::Origin3d {
                z: layer,
                ..wgpu::Origin3d::ZERO
            },
            aspect: wgpu::TextureAspect::All,
        };
        let size = wgpu::Extent3d {
            width: self.resolution,
            height: self.resolution,
            depth_or_array_layers: 1,
        };
        encoder.copy_texture_to_texture(
            in_layer(&self.texture, from),
            in_layer(&onto.0.texture, onto.1),
            size,
        );
    }
}

/// Of a map without any caster.
pub const EMPTY: wgpu::LoadOp<f32> = wgpu::LoadOp::Clear(1.0);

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
    /// kind, onto what `base` leaves in the map.
    pub fn record(
        &self,
        encoder: &mut wgpu::CommandEncoder,
        depth: &wgpu::TextureView,
        characters: Option<&wgpu::TextureView>,
        base: wgpu::LoadOp<f32>,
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
            depth_stencil_attachment: Some(onto(base)),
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
            maps: ShadowMaps::new(gpu, DEPTH_LABEL, 256, DEPTH_FORMAT, MAX_SHADOW_CASCADES),
            characters: None,
            far_plants: None,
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
            self.maps = ShadowMaps::new(
                gpu,
                DEPTH_LABEL,
                resolution,
                DEPTH_FORMAT,
                MAX_SHADOW_CASCADES,
            );
        }
    }

    pub fn place_cascades(
        &mut self,
        gpu: &Gpu,
        camera: &Camera,
        to_sun: Vec3,
        environment: &EnvironmentSettings,
        has_plants: bool,
    ) -> ShadowCascades {
        let resolution = self.maps.resolution;
        let old = self.far_plants.take().filter(|_| has_plants);
        let old = old.filter(|plants| plants.maps.resolution == resolution);
        self.far_plants = old.or_else(|| {
            has_plants.then(|| FarPlants {
                maps: ShadowMaps::new(
                    gpu,
                    "far shadows of plants",
                    resolution,
                    DEPTH_FORMAT,
                    MAX_SHADOW_CASCADES - FIRST_FAR_CASCADE,
                ),
                places: KeptPlaces::default(),
                frame: 0,
            })
        });
        let kept = self.far_plants.as_mut().map(|plants| {
            plants.frame += 1;
            (&mut plants.places, plants.frame)
        });
        ShadowCascades::new(camera, to_sun, environment, resolution, kept)
    }

    /// Makes room to tell the casters of the characters apart, or gives it back.
    pub fn set_marks_characters(&mut self, gpu: &Gpu, marks: bool) {
        let resolution = self.maps.resolution;
        let old = self.characters.take().filter(|_| marks);
        let old = old.filter(|maps| maps.resolution == resolution);
        self.characters = old.or_else(|| {
            marks.then(|| {
                ShadowMaps::new(
                    gpu,
                    "sun shadow characters",
                    resolution,
                    CHARACTER_FORMAT,
                    MAX_SHADOW_CASCADES,
                )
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
            let casters = &self.casters;
            let fill = |encoder: &mut _,
                        onto: &_,
                        characters: Option<&_>,
                        base,
                        list: &dyn Fn(CasterKind) -> DrawList| {
                casters.record(
                    encoder,
                    onto,
                    characters,
                    base,
                    |pass, pipeline, casters| {
                        let list = list(casters);
                        let is_kept = matches!(list, DrawList::FarPlants { .. });
                        let constants = ShadowPushConstants {
                            light_view_proj: columns(view_projection),
                            holds_plants_still: is_kept.into(),
                            padding0: [0; 3],
                        };
                        geometry.set_on(pass);
                        shared.set_for_drawing(pass, pipeline);
                        pass.set_immediates(0, bytemuck::bytes_of(&constants));
                        culling.draw(pass, list);
                    },
                );
            };
            let others = |casters| DrawList::SunShadow { cascade, casters };
            let kept = (cascade as usize).checked_sub(FIRST_FAR_CASCADE);
            let Some((plants, kept)) = self.far_plants.as_ref().zip(kept) else {
                fill(encoder, map, characters, EMPTY, &others);
                continue;
            };
            if cascades.draws_far_plants[cascade as usize] {
                let of_plants = |casters| DrawList::FarPlants { cascade, casters };
                fill(encoder, &plants.maps.layers[kept], None, EMPTY, &of_plants);
            }
            plants
                .maps
                .copy_layer(encoder, kept as u32, (&self.maps, cascade));
            fill(encoder, map, characters, wgpu::LoadOp::Load, &others);
        }
    }
}

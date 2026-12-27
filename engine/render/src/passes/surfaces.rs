//! The opaque surfaces and the sky behind them. The depth comes first, so that the light is worked out only for the
//! surface that a pixel shows.

use plana_core::error::Result;
use plana_platform::files::Files;
use plana_rhi::wgpu;
use plana_rhi::{Gpu, RenderPipeline, RenderRecipe, ShaderEntry, TargetTexture};

use super::culling::Culling;
use super::{SharedGroups, color_attachment};
use crate::draw_lists::{DrawList, Moment, SurfaceKind};
use crate::geometry::Geometry;
use crate::gpu_types::{
    GpuInstanceData, PASS_FLAG_APPLY_FOG, PASS_FLAG_NO_SCENE_DEPTH,
    PASS_FLAG_NO_SCREEN_SPACE_TEXTURES, PbrPushConstants, SkyboxPushConstants,
};
use crate::instances::{Instances, SingleDraw};
use crate::surface_pipelines::{
    DEPTH_FORMAT, HDR_FORMAT, LIT_TARGETS, NORMAL_ROUGHNESS_FORMAT, REACTIVE_FORMAT,
    SidedPipelines, SurfacePipelines, SurfaceShaders, SurfaceUse, VELOCITY_FORMAT, depth_state,
};

/// The images of the main view that the surfaces are drawn into.
pub struct SurfaceTargets {
    pub color: TargetTexture,
    pub velocity: TargetTexture,
    pub depth: TargetTexture,
    pub normal_roughness: TargetTexture,
    /// Of the surfaces in `normal_roughness` once glass is among them.
    pub reflector_depth: Option<TargetTexture>,
    pub reactive: TargetTexture,
    /// The surfaces and the sky without what is transparent, for surface code that looks through itself.
    pub behind: TargetTexture,
}

impl SurfaceTargets {
    pub fn new(gpu: &Gpu, size: (u32, u32)) -> Self {
        Self {
            color: gpu.target("hdr color", size, HDR_FORMAT),
            velocity: gpu.target("velocity", size, VELOCITY_FORMAT),
            depth: gpu.target("depth", size, DEPTH_FORMAT),
            normal_roughness: gpu.target("normal and roughness", size, NORMAL_ROUGHNESS_FORMAT),
            reflector_depth: None,
            reactive: gpu.target("reactive", size, REACTIVE_FORMAT),
            behind: gpu.target("scene behind", size, HDR_FORMAT),
        }
    }
}

pub struct Surfaces {
    shaders: SurfaceShaders,
    /// Depth of surfaces without holes.
    solid_depth: SidedPipelines,
    sky: RenderPipeline,
}

/// What the passes over the surfaces of the main view draw.
pub struct SurfaceDraws<'a> {
    pub geometry: &'a Geometry,
    pub culling: &'a Culling,
    pub instances: &'a Instances,
    /// Nothing is listed late without occlusion culling.
    pub has_late: bool,
}

impl Surfaces {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        let shaders = SurfaceShaders::new(gpu)?;
        let solid_depth = RenderRecipe {
            fragment: None,
            ..SurfaceUse::Depth.recipe(&"PbrLit".into())
        };
        Ok(Self {
            shaders,
            solid_depth: SidedPipelines::new(gpu, &solid_depth)?,
            sky: gpu.render_pipeline(&RenderRecipe {
                vertex: ShaderEntry::new("Fullscreen", "FarVertexMain"),
                targets: &LIT_TARGETS,
                depth: Some(depth_state(false)),
                ..RenderRecipe::fullscreen("Skybox", "FragmentMain")
            })?,
        })
    }

    /// Reads all that passes share.
    pub fn lit_pipeline(&self) -> &RenderPipeline {
        self.shaders.ordinary.get(SurfaceUse::Lit).get(false)
    }

    /// Builds the surface code that these draws name.
    pub fn prepare(&mut self, gpu: &Gpu, files: &dyn Files, instances: &Instances) {
        for path in instances
            .singles
            .iter()
            .filter_map(|draw| draw.custom_shader.as_ref())
        {
            self.shaders.prepare(gpu, files, path);
        }
    }

    pub fn record_depth(
        &self,
        encoder: &mut wgpu::CommandEncoder,
        shared: &SharedGroups,
        draws: &SurfaceDraws<'_>,
        targets: &SurfaceTargets,
        moment: Moment,
    ) {
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("depth"),
            depth_stencil_attachment: Some(wgpu::RenderPassDepthStencilAttachment {
                view: &targets.depth.view,
                depth_ops: Some(wgpu::Operations {
                    load: match moment {
                        Moment::Early => wgpu::LoadOp::Clear(1.0),
                        Moment::Late => wgpu::LoadOp::Load,
                    },
                    store: wgpu::StoreOp::Store,
                }),
                stencil_ops: Some(wgpu::Operations {
                    load: match moment {
                        Moment::Early => wgpu::LoadOp::Clear(0),
                        Moment::Late => wgpu::LoadOp::Load,
                    },
                    store: wgpu::StoreOp::Store,
                }),
            }),
            ..Default::default()
        });
        draws.geometry.set_on(&mut pass);
        let constants = PbrPushConstants {
            pass_flags: PASS_FLAG_NO_SCENE_DEPTH,
            ..Default::default()
        };
        draws.draw_kinds(&mut pass, shared, &constants, &[moment], |kind| {
            let pipelines = if kind.cut_out {
                self.shaders.ordinary.get(SurfaceUse::Depth)
            } else {
                &self.solid_depth
            };
            pipelines.get(kind.double_sided)
        });
        if moment == Moment::Late {
            return;
        }
        for draw in draws.instances.custom_opaque() {
            let pipeline = self.pipeline_of(draw, SurfaceUse::Depth);
            draws.draw_single(&mut pass, shared, pipeline, draw, constants);
        }
    }

    /// Behind the depth of the same surfaces.
    pub fn record_normal_roughness(
        &self,
        encoder: &mut wgpu::CommandEncoder,
        shared: &SharedGroups,
        draws: &SurfaceDraws<'_>,
        targets: &SurfaceTargets,
    ) {
        /// Up, and fully rough.
        const NOTHING: wgpu::Color = wgpu::Color {
            r: 0.0,
            g: 1.0,
            b: 0.0,
            a: 1.0,
        };
        let image = &targets.normal_roughness.view;
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("normal and roughness"),
            color_attachments: &[Some(color_attachment(image, Some(NOTHING)))],
            depth_stencil_attachment: Some(targets.depth_to_test()),
            ..Default::default()
        });
        draws.geometry.set_on(&mut pass);
        let constants = PbrPushConstants {
            pass_flags: PASS_FLAG_NO_SCENE_DEPTH,
            ..Default::default()
        };
        draws.draw_kinds(&mut pass, shared, &constants, draws.moments(), |kind| {
            let pipelines = self.shaders.ordinary.get(SurfaceUse::NormalRoughness);
            pipelines.get(kind.double_sided)
        });
        for draw in draws.instances.custom_opaque() {
            let pipeline = self.pipeline_of(draw, SurfaceUse::NormalRoughness);
            draws.draw_single(&mut pass, shared, pipeline, draw, constants);
        }
    }

    /// Puts the front panes of glass over the surfaces of `record_normal_roughness`, for reflections.
    pub fn record_glass_normal_roughness(
        &self,
        encoder: &mut wgpu::CommandEncoder,
        shared: &SharedGroups,
        draws: &SurfaceDraws<'_>,
        targets: &SurfaceTargets,
        depth: &TargetTexture,
        glass: &[&SingleDraw],
    ) {
        encoder.copy_texture_to_texture(
            targets.depth.texture.as_image_copy(),
            depth.texture.as_image_copy(),
            depth.texture.size(),
        );
        let image = &targets.normal_roughness.view;
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("normal and roughness of glass"),
            color_attachments: &[Some(color_attachment(image, None))],
            depth_stencil_attachment: Some(wgpu::RenderPassDepthStencilAttachment {
                view: &depth.view,
                depth_ops: Some(wgpu::Operations {
                    load: wgpu::LoadOp::Load,
                    store: wgpu::StoreOp::Store,
                }),
                stencil_ops: None,
            }),
            ..Default::default()
        });
        draws.geometry.set_on(&mut pass);
        let constants = PbrPushConstants {
            pass_flags: PASS_FLAG_NO_SCENE_DEPTH,
            ..Default::default()
        };
        for draw in glass {
            let pipeline = self.pipeline_of(draw, SurfaceUse::GlassNormalRoughness);
            draws.draw_single(&mut pass, shared, pipeline, draw, constants);
        }
    }

    pub fn record_lit(
        &self,
        encoder: &mut wgpu::CommandEncoder,
        shared: &SharedGroups,
        draws: &SurfaceDraws<'_>,
        targets: &SurfaceTargets,
    ) {
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("surfaces and sky"),
            color_attachments: &[
                Some(color_attachment(
                    &targets.color.view,
                    Some(wgpu::Color::BLACK),
                )),
                Some(color_attachment(
                    &targets.velocity.view,
                    Some(wgpu::Color::TRANSPARENT),
                )),
            ],
            depth_stencil_attachment: Some(targets.depth_to_test()),
            ..Default::default()
        });
        draws.geometry.set_on(&mut pass);
        let constants = PbrPushConstants::default();
        draws.draw_kinds(&mut pass, shared, &constants, draws.moments(), |kind| {
            let pipelines = self.shaders.ordinary.get(SurfaceUse::lit(kind.toon));
            pipelines.get(kind.double_sided)
        });
        for draw in draws.instances.custom_opaque() {
            let pipeline = self.pipeline_of(draw, SurfaceUse::lit(draw.is_toon));
            draws.draw_single(&mut pass, shared, pipeline, draw, constants);
        }

        shared.set_for_drawing(&mut pass, &self.sky);
        let constants = SkyboxPushConstants { shows_sun_disc: 1 };
        pass.set_immediates(0, bytemuck::bytes_of(&constants));
        pass.draw(0..3, 0..1);
    }

    /// Draws the transparent surfaces that follow each other without anything else between them, in this order.
    pub fn record_transparent(
        &self,
        encoder: &mut wgpu::CommandEncoder,
        shared: &SharedGroups,
        draws: &SurfaceDraws<'_>,
        targets: &SurfaceTargets,
        run: &[&SingleDraw],
    ) {
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("transparent surfaces"),
            color_attachments: &[
                Some(color_attachment(&targets.color.view, None)),
                Some(color_attachment(&targets.reactive.view, None)),
            ],
            depth_stencil_attachment: Some(targets.depth_to_test()),
            ..Default::default()
        });
        draws.geometry.set_on(&mut pass);
        let constants = PbrPushConstants {
            pass_flags: PASS_FLAG_NO_SCREEN_SPACE_TEXTURES | PASS_FLAG_APPLY_FOG,
            ..Default::default()
        };
        for draw in run {
            let pipeline = self.pipeline_of(draw, SurfaceUse::Transparent);
            draws.draw_single(&mut pass, shared, pipeline, draw, constants);
        }
    }

    fn pipeline_of(&self, draw: &SingleDraw, wanted: SurfaceUse) -> &RenderPipeline {
        let pipelines: &SurfacePipelines = self.shaders.find(draw.custom_shader.as_deref());
        pipelines.get(wanted).get(draw.is_double_sided)
    }
}

impl SurfaceTargets {
    pub fn prepare_reflector_depth(&mut self, gpu: &Gpu, size: (u32, u32)) {
        self.reflector_depth
            .get_or_insert_with(|| gpu.target("reflector depth", size, DEPTH_FORMAT));
    }

    /// Not written, so the shaders may read it at the same time.
    pub fn depth_to_test(&self) -> wgpu::RenderPassDepthStencilAttachment<'_> {
        wgpu::RenderPassDepthStencilAttachment {
            view: &self.depth.view,
            depth_ops: None,
            stencil_ops: None,
        }
    }

    /// Before the first surface of a frame that lets others shine through.
    pub fn clear_reactive(&self, encoder: &mut wgpu::CommandEncoder) {
        let nothing = Some(wgpu::Color::TRANSPARENT);
        encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            color_attachments: &[Some(color_attachment(&self.reactive.view, nothing))],
            ..Default::default()
        });
    }

    /// For the surface code that looks through itself.
    pub fn copy_behind(&self, encoder: &mut wgpu::CommandEncoder) {
        encoder.copy_texture_to_texture(
            self.color.texture.as_image_copy(),
            self.behind.texture.as_image_copy(),
            self.color.texture.size(),
        );
    }
}

impl SurfaceDraws<'_> {
    fn moments(&self) -> &'static [Moment] {
        if self.has_late {
            &[Moment::Early, Moment::Late]
        } else {
            &[Moment::Early]
        }
    }

    fn draw_kinds<'p>(
        &self,
        pass: &mut wgpu::RenderPass<'_>,
        shared: &SharedGroups,
        constants: &PbrPushConstants,
        moments: &[Moment],
        pipeline: impl Fn(SurfaceKind) -> &'p RenderPipeline,
    ) {
        for (kind, present) in SurfaceKind::all().zip(self.instances.has_kind) {
            if present {
                shared.set_for_drawing(pass, pipeline(kind));
                pass.set_immediates(0, bytemuck::bytes_of(constants));
                for moment in moments {
                    self.culling.draw(pass, DrawList::Surfaces(kind, *moment));
                }
            }
        }
    }

    pub fn draw_list(
        &self,
        pass: &mut wgpu::RenderPass<'_>,
        shared: &SharedGroups,
        pipeline: &RenderPipeline,
        constants: &PbrPushConstants,
        list: DrawList,
    ) {
        self.geometry.set_on(pass);
        shared.set_for_drawing(pass, pipeline);
        pass.set_immediates(0, bytemuck::bytes_of(constants));
        self.culling.draw(pass, list);
    }

    pub fn draw_single(
        &self,
        pass: &mut wgpu::RenderPass<'_>,
        shared: &SharedGroups,
        pipeline: &RenderPipeline,
        draw: &SingleDraw,
        constants: PbrPushConstants,
    ) {
        let constants = PbrPushConstants {
            explicit_instance_index: draw.instance,
            use_explicit_instance: 1,
            ..constants
        };
        let instance: &GpuInstanceData = &self.instances.data[draw.instance as usize];
        shared.set_for_drawing(pass, pipeline);
        pass.set_immediates(0, bytemuck::bytes_of(&constants));
        let indices = instance.first_index..instance.first_index + instance.index_count;
        pass.draw_indexed(indices, instance.base_vertex, 0..instance.copy_count);
    }
}

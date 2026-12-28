//! The opaque surfaces and the sky behind them. The depth comes first, so that the light is worked out only for the
//! surface that a pixel shows.

use std::sync::Arc;

use plana_core::error::Result;
use plana_core::files::Files;
use plana_rhi::wgpu;
use plana_rhi::{Gpu, RenderPipeline, RenderRecipe, ShaderEntry, ShaderName, TargetTexture};

use super::culling::Culling;
use super::{GroupsOfPass, SharedGroups, color_attachment};
use crate::background::finish;
use crate::draw_lists::{DrawList, Moment, SurfaceKind};
use crate::geometry::Geometry;
use crate::gpu_types::{
    GpuInstanceData, PASS_FLAG_APPLY_FOG, PASS_FLAG_NO_SCENE_DEPTH,
    PASS_FLAG_NO_SCREEN_SPACE_TEXTURES, PASS_FLAG_WIREFRAME, PbrPushConstants, SkyboxPushConstants,
};
use crate::instances::{Instances, SingleDraw};
use crate::settings::VisualizationMode;
use crate::surface_pipelines::{
    DEPTH_FORMAT, HDR_FORMAT, LIT_TARGETS, MadeCode, NORMAL_ROUGHNESS_FORMAT, REACTIVE_FORMAT,
    SidedPipelines, SurfaceCode, SurfaceShaders, SurfaceUse, VELOCITY_FORMAT, depth_state,
};

/// Defined for the surface code that shows single values instead of light.
pub const DEBUG_VIEWS: &str = "DEBUG_VIEWS";

/// The images of the main view that the surfaces are drawn into. Those in an `Option` are made when a frame first needs
/// them.
pub struct SurfaceTargets {
    pub color: TargetTexture,
    pub velocity: TargetTexture,
    pub depth: TargetTexture,
    pub normal_roughness: Option<TargetTexture>,
    /// Of the surfaces in `normal_roughness` when glass is among them.
    pub reflector_depth: Option<TargetTexture>,
    pub reactive: TargetTexture,
    /// The surfaces and the sky without what is transparent, for surface code that looks through itself.
    pub behind: Option<TargetTexture>,
}

impl SurfaceTargets {
    pub fn new(gpu: &Gpu, size: (u32, u32)) -> Self {
        Self {
            color: gpu.target("hdr color", size, HDR_FORMAT),
            velocity: gpu.target("velocity", size, VELOCITY_FORMAT),
            depth: gpu.target("depth", size, DEPTH_FORMAT),
            normal_roughness: None,
            reflector_depth: None,
            reactive: gpu.target("reactive", size, REACTIVE_FORMAT),
            behind: None,
        }
    }
}

pub struct Surfaces {
    shaders: SurfaceShaders,
    /// Made when a mode other than `Lit` is first shown.
    /// Made when a mode first asks for them. After a mistake in a shader the lit picture stays.
    debug_views: Option<Result<DebugViews>>,
    /// Depth of surfaces without holes.
    solid_depth: SidedPipelines,
    sky: RenderPipeline,
}

/// The surfaces in all modes but `Lit`.
struct DebugViews {
    shaders: SurfaceShaders,
    /// Drawn over the surfaces. Not every graphics card can draw them.
    edges: Option<RenderPipeline>,
}

impl DebugViews {
    fn new(gpu: &Gpu) -> Result<Self> {
        let define = Some(DEBUG_VIEWS);
        let shader = ShaderName {
            define,
            ..ShaderName::from("PbrLit")
        };
        let filled = SurfaceUse::Lit.recipe(&shader);
        let can_draw_edges = gpu
            .device
            .features()
            .contains(wgpu::Features::POLYGON_MODE_LINE);
        let edges = can_draw_edges.then(|| {
            gpu.render_pipeline(&RenderRecipe {
                primitive: wgpu::PrimitiveState {
                    polygon_mode: wgpu::PolygonMode::Line,
                    ..filled.primitive
                },
                depth: filled.depth.clone().map(|depth| wgpu::DepthStencilState {
                    // In front of the surface that they lie on.
                    bias: wgpu::DepthBiasState {
                        constant: -4,
                        slope_scale: -1.5,
                        clamp: 0.0,
                    },
                    ..depth
                }),
                ..filled
            })
        });
        Ok(Self {
            shaders: SurfaceShaders::new(gpu, define, Vec::new())?,
            edges: edges.transpose()?,
        })
    }
}

/// What the passes over the surfaces of the main view draw.
pub struct SurfaceDraws<'a> {
    pub geometry: &'a Geometry,
    pub culling: &'a Culling,
    pub instances: &'a Instances,
    /// Nothing is listed late without occlusion culling.
    pub has_late: bool,
    pub mode: VisualizationMode,
}

impl Surfaces {
    pub fn new(gpu: &Gpu, surface_code: Vec<SurfaceCode>) -> Result<Self> {
        let solid_depth = RenderRecipe {
            fragment: None,
            ..SurfaceUse::Depth.recipe(&"PbrLit".into())
        };
        // The surface shaders take a driver longest, so nothing goes before them.
        std::thread::scope(|scope| {
            let shaders = scope.spawn(|| SurfaceShaders::new(gpu, None, surface_code));
            Ok(Self {
                debug_views: None,
                solid_depth: SidedPipelines::new(gpu, &solid_depth)?,
                sky: gpu.render_pipeline(&RenderRecipe {
                    vertex: ShaderEntry::new("Fullscreen", "FarVertexMain"),
                    targets: &LIT_TARGETS,
                    depth: Some(depth_state(false)),
                    ..RenderRecipe::fullscreen("Skybox", "FragmentMain")
                })?,
                shaders: finish(shaders)?,
            })
        })
    }

    /// Reads all that passes share.
    pub fn lit_pipeline(&self) -> &RenderPipeline {
        self.shaders.ordinary.get(SurfaceUse::Lit).get(false)
    }

    /// Makes the pipelines of the surface code that these draws need. Returns whether all are ready, which they always
    /// are for whoever `waits`.
    pub fn prepare(
        &mut self,
        gpu: &Arc<Gpu>,
        files: &dyn Files,
        instances: &Instances,
        mode: VisualizationMode,
        waits: bool,
    ) -> bool {
        let paths = instances.singles.iter();
        let paths = paths.filter_map(|draw| draw.custom_shader.as_ref());
        let is_ready = self.shaders.prepare(gpu, files, paths.clone(), waits);
        if mode == VisualizationMode::Lit {
            return is_ready;
        }
        let debug_views = self.debug_views.get_or_insert_with(|| {
            DebugViews::new(gpu)
                .inspect_err(|error| log::error!("Debug views show the lit picture: {error}"))
        });
        let Ok(debug_views) = debug_views else {
            return is_ready;
        };
        debug_views.shaders.prepare(gpu, files, paths, waits) && is_ready
    }

    /// The same for surface code that something may show later on.
    pub fn prepare_code<'a>(
        &mut self,
        gpu: &Arc<Gpu>,
        files: &dyn Files,
        paths: impl Iterator<Item = &'a Arc<str>>,
    ) -> bool {
        self.shaders.prepare(gpu, files, paths, false)
    }

    fn made_debug_views(&self) -> Option<&DebugViews> {
        self.debug_views.as_ref()?.as_ref().ok()
    }

    /// The surface code in use, as its files are now.
    pub fn read_code_again(&self, files: &dyn Files) -> Vec<SurfaceCode> {
        self.shaders.read_code_again(files)
    }

    pub fn replace_code(&mut self, made: Vec<MadeCode>) {
        if let Some(Ok(debug_views)) = &mut self.debug_views {
            for (path, _) in &made {
                debug_views.shaders.forget_code(path);
            }
        }
        self.shaders.replace_code(made);
    }

    /// The content paths of the surface code in use.
    pub fn code_paths(&self) -> impl Iterator<Item = &str> {
        self.shaders.code_paths()
    }

    /// For what shows through hair.
    pub fn through_hair(&self, mode: VisualizationMode) -> &SidedPipelines {
        &self.colors(mode).through_hair
    }

    /// The code that gives surfaces their color.
    fn colors(&self, mode: VisualizationMode) -> &SurfaceShaders {
        match self.made_debug_views() {
            Some(views) if mode != VisualizationMode::Lit => &views.shaders,
            _ => &self.shaders,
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
        let mut groups = shared.for_pass();
        let constants = PbrPushConstants {
            pass_flags: PASS_FLAG_NO_SCENE_DEPTH,
            ..Default::default()
        };
        draws.draw_kinds(&mut pass, &mut groups, &constants, &[moment], |kind| {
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
            let pipeline = pipeline_of(&self.shaders, draw, SurfaceUse::Depth);
            draws.draw_single(&mut pass, &mut groups, pipeline, draw, constants);
        }
    }

    /// Behind the depth of the same surfaces.
    pub fn record_normal_roughness(
        &self,
        encoder: &mut wgpu::CommandEncoder,
        shared: &SharedGroups,
        draws: &SurfaceDraws<'_>,
        targets: &SurfaceTargets,
        image: &TargetTexture,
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
            color_attachments: &[Some(color_attachment(&image.view, Some(NOTHING)))],
            depth_stencil_attachment: Some(targets.depth_to_test()),
            ..Default::default()
        });
        draws.geometry.set_on(&mut pass);
        let mut groups = shared.for_pass();
        let constants = PbrPushConstants {
            pass_flags: PASS_FLAG_NO_SCENE_DEPTH,
            ..Default::default()
        };
        draws.draw_kinds(
            &mut pass,
            &mut groups,
            &constants,
            draws.moments(),
            |kind| {
                let pipelines = self.shaders.ordinary.get(SurfaceUse::NormalRoughness);
                pipelines.get(kind.double_sided)
            },
        );
        for draw in draws.instances.custom_opaque() {
            let pipeline = pipeline_of(&self.shaders, draw, SurfaceUse::NormalRoughness);
            draws.draw_single(&mut pass, &mut groups, pipeline, draw, constants);
        }
    }

    /// Puts the front panes of glass over the surfaces of `record_normal_roughness`, for reflections.
    pub fn record_glass_normal_roughness(
        &self,
        encoder: &mut wgpu::CommandEncoder,
        shared: &SharedGroups,
        draws: &SurfaceDraws<'_>,
        targets: &SurfaceTargets,
        image: &TargetTexture,
        depth: &TargetTexture,
        glass: &[&SingleDraw],
    ) {
        encoder.copy_texture_to_texture(
            targets.depth.texture.as_image_copy(),
            depth.texture.as_image_copy(),
            depth.texture.size(),
        );
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("normal and roughness of glass"),
            color_attachments: &[Some(color_attachment(&image.view, None))],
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
        let mut groups = shared.for_pass();
        let constants = PbrPushConstants {
            pass_flags: PASS_FLAG_NO_SCENE_DEPTH,
            ..Default::default()
        };
        for draw in glass {
            let pipeline = pipeline_of(&self.shaders, draw, SurfaceUse::GlassNormalRoughness);
            draws.draw_single(&mut pass, &mut groups, pipeline, draw, constants);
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
        let mut groups = shared.for_pass();
        let constants = PbrPushConstants::default();
        let shaders = self.colors(draws.mode);
        draws.draw_kinds(
            &mut pass,
            &mut groups,
            &constants,
            draws.moments(),
            |kind| {
                let pipelines = shaders.ordinary.get(SurfaceUse::lit(kind.toon));
                pipelines.get(kind.double_sided)
            },
        );
        for draw in draws.instances.custom_opaque() {
            let pipeline = pipeline_of(shaders, draw, SurfaceUse::lit(draw.is_toon));
            draws.draw_single(&mut pass, &mut groups, pipeline, draw, constants);
        }
        let edges = self
            .made_debug_views()
            .and_then(|views| views.edges.as_ref());
        if let Some(edges) = edges.filter(|_| draws.mode == VisualizationMode::Wireframe) {
            let constants = PbrPushConstants {
                pass_flags: PASS_FLAG_WIREFRAME,
                ..Default::default()
            };
            draws.draw_kinds(&mut pass, &mut groups, &constants, draws.moments(), |_| {
                edges
            });
        }

        self.draw_sky(&mut pass, shared, true);
    }

    /// Behind the surfaces that are already in the pass.
    pub fn draw_sky(
        &self,
        pass: &mut wgpu::RenderPass<'_>,
        shared: &SharedGroups,
        shows_sun_disc: bool,
    ) {
        shared.set_for_drawing(pass, &self.sky);
        let constants = SkyboxPushConstants {
            shows_sun_disc: u32::from(shows_sun_disc),
        };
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
        let mut groups = shared.for_pass();
        let constants = PbrPushConstants {
            pass_flags: PASS_FLAG_NO_SCREEN_SPACE_TEXTURES | PASS_FLAG_APPLY_FOG,
            ..Default::default()
        };
        let shaders = self.colors(draws.mode);
        for draw in run {
            let pipeline = pipeline_of(shaders, draw, SurfaceUse::Transparent);
            draws.draw_single(&mut pass, &mut groups, pipeline, draw, constants);
        }
    }
}

fn pipeline_of<'a>(
    shaders: &'a SurfaceShaders,
    draw: &SingleDraw,
    wanted: SurfaceUse,
) -> &'a RenderPipeline {
    let pipelines = shaders.find(draw.custom_shader.as_deref());
    pipelines.get(wanted).get(draw.is_double_sided)
}

impl SurfaceTargets {
    pub fn prepare_reflector_depth(&mut self, gpu: &Gpu, size: (u32, u32)) {
        self.reflector_depth
            .get_or_insert_with(|| gpu.target("reflector depth", size, DEPTH_FORMAT));
    }

    pub fn prepare_normal_roughness(&mut self, gpu: &Gpu, size: (u32, u32)) {
        self.normal_roughness.get_or_insert_with(|| {
            gpu.target("normal and roughness", size, NORMAL_ROUGHNESS_FORMAT)
        });
    }

    pub fn prepare_behind(&mut self, gpu: &Gpu, size: (u32, u32)) {
        self.behind
            .get_or_insert_with(|| gpu.target("scene behind", size, HDR_FORMAT));
    }

    /// Not written, so the shaders may read it at the same time.
    pub fn depth_to_test(&self) -> wgpu::RenderPassDepthStencilAttachment<'_> {
        wgpu::RenderPassDepthStencilAttachment {
            view: &self.depth.view,
            depth_ops: None,
            stencil_ops: None,
        }
    }

    /// For the surface code that looks through itself.
    pub fn copy_behind(&self, encoder: &mut wgpu::CommandEncoder, behind: &TargetTexture) {
        encoder.copy_texture_to_texture(
            self.color.texture.as_image_copy(),
            behind.texture.as_image_copy(),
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
        groups: &mut GroupsOfPass<'_>,
        constants: &PbrPushConstants,
        moments: &[Moment],
        pipeline: impl Fn(SurfaceKind) -> &'p RenderPipeline,
    ) {
        for (kind, present) in SurfaceKind::all().zip(self.instances.has_kind) {
            if present {
                groups.set_for_drawing(pass, pipeline(kind));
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
        groups: &mut GroupsOfPass<'_>,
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
        groups.set_for_drawing(pass, pipeline);
        pass.set_immediates(0, bytemuck::bytes_of(&constants));
        let indices = instance.first_index..instance.first_index + instance.index_count;
        pass.draw_indexed(indices, instance.base_vertex, 0..instance.copy_count);
    }
}

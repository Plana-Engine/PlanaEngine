//! The opaque surfaces and the sky behind them. The depth comes first, so that the light is worked out only for the
//! surface that a pixel shows.

use plana_core::error::Result;
use plana_rhi::wgpu;
use plana_rhi::{Gpu, RenderPipeline, RenderRecipe, ShaderEntry, TargetTexture};
use wgpu::{CompareFunction, Face, TextureFormat};

use super::culling::Culling;
use super::{SharedGroups, color_attachment};
use crate::draw_lists::{DrawList, SurfaceKind};
use crate::geometry::{Geometry, SURFACE_VERTICES};
use crate::gpu_types::{PASS_FLAG_NO_SCENE_DEPTH, PbrPushConstants, SkyboxPushConstants};
use crate::settings::VisualizationMode;

pub const HDR_FORMAT: TextureFormat = TextureFormat::Rgba16Float;
const VELOCITY_FORMAT: TextureFormat = TextureFormat::Rg16Float;
const DEPTH_FORMAT: TextureFormat = TextureFormat::Depth32FloatStencil8;

/// The images of the main view that the surfaces are drawn into.
pub struct SurfaceTargets {
    pub color: TargetTexture,
    pub velocity: TargetTexture,
    pub depth: TargetTexture,
}

impl SurfaceTargets {
    pub fn new(gpu: &Gpu, size: (u32, u32)) -> Self {
        Self {
            color: gpu.target("hdr color", size, HDR_FORMAT),
            velocity: gpu.target("velocity", size, VELOCITY_FORMAT),
            depth: gpu.target("depth", size, DEPTH_FORMAT),
        }
    }
}

/// By `SurfaceKind::index`.
type PipelinesOfKinds = [RenderPipeline; SurfaceKind::COUNT];

pub struct Surfaces {
    depth: PipelinesOfKinds,
    lit: PipelinesOfKinds,
    /// As `lit`, for all modes but `Lit`. Made when the first of them is shown.
    debug_views: Option<PipelinesOfKinds>,
    sky: RenderPipeline,
}

pub fn depth_state(write: bool) -> wgpu::DepthStencilState {
    wgpu::DepthStencilState {
        format: DEPTH_FORMAT,
        depth_write_enabled: Some(write),
        depth_compare: Some(CompareFunction::LessEqual),
        stencil: wgpu::StencilState::default(),
        bias: wgpu::DepthBiasState::default(),
    }
}

fn pipelines_of_kinds(
    gpu: &Gpu,
    recipe: impl Fn(SurfaceKind) -> RenderRecipe<'static>,
) -> Result<PipelinesOfKinds> {
    let pipelines = SurfaceKind::all()
        .map(|kind| {
            gpu.render_pipeline(&RenderRecipe {
                vertex: ShaderEntry::new("PbrLit", "VertexMain"),
                vertex_buffers: &[Some(SURFACE_VERTICES)],
                primitive: wgpu::PrimitiveState {
                    cull_mode: (!kind.double_sided).then_some(Face::Back),
                    ..Default::default()
                },
                ..recipe(kind)
            })
        })
        .collect::<Result<Vec<_>>>()?;
    Ok(pipelines
        .try_into()
        .unwrap_or_else(|_| unreachable!("one for each kind")))
}

const LIT_TARGETS: [Option<wgpu::ColorTargetState>; 2] = {
    const fn target(format: TextureFormat) -> wgpu::ColorTargetState {
        wgpu::ColorTargetState {
            format,
            blend: None,
            write_mask: wgpu::ColorWrites::ALL,
        }
    }
    [Some(target(HDR_FORMAT)), Some(target(VELOCITY_FORMAT))]
};

fn lit_pipelines(gpu: &Gpu, define: Option<&'static str>) -> Result<PipelinesOfKinds> {
    pipelines_of_kinds(gpu, |kind| {
        let mut fragment = ShaderEntry::new(
            "PbrLit",
            if kind.toon {
                "FragmentMain"
            } else {
                "FragmentMainWithoutToon"
            },
        );
        fragment.shader.define = define;
        RenderRecipe {
            fragment: Some(fragment),
            targets: &LIT_TARGETS,
            depth: Some(depth_state(false)),
            ..RenderRecipe::fullscreen("PbrLit", "FragmentMain")
        }
    })
}

impl Surfaces {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        let surface = || RenderRecipe::fullscreen("PbrLit", "FragmentMain");
        Ok(Self {
            depth: pipelines_of_kinds(gpu, |kind| RenderRecipe {
                fragment: kind
                    .cut_out
                    .then(|| ShaderEntry::new("PbrLit", "FragmentMainDepthOnly")),
                depth: Some(depth_state(true)),
                ..surface()
            })?,
            lit: lit_pipelines(gpu, None)?,
            debug_views: None,
            sky: gpu.render_pipeline(&RenderRecipe {
                vertex: ShaderEntry::new("Fullscreen", "FarVertexMain"),
                targets: &LIT_TARGETS,
                depth: Some(depth_state(false)),
                ..RenderRecipe::fullscreen("Skybox", "FragmentMain")
            })?,
        })
    }

    /// Before the first frame in another mode than `Lit`.
    pub fn prepare(&mut self, gpu: &Gpu, mode: VisualizationMode) -> Result<()> {
        if mode != VisualizationMode::Lit && self.debug_views.is_none() {
            self.debug_views = Some(lit_pipelines(gpu, Some("DEBUG_VIEWS"))?);
        }
        Ok(())
    }

    /// Reads all that passes share.
    pub fn lit_pipeline(&self) -> &RenderPipeline {
        &self.lit[0]
    }

    pub fn record_depth(
        &self,
        encoder: &mut wgpu::CommandEncoder,
        shared: &SharedGroups,
        geometry: &Geometry,
        culling: &Culling,
        targets: &SurfaceTargets,
        has_kind: [bool; SurfaceKind::COUNT],
    ) {
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("depth"),
            depth_stencil_attachment: Some(wgpu::RenderPassDepthStencilAttachment {
                view: &targets.depth.view,
                depth_ops: Some(wgpu::Operations {
                    load: wgpu::LoadOp::Clear(1.0),
                    store: wgpu::StoreOp::Store,
                }),
                stencil_ops: Some(wgpu::Operations {
                    load: wgpu::LoadOp::Clear(0),
                    store: wgpu::StoreOp::Store,
                }),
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
            &self.depth,
            shared,
            culling,
            has_kind,
            &constants,
        );
    }

    pub fn record_lit(
        &self,
        encoder: &mut wgpu::CommandEncoder,
        shared: &SharedGroups,
        geometry: &Geometry,
        culling: &Culling,
        targets: &SurfaceTargets,
        has_kind: [bool; SurfaceKind::COUNT],
        mode: VisualizationMode,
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
            // Not written, so the shaders may read it at the same time.
            depth_stencil_attachment: Some(wgpu::RenderPassDepthStencilAttachment {
                view: &targets.depth.view,
                depth_ops: None,
                stencil_ops: None,
            }),
            ..Default::default()
        });
        geometry.set_on(&mut pass);
        let constants = PbrPushConstants::default();
        let pipelines = match &self.debug_views {
            Some(debug_views) if mode != VisualizationMode::Lit => debug_views,
            _ => &self.lit,
        };
        draw_kinds(&mut pass, pipelines, shared, culling, has_kind, &constants);

        shared.set_for_drawing(&mut pass, &self.sky);
        let constants = SkyboxPushConstants { shows_sun_disc: 1 };
        pass.set_immediates(0, bytemuck::bytes_of(&constants));
        pass.draw(0..3, 0..1);
    }
}

fn draw_kinds(
    pass: &mut wgpu::RenderPass<'_>,
    pipelines: &PipelinesOfKinds,
    shared: &SharedGroups,
    culling: &Culling,
    has_kind: [bool; SurfaceKind::COUNT],
    constants: &PbrPushConstants,
) {
    for ((kind, pipeline), present) in SurfaceKind::all().zip(pipelines).zip(has_kind) {
        if present {
            shared.set_for_drawing(pass, pipeline);
            pass.set_immediates(0, bytemuck::bytes_of(constants));
            culling.draw(pass, DrawList::Surfaces(kind));
        }
    }
}

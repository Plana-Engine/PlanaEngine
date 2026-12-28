//! What only toon characters are drawn into: the depth of their hair and face alone, the line around them, and the eyes
//! and brows that show through the hair.

use plana_core::error::Result;
use plana_rhi::wgpu;
use plana_rhi::{Gpu, RenderPipeline, RenderRecipe, ShaderEntry, TargetTexture};
use wgpu::{CompareFunction, Face, StencilOperation};

use super::surfaces::{SurfaceDraws, SurfaceTargets};
use super::{SharedGroups, color_attachment};
use crate::draw_lists::DrawList;
use crate::gpu_types::{
    PASS_FLAG_NO_SCENE_DEPTH, PASS_FLAG_NO_SCREEN_SPACE_TEXTURES, PASS_FLAG_SEE_THROUGH,
    PbrPushConstants,
};
use crate::instances::SingleDraw;
use crate::surface_pipelines::{HAIR_MARK, SidedPipelines, SurfaceUse, stencil};
use crate::toon::ToonPasses;

const OWN_DEPTH_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Depth32Float;

pub struct Toon {
    own_depth: RenderPipeline,
    hair_mark: RenderPipeline,
    outline: RenderPipeline,
}

/// Each is made when a frame first needs it.
#[derive(Default)]
pub struct ToonTargets {
    pub hair: Option<TargetTexture>,
    pub face: Option<TargetTexture>,
    pub lids: Option<TargetTexture>,
}

impl ToonTargets {
    pub fn prepare(&mut self, gpu: &Gpu, size: (u32, u32), passes: ToonPasses) {
        for (target, wanted, label) in [
            (&mut self.hair, passes.hair_depth, "toon hair depth"),
            (&mut self.face, passes.face_depth, "toon face depth"),
            (&mut self.lids, passes.lid_depth, "toon lid depth"),
        ] {
            if wanted && target.is_none() {
                *target = Some(gpu.target(label, size, OWN_DEPTH_FORMAT));
            }
        }
    }
}

fn depth_constants() -> PbrPushConstants {
    PbrPushConstants {
        pass_flags: PASS_FLAG_NO_SCENE_DEPTH,
        ..Default::default()
    }
}

impl Toon {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        let recipe = |wanted: SurfaceUse| wanted.recipe(&"PbrLit".into());
        let depth = recipe(SurfaceUse::Depth);
        let own_depth = depth.depth.clone().map(|state| wgpu::DepthStencilState {
            format: OWN_DEPTH_FORMAT,
            ..state
        });
        let hair_mark = depth.depth.clone().map(|state| wgpu::DepthStencilState {
            depth_write_enabled: Some(false),
            stencil: stencil(CompareFunction::Always, StencilOperation::Replace, 0xff),
            ..state
        });
        Ok(Self {
            own_depth: gpu.render_pipeline(&RenderRecipe {
                depth: own_depth,
                ..depth.clone()
            })?,
            hair_mark: gpu.render_pipeline(&RenderRecipe {
                depth: hair_mark,
                ..depth.clone()
            })?,
            outline: gpu.render_pipeline(&RenderRecipe {
                vertex: ShaderEntry::new("PbrLit", "OutlineVertexMain"),
                fragment: Some(ShaderEntry::new("PbrLit", "OutlineFragmentMain")),
                depth: depth.depth.clone(),
                primitive: wgpu::PrimitiveState {
                    cull_mode: Some(Face::Front),
                    ..Default::default()
                },
                ..recipe(SurfaceUse::Lit)
            })?,
        })
    }

    /// Behind the depth of all surfaces.
    pub fn record_depths(
        &self,
        encoder: &mut wgpu::CommandEncoder,
        shared: &SharedGroups,
        draws: &SurfaceDraws<'_>,
        surfaces: &SurfaceTargets,
        targets: &ToonTargets,
        passes: ToonPasses,
    ) {
        if passes.eyes_through_hair {
            let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
                label: Some("mark the hair"),
                depth_stencil_attachment: Some(wgpu::RenderPassDepthStencilAttachment {
                    view: &surfaces.depth.view,
                    depth_ops: None,
                    stencil_ops: Some(wgpu::Operations {
                        load: wgpu::LoadOp::Clear(0),
                        store: wgpu::StoreOp::Store,
                    }),
                }),
                ..Default::default()
            });
            pass.set_stencil_reference(HAIR_MARK);
            draws.draw_list(
                &mut pass,
                shared,
                &self.hair_mark,
                &depth_constants(),
                DrawList::ToonHair,
            );
        }
        if let Some(hair) = targets.hair.as_ref().filter(|_| passes.hair_depth) {
            let mut pass = begin_own_depth(encoder, hair);
            draws.draw_list(
                &mut pass,
                shared,
                &self.own_depth,
                &depth_constants(),
                DrawList::ToonHair,
            );
        }
        let is_face: fn(&SingleDraw) -> bool = |draw| draw.is_face_part;
        let covers_eyes: fn(&SingleDraw) -> bool = |draw| draw.covers_eyes;
        for (target, wanted, belongs) in [
            (&targets.face, passes.face_depth, is_face),
            (&targets.lids, passes.lid_depth, covers_eyes),
        ] {
            let Some(target) = target.as_ref().filter(|_| wanted) else {
                continue;
            };
            let mut pass = begin_own_depth(encoder, target);
            draws.geometry.set_on(&mut pass);
            let mut groups = shared.for_pass();
            let singles = draws.instances.singles.iter();
            for draw in singles.filter(|draw| belongs(draw)) {
                draws.draw_single(
                    &mut pass,
                    &mut groups,
                    &self.own_depth,
                    draw,
                    depth_constants(),
                );
            }
        }
    }

    pub fn record_outline(
        &self,
        encoder: &mut wgpu::CommandEncoder,
        shared: &SharedGroups,
        draws: &SurfaceDraws<'_>,
        surfaces: &SurfaceTargets,
    ) {
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("toon outline"),
            color_attachments: &[
                Some(color_attachment(&surfaces.color.view, None)),
                Some(color_attachment(&surfaces.velocity.view, None)),
            ],
            depth_stencil_attachment: Some(wgpu::RenderPassDepthStencilAttachment {
                view: &surfaces.depth.view,
                depth_ops: Some(wgpu::Operations {
                    load: wgpu::LoadOp::Load,
                    store: wgpu::StoreOp::Store,
                }),
                stencil_ops: None,
            }),
            ..Default::default()
        });
        draws.draw_list(
            &mut pass,
            shared,
            &self.outline,
            &depth_constants(),
            DrawList::ToonOutline,
        );
    }
}

/// Eyes and brows, faintly, where hair lies over them, with `Surfaces::through_hair`. `SurfaceTargets::reactive` has to be cleared before.
pub fn record_eyes_through_hair(
    encoder: &mut wgpu::CommandEncoder,
    shared: &SharedGroups,
    draws: &SurfaceDraws<'_>,
    surfaces: &SurfaceTargets,
    pipelines: &SidedPipelines,
) {
    let mut shown: Vec<_> = draws
        .instances
        .singles
        .iter()
        .filter(|draw| draw.opacity_through_hair > 0.0)
        .collect();
    shown.sort_by(|a, b| b.distance_squared.total_cmp(&a.distance_squared));
    let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
        label: Some("eyes through hair"),
        color_attachments: &[
            Some(color_attachment(&surfaces.color.view, None)),
            Some(color_attachment(&surfaces.reactive.view, None)),
        ],
        depth_stencil_attachment: Some(surfaces.depth_to_test()),
        ..Default::default()
    });
    pass.set_stencil_reference(HAIR_MARK);
    draws.geometry.set_on(&mut pass);
    let mut groups = shared.for_pass();
    for draw in shown {
        let constants = PbrPushConstants {
            pass_flags: PASS_FLAG_SEE_THROUGH
                | PASS_FLAG_NO_SCENE_DEPTH
                | PASS_FLAG_NO_SCREEN_SPACE_TEXTURES,
            pass_alpha_scale: draw.opacity_through_hair.min(1.0),
            ..Default::default()
        };
        let pipeline = pipelines.get(draw.is_double_sided);
        draws.draw_single(&mut pass, &mut groups, pipeline, draw, constants);
    }
}

fn begin_own_depth<'a>(
    encoder: &'a mut wgpu::CommandEncoder,
    target: &TargetTexture,
) -> wgpu::RenderPass<'a> {
    encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
        label: Some("toon depth"),
        depth_stencil_attachment: Some(wgpu::RenderPassDepthStencilAttachment {
            view: &target.view,
            depth_ops: Some(wgpu::Operations {
                load: wgpu::LoadOp::Clear(1.0),
                store: wgpu::StoreOp::Store,
            }),
            stencil_ops: None,
        }),
        ..Default::default()
    })
}

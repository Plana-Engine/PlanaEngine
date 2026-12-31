//! Draws one frame, in the order of `Frame::draw`: first what the scene has is gathered and shared with all shaders,
//! then the passes of each step are recorded.

mod content;
mod cull_views;
mod picture;
mod shadows;
mod shared;
mod targets;

use std::sync::Arc;

use plana_asset::asset_manager::AssetManager;
use plana_core::error::Result;
use plana_core::sections;
use plana_rhi::wgpu;
use plana_rhi::{Gpu, GpuTimer, StorageBuffer};

use self::content::FrameContent;
pub(crate) use self::targets::Targets;
use crate::assets::GpuAssets;
use crate::globals::FrameView;
use crate::gpu_types::{GpuInstanceData, GpuSceneGlobals};
use crate::light_buffers::LightBuffers;
use crate::pass_set::WorldPasses;
use crate::passes::culling::Culling;
use crate::passes::probe_gi::ProbesFirst;
use crate::passes::surfaces::SurfaceDraws;
use crate::passes::ui_overlay::UiOverlay;
use crate::scene::RenderScene;
use crate::settled_light::SettledLight;
use crate::ui_textures::UiTextures;
use crate::wind::BlowingWind;

/// How much there was to do in a frame.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct FrameCounts {
    pub instances: u32,
    /// Of the main view, before what cannot be seen is left out.
    pub triangles: u64,
    /// Surfaces that cannot be drawn together with others: transparent ones, eyes and brows, and surface code of games.
    pub single_draws: u32,
    pub local_lights: u32,
    /// The views of local lights that shadows are drawn for.
    pub local_shadows: u32,
    pub light_beams: u32,
    /// Of meshes that stand in the scene many times, those near enough to be seen.
    pub mesh_copies: u32,
    /// Moved by bones and morph targets.
    pub deformed_vertices: u32,
    /// Structures for rays, without those that only follow a new pose.
    pub built_ray_meshes: u32,
}

/// What becomes of a frame.
#[derive(Clone, Copy, PartialEq, Eq)]
pub enum FramePurpose {
    Shown,
    /// Brings a later picture closer to its finished look.
    Settling,
    /// The same once more, right after a frame of the same scene.
    Repeating,
    /// Does so only for what light probes know, without drawing a picture.
    Light,
}

/// Buffers that are written anew for each frame.
pub struct FrameBuffers {
    pub globals: StorageBuffer<GpuSceneGlobals>,
    pub instances: StorageBuffer<GpuInstanceData>,
}

/// A frame that is being recorded.
pub struct Frame<'a> {
    pub gpu: &'a Arc<Gpu>,
    pub scene: &'a RenderScene,
    pub manager: &'a AssetManager,
    pub view: FrameView,
    /// None before it to go on from.
    pub is_first: bool,
    pub world: &'a mut WorldPasses,
    pub ui_overlay: &'a mut UiOverlay,
    pub ui_textures: &'a mut UiTextures,
    pub assets: &'a mut GpuAssets,
    pub buffers: &'a mut FrameBuffers,
    pub light_buffers: &'a mut LightBuffers,
    pub targets: &'a mut Targets,
    pub timer: &'a mut GpuTimer,
    pub wind: &'a mut BlowingWind,
    pub settled_light: &'a mut SettledLight,
    pub encoder: wgpu::CommandEncoder,
    /// Run before those of the encoder.
    pub commands: Vec<wgpu::CommandBuffer>,
}

pub struct DrawnFrame {
    pub commands: Option<wgpu::SubmissionIndex>,
    pub counts: FrameCounts,
    /// The scene was drawn, so the next frame can go on from it.
    pub shows_scene: bool,
    /// Some surface code draws nothing of its own yet.
    pub waits_for_surface_code: bool,
}

/// Borrows only these parts of a frame, so that its encoder is free.
fn surface_draws<'a>(
    assets: &'a GpuAssets,
    culling: &'a Culling,
    content: &'a FrameContent,
    scene: &RenderScene,
) -> SurfaceDraws<'a> {
    SurfaceDraws {
        geometry: &assets.geometry,
        culling,
        instances: &content.instances,
        has_late: content.culls_hidden,
        mode: scene.post_process.visualization_mode,
    }
}

impl Frame<'_> {
    pub fn draw(mut self, purpose: FramePurpose) -> Result<DrawnFrame> {
        let ui_hides_scene = self
            .scene
            .ui
            .hides_scene(|texture| self.ui_textures.is_opaque(texture));
        let shows_scene = purpose != FramePurpose::Light && !ui_hides_scene;
        let settles = purpose != FramePurpose::Shown;
        let content = sections::time("render.gather", || self.gather(settles))?;
        let settles_light = match purpose {
            FramePurpose::Shown => false,
            FramePurpose::Settling | FramePurpose::Repeating => content.has_gi(),
            FramePurpose::Light => true,
        };
        if settles_light
            && self.settled_light.frames == 0
            && let Some(rays) = &mut self.world.rays
        {
            // The picture must not depend on where the probes were before, nor on what they saw there.
            rays.probe_gi.forget();
            let first = ProbesFirst::ReadBy(&content.instances.boxes);
            rays.probe_gi
                .place(self.gpu, &mut self.encoder, self.scene, first);
        }
        let mut shared = sections::time("render.share", || self.share(&content))?;
        self.lap("sky light");
        // Further pictures of the same scene find the shadow maps as they were, and rays do not read them. The shadows
        // around a captured reflection probe lie beside those of the view.
        let needs_shadows = shows_scene && purpose != FramePurpose::Repeating
            || self.world.reflection_probes.is_capturing();
        if needs_shadows || shows_scene {
            sections::time("render.culling", || self.record_culling(&content, &shared))?;
        }
        if needs_shadows {
            sections::time("render.shadows", || self.record_shadows(&content, &shared));
        }
        let built_ray_meshes =
            sections::time("render.rays", || self.record_rays(&content, &mut shared))?;
        self.lap("rays");
        sections::time("render.reflection_probes", || {
            self.record_reflection_probes(&content, &shared)
        })?;
        self.lap("reflection probes");
        if shows_scene {
            sections::time("render.picture", || self.record_picture(&content, &shared))?;
        }
        if purpose != FramePurpose::Light {
            self.record_ui()?;
            self.lap("ui");
        }

        self.timer.finish(self.gpu, &mut self.encoder);
        let commands = sections::time("render.submit", || {
            self.commands.push(self.encoder.finish());
            self.gpu.queue.submit(self.commands)
        });
        self.timer.submitted();
        if settles_light {
            let materials = self.assets.materials.revision;
            self.settled_light
                .count_frame(self.scene, &content.instances, materials);
        }
        let drawn = DrawnFrame {
            commands,
            counts: FrameCounts {
                built_ray_meshes,
                ..content.count()
            },
            shows_scene,
            waits_for_surface_code: content.waits_for_surface_code,
        };
        self.assets.instance_lists = content.instances.into_lists();
        Ok(drawn)
    }

    fn lap(&mut self, step: &'static str) {
        self.timer.lap(&mut self.encoder, step);
    }
}

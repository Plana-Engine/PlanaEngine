//! The steps before the picture: which objects each view sees, the shadow maps, and what rays and probes gather.

use plana_core::error::Result;
use plana_core::sections;
use plana_rhi::wgpu;

use super::content::FrameContent;
use super::cull_views::{main_cull_views, shadow_cull_views, toon_cull_views};
use super::shared::{lit_gi, scene_buffers};
use super::{Frame, surface_draws};
use crate::passes::SharedGroups;
use crate::passes::reflection_probes::CaptureInputs;

impl Frame<'_> {
    pub(super) fn record_culling(
        &mut self,
        content: &FrameContent,
        shared: &SharedGroups,
    ) -> Result<()> {
        let (gpu, view, encoder) = (self.gpu, &self.view, &mut self.encoder);
        let world = &mut *self.world;
        let shadow_views = &content.lights.shadow_views;
        let mut views = shadow_cull_views(&content.cascades, shadow_views);
        if !content.culls_hidden {
            views.extend(main_cull_views(view, content.instances.has_kind));
        }
        views.extend(toon_cull_views(view, content.toon_passes));
        views.extend(world.sky_cover.cull_views());
        views.extend(world.reflection_probes.cull_views());
        world.culling.record(
            gpu,
            encoder,
            shared,
            &views,
            content.instances.data.len() as u32,
            self.scene.post_process.gpu_culling_enabled,
        )?;
        let culling = &world.culling;
        if content.culls_hidden {
            let hidden = &mut world.occlusion_culling;
            hidden.record_early(gpu, encoder, shared, culling, view)?;
        }
        self.timer.lap(encoder, "culling");
        Ok(())
    }

    pub(super) fn record_shadows(&mut self, content: &FrameContent, shared: &SharedGroups) {
        let encoder = &mut self.encoder;
        let world = &mut *self.world;
        let culling = &world.culling;
        let geometry = &self.assets.geometry;
        world
            .sun_shadows
            .record(encoder, shared, geometry, culling, &content.cascades);
        let casters = world.sun_shadows.casters();
        world
            .sky_cover
            .record(encoder, shared, geometry, culling, casters);
        self.timer.lap(encoder, "sun shadows");
        world.local_shadows.record(
            encoder,
            shared,
            geometry,
            culling,
            &content.lights.shadow_views,
        );
        self.timer.lap(encoder, "local shadows");
    }

    /// Makes the scene ready for rays and lights the GI probes. Returns how many meshes were built anew for rays.
    pub(super) fn record_rays(
        &mut self,
        content: &FrameContent,
        shared: &mut SharedGroups,
    ) -> Result<u32> {
        let (gpu, geometry) = (self.gpu, &self.assets.geometry);
        let Some(rays) = self.world.rays.as_mut().filter(|_| content.traces_rays()) else {
            return Ok(0);
        };
        let built = sections::time("render.rays.build", || {
            rays.scene.build(gpu, &mut self.encoder, geometry)
        })?;
        // What was built has to be handed over before anything traces it.
        let next = gpu
            .device
            .create_command_encoder(&wgpu::CommandEncoderDescriptor::default());
        let before = std::mem::replace(&mut self.encoder, next);
        self.commands.extend([before.finish(), built]);
        let layout = rays.sun_visibility.trace_pipeline();
        shared.rays = Some(rays.scene.group(gpu, layout, geometry)?);
        let built_count = rays.scene.built_count;
        if let Some(gi) = lit_gi(self.world, content)
            && !self.settled_light.is_settled(content.needed_light_frames)
        {
            gi.record(gpu, &mut self.encoder, shared)?;
        }
        Ok(built_count)
    }

    pub(super) fn record_reflection_probes(
        &mut self,
        content: &FrameContent,
        shared: &SharedGroups,
    ) -> Result<()> {
        let world = &*self.world;
        let samples = self.scene.post_process.advanced.sky_light_sample_count;
        let capture = CaptureInputs {
            shared,
            scene_layout: world.surfaces.lit_pipeline().shared_group(1)?,
            of_scene: &scene_buffers(
                world,
                self.assets,
                self.buffers,
                self.light_buffers,
                content,
            ),
            surfaces: &world.surfaces,
            draws: &surface_draws(self.assets, &world.culling, content, self.scene),
            sky_light: &world.sky_light,
            sample_count: samples * 4,
        };
        world
            .reflection_probes
            .record(self.gpu, &mut self.encoder, &capture)
    }
}

//! The steps that draw the picture, from the depth of the surfaces to the UI over it.

use plana_core::error::Result;
use plana_rhi::wgpu;

use super::content::FrameContent;
use super::shared::lit_gi;
use super::{Frame, surface_draws};
use crate::draw_lists::Moment;
use crate::passes::particle_refraction::SHIFT_FORMAT;
use crate::passes::probe_gi::ProbeGi;
use crate::passes::rect_light_visibility::RectLightVisibilityTargets;
use crate::passes::screen_occlusion::ScreenOcclusionTargets;
use crate::passes::screen_reflections::ReflectionInputs;
use crate::passes::sun_visibility::SunVisibilityTargets;
use crate::passes::toon::record_eyes_through_hair;
use crate::passes::{SharedGroups, clear};
use crate::post_process::PictureInputs;
use crate::scene::ParticleEmitter;
use crate::transparent_order::TransparentRun;

impl Frame<'_> {
    /// `shared` has no images of the view.
    pub(super) fn record_picture(
        &mut self,
        content: &FrameContent,
        shared: &SharedGroups,
    ) -> Result<()> {
        self.record_depth(content, shared)?;
        self.lap("depth");
        self.record_screen_lighting(content, shared)?;
        let of_view = self.share_view(content, shared)?;
        self.record_surfaces(content, shared, &of_view);
        self.lap("surfaces");
        self.record_fog(shared, &of_view)?;
        self.lap("fog");
        let color = self.record_transparent(content, &of_view)?;
        self.lap("transparent surfaces");
        self.record_post_processing(content, &color)?;
        self.lap("post processing");
        self.record_overlays(content, shared)?;
        self.lap("overlays");
        Ok(())
    }

    fn record_depth(&mut self, content: &FrameContent, shared: &SharedGroups) -> Result<()> {
        let (world, encoder) = (&*self.world, &mut self.encoder);
        let draws = surface_draws(self.assets, &world.culling, content, self.scene);
        let targets = &self.targets.surfaces;
        let surfaces = &world.surfaces;
        surfaces.record_depth(encoder, shared, &draws, targets, Moment::Early);
        if content.culls_hidden {
            world.occlusion_culling.record_late(
                self.gpu,
                encoder,
                shared,
                &world.culling,
                &targets.depth.read_view,
                self.view.size,
            )?;
            surfaces.record_depth(encoder, shared, &draws, targets, Moment::Late);
        }
        world.toon.record_depths(
            encoder,
            shared,
            &draws,
            targets,
            &self.targets.toon,
            content.toon_passes,
        );
        Ok(())
    }

    /// Shadows of rays, occlusion, light of the GI volumes and reflections, for each pixel.
    fn record_screen_lighting(
        &mut self,
        content: &FrameContent,
        shared: &SharedGroups,
    ) -> Result<()> {
        let (gpu, scene, view) = (self.gpu, self.scene, &self.view);
        let (world, encoder) = (&*self.world, &mut self.encoder);
        let timer = &mut *self.timer;
        let draws = surface_draws(self.assets, &world.culling, content, scene);
        let targets = &mut *self.targets;
        let surfaces = &targets.surfaces;
        let depth = &surfaces.depth.read_view;
        if let Some(rays) = world.rays.as_ref().filter(|_| content.traced.sun) {
            let own = targets
                .sun_visibility
                .get_or_insert_with(|| SunVisibilityTargets::new(gpu, view.size));
            rays.sun_visibility
                .record(gpu, encoder, shared, view, depth, own)?;
            timer.lap(encoder, "sun visibility");
        }
        if content.has_occlusion {
            let own = targets
                .occlusion
                .get_or_insert_with(|| ScreenOcclusionTargets::new(gpu, view.size));
            world
                .occlusion
                .record(gpu, encoder, scene, view, depth, own)?;
            timer.lap(encoder, "occlusion");
        }
        let normals = surfaces.normal_roughness.as_ref();
        let Some(normals) = normals.filter(|_| content.reads_normals()) else {
            targets.reflections.forget();
            return Ok(());
        };
        world
            .surfaces
            .record_normal_roughness(encoder, shared, &draws, surfaces, normals);
        timer.lap(encoder, "normal and roughness");
        let normal_roughness = &normals.read_view;
        if let Some(rays) = world.rays.as_ref().filter(|_| content.traced.rect_lights) {
            let own = targets
                .rect_light_visibility
                .get_or_insert_with(|| RectLightVisibilityTargets::new(gpu, view.size));
            rays.rect_light_visibility.record(
                gpu,
                encoder,
                shared,
                view,
                depth,
                normal_roughness,
                own,
            )?;
            timer.lap(encoder, "rect light visibility");
        }
        if let Some(gi) = lit_gi(world, content).filter(|_| content.looks_up_gi()) {
            let own = targets
                .gi_lookup
                .get_or_insert_with(|| ProbeGi::lookup_target(gpu, view.size));
            gi.look_up(gpu, encoder, shared, view, depth, normal_roughness, own)?;
            timer.lap(encoder, "light of probes");
        }

        let last_picture = targets.post_process.last_picture();
        let Some(last_picture) = last_picture.filter(|_| content.has_reflections) else {
            targets.reflections.forget();
            return Ok(());
        };
        let glass_depth = surfaces.reflector_depth.as_ref();
        let glass_depth = glass_depth.filter(|_| content.has_reflecting_glass());
        if let Some(glass_depth) = glass_depth {
            world.surfaces.record_glass_normal_roughness(
                encoder,
                shared,
                &draws,
                surfaces,
                normals,
                glass_depth,
                &content.glass(),
            );
        }
        let inputs = ReflectionInputs {
            depth: glass_depth.map_or(depth, |glass| &glass.read_view),
            normal_roughness,
            last_picture,
        };
        let own = &mut targets.reflections;
        world
            .reflections
            .record(gpu, encoder, shared, scene, view, &inputs, own)?;
        timer.lap(encoder, "reflections");
        Ok(())
    }

    fn record_surfaces(
        &mut self,
        content: &FrameContent,
        shared: &SharedGroups,
        of_view: &SharedGroups,
    ) {
        let (world, encoder) = (&*self.world, &mut self.encoder);
        let draws = surface_draws(self.assets, &world.culling, content, self.scene);
        let targets = &self.targets.surfaces;
        world.surfaces.record_lit(encoder, of_view, &draws, targets);
        if content.toon_passes.outline {
            world.toon.record_outline(encoder, shared, &draws, targets);
        }
        if content.has_reactive_pixels() {
            clear(encoder, &targets.reactive.view);
        }
        if content.toon_passes.eyes_through_hair {
            let pipelines = world.surfaces.through_hair(draws.mode);
            record_eyes_through_hair(encoder, of_view, &draws, targets, pipelines);
        }
    }

    fn record_fog(&mut self, shared: &SharedGroups, of_view: &SharedGroups) -> Result<()> {
        let (gpu, encoder) = (self.gpu, &mut self.encoder);
        let targets = &self.targets.surfaces;
        let depth = &targets.depth.read_view;
        let fog = &self.world.fog;
        let has_air = self.view.shows_air && self.world.sky_light.tables_radius_km().is_some();
        fog.record_cells(gpu, encoder, shared)?;
        if fog.is_in_frame() || has_air {
            fog.record(gpu, encoder, of_view, depth, &targets.color.view)?;
        }
        Ok(())
    }

    /// Returns the picture so far.
    fn record_transparent(
        &mut self,
        content: &FrameContent,
        of_view: &SharedGroups,
    ) -> Result<wgpu::TextureView> {
        let (gpu, scene, encoder) = (self.gpu, self.scene, &mut self.encoder);
        let view_size = self.view.size;
        let all_targets = &mut *self.targets;
        let targets = &all_targets.surfaces;
        self.world.light_glows.record(
            gpu,
            encoder,
            of_view,
            &scene.light_glows,
            &self.view,
            &targets.depth,
            &targets.color,
        );
        let depth = &targets.depth.read_view;
        let particles = &mut self.world.particles;
        particles.record_sprites(gpu, encoder, of_view, depth)?;
        if let Some(behind) = targets.behind.as_ref().filter(|_| content.looks_behind) {
            targets.copy_behind(encoder, behind);
        }
        let shift = (!scene.particle_emitters.is_empty()).then(|| {
            let make = || gpu.target("particle shift", view_size, SHIFT_FORMAT);
            &*all_targets.shift.get_or_insert_with(make)
        });
        if let Some(shift) = shift {
            clear(encoder, &shift.view);
        }
        let world = &mut *self.world;
        let draws = surface_draws(self.assets, &world.culling, content, scene);
        let mut particle_runs = 0..;
        for run in &content.transparent_runs {
            match run {
                TransparentRun::Surfaces(places) => {
                    let places = places.iter();
                    let run: Vec<_> = places
                        .map(|&place| &content.instances.singles[place])
                        .collect();
                    world
                        .surfaces
                        .record_transparent(encoder, of_view, &draws, targets, &run);
                }
                TransparentRun::Emitters(_) => {
                    if let (Some(run), Some(shift)) = (particle_runs.next(), shift) {
                        world
                            .particles
                            .record_run(encoder, of_view, run, targets, &shift.view);
                    }
                }
            }
        }
        let bends_view = |emitter: &ParticleEmitter| emitter.refraction_strength > 0.0;
        let bending = shift.filter(|_| scene.particle_emitters.iter().any(bends_view));
        let color = if let Some(shift) = bending {
            let refraction = &mut world.particle_refraction;
            refraction.record(gpu, encoder, &targets.color, &shift.read_view)?
        } else {
            &targets.color
        };
        world.precipitation.record(
            gpu,
            encoder,
            of_view,
            &content.drops,
            depth,
            &color.view,
            &targets.reactive.view,
        )?;
        Ok(color.read_view.clone())
    }

    fn record_post_processing(
        &mut self,
        content: &FrameContent,
        color: &wgpu::TextureView,
    ) -> Result<()> {
        let targets = &self.targets.surfaces;
        let has_reactive = content.has_reactive_pixels();
        let inputs = PictureInputs {
            view: &self.view,
            delta_sec: self.scene.delta_sec,
            depth: &targets.depth.read_view,
            velocity: &targets.velocity.read_view,
            reactive: has_reactive.then_some(&targets.reactive.view),
        };
        self.world.post_process.record(
            self.gpu,
            &mut self.encoder,
            &self.scene.post_process,
            &inputs,
            color,
            &mut self.targets.post_process,
        )
    }

    /// Outlines of what is selected and lines of the tools.
    fn record_overlays(&mut self, content: &FrameContent, shared: &SharedGroups) -> Result<()> {
        let (gpu, scene, view, encoder) = (self.gpu, self.scene, &self.view, &mut self.encoder);
        let display = self.targets.post_process.display();
        self.world.selection_outline.record(
            gpu,
            encoder,
            shared,
            &self.assets.geometry,
            &content.instances,
            view,
            display,
        )?;
        let depth = &self.targets.surfaces.depth;
        let lines = &mut self.world.debug_lines;
        lines.record(gpu, encoder, &scene.debug_lines, view, depth, display);
        Ok(())
    }

    pub(super) fn record_ui(&mut self) -> Result<()> {
        let display = self.targets.post_process.display();
        let (encoder, textures) = (&mut self.encoder, &mut *self.ui_textures);
        self.ui_overlay
            .record(self.gpu, encoder, &self.scene.ui, textures, display, None)
    }
}

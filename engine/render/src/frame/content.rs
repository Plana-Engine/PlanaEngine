//! What a frame draws, and which of the passes that not every frame needs.

use plana_core::error::Result;
use plana_core::sections;

use super::{Frame, FrameCounts};
use crate::assets::SlotFinder;
use crate::decals::Decals;
use crate::frustum::Frustum;
use crate::instances::{InstanceSource, Instances, Sight, SingleDraw};
use crate::local_lights::LocalLights;
use crate::passes::particles::{ParticleSource, transparent_items};
use crate::passes::precipitation::{Drops, falling_drops};
use crate::passes::probe_gi::{ProbeGi, ProbesFirst};
use crate::passes::rect_light_visibility::RectLightVisibility;
use crate::passes::screen_occlusion::ScreenOcclusion;
use crate::passes::screen_reflections::ScreenReflections;
use crate::scene::RenderScene;
use crate::settings::AntiAliasingMode;
use crate::shadow_cascades::ShadowCascades;
use crate::toon::ToonPasses;
use crate::transparent_order::{TransparentRun, transparent_runs};
use crate::uploads::UploadPace;

/// One ray for each pixel is noise until the frames are blended.
fn traces_shadows(scene: &RenderScene) -> bool {
    let post = &scene.post_process;
    post.ray_traced_shadows && post.anti_aliasing == AntiAliasingMode::Taa
}

/// What the frame traces rays for, beside probes.
#[derive(Clone, Copy)]
pub struct TracedLight {
    pub sun: bool,
    pub rect_lights: bool,
    pub reflections: bool,
}

pub struct FrameContent {
    pub cascades: ShadowCascades,
    pub lights: LocalLights,
    pub decals: Decals,
    pub instances: Instances,
    pub transparent_runs: Vec<TransparentRun>,
    /// Rain, snow and lightning.
    pub drops: Vec<Drops>,
    pub waits_for_surface_code: bool,
    /// Where the vertices of the sea go among all vertices, and among the moved ones of the frame.
    pub sea_vertices: Option<(u32, u32)>,
    /// The same for the snow on the ground.
    pub snow_vertices: Option<(u32, u32)>,

    pub traced: TracedLight,
    /// Those to the sun hit only what throws a shadow into the picture.
    pub rays_hit_characters: bool,
    /// The grids of light probes that light this frame.
    pub gi_grid_count: u32,
    /// Until the light probes show the scene as it is now.
    pub needed_light_frames: u32,
    pub has_occlusion: bool,
    /// Of the last picture.
    pub has_reflections: bool,
    /// Some transparent surface code reads the picture behind it.
    pub looks_behind: bool,
    /// Leaves out what other objects hide.
    pub culls_hidden: bool,
    pub toon_passes: ToonPasses,
}

impl FrameContent {
    pub fn has_gi(&self) -> bool {
        self.gi_grid_count > 0
    }

    /// The light of the probes is looked up once for each pixel.
    pub fn looks_up_gi(&self) -> bool {
        self.has_gi() && self.has_objects()
    }

    /// Some pass of the screen lighting reads the normals and roughness of the surfaces.
    pub fn reads_normals(&self) -> bool {
        self.has_reflections || self.looks_up_gi() || self.traced.rect_lights
    }

    pub fn has_objects(&self) -> bool {
        !self.instances.data.is_empty()
    }

    pub fn has_toon(&self) -> bool {
        self.instances.toon_count > 0
    }

    pub fn traces_rays(&self) -> bool {
        let traced = self.traced;
        traced.sun || traced.rect_lights || traced.reflections || self.has_gi()
    }

    pub fn glass(&self) -> Vec<&SingleDraw> {
        let singles = self.instances.singles.iter();
        singles.filter(|draw| draw.is_transparent).collect()
    }

    pub fn has_reflecting_glass(&self) -> bool {
        self.has_reflections
            && self
                .instances
                .singles
                .iter()
                .any(|draw| draw.is_transparent)
    }

    /// Something that temporal anti-aliasing must not smear lies over the surfaces.
    pub fn has_reactive_pixels(&self) -> bool {
        self.toon_passes.eyes_through_hair
            || !self.transparent_runs.is_empty()
            || !self.drops.is_empty()
    }

    pub fn count(&self) -> FrameCounts {
        let data = self.instances.data.iter();
        let copies = data.filter(|one| one.first_copy != u32::MAX);
        FrameCounts {
            instances: self.instances.data.len() as u32,
            triangles: self.instances.triangle_count,
            single_draws: self.instances.singles.len() as u32,
            local_lights: self.lights.lights.len() as u32,
            local_shadows: self.lights.shadow_views.len() as u32,
            light_beams: self.lights.beams.len() as u32,
            mesh_copies: copies.map(|group| group.copy_count).sum(),
            deformed_vertices: self.instances.deform.vertex_count,
            built_ray_meshes: 0,
        }
    }
}

impl Frame<'_> {
    /// Brings what the scene shows onto the graphics card, and records what moves its vertices and particles.
    #[expect(clippy::too_many_lines)]
    pub(super) fn gather(&mut self, settles_light: bool) -> Result<FrameContent> {
        let (gpu, scene, view) = (self.gpu, self.scene, self.view);
        let (camera, environment, post) = (view.camera, &scene.environment, &scene.post_process);
        let world = &mut *self.world;
        let has_rays = world.rays.is_some();
        let mut traced = TracedLight {
            sun: has_rays && traces_shadows(scene) && environment.sun_intensity > 0.0,
            rect_lights: has_rays
                && traces_shadows(scene)
                && RectLightVisibility::is_wanted(&scene.local_lights),
            reflections: has_rays && ScreenReflections::is_wanted(scene),
        };
        let rays_go_anywhere = traced.rect_lights || traced.reflections;
        let rays_hit_characters =
            rays_go_anywhere || traced.sun && environment.sun_intensity_below_clouds() > 0.0;

        let freed_indices = sections::time("render.gather.free_assets", || {
            self.assets
                .begin_frame(self.gpu, &scene.material_overrides, UploadPace::Playing)
        });
        if let Some(rays) = &mut world.rays {
            rays.scene.forget_triangles(gpu, &freed_indices);
        }
        world
            .sun_shadows
            .resize(gpu, environment.shadow_map_resolution);
        let mut slots = SlotFinder {
            assets: self.assets,
            gpu,
            manager: self.manager,
            urgency: scene.urgency(),
        };
        let captured_probe = world.reflection_probes.next(scene);
        let lights = LocalLights::of_scene(scene, &camera, captured_probe, &mut slots);
        let decals = Decals::of_scene(scene, &camera, &mut slots);
        world.local_shadows.resize(gpu, lights.atlas_resolution());

        let shadow_views = lights.shadow_views.iter();
        let source = InstanceSource {
            gpu,
            scene,
            camera,
            previous_camera: view.previous.camera,
            picture_height: view.size.1,
            sight: Sight {
                camera: Frustum::new(&view.view_projection),
                to_sun: view.to_sun,
                lights_with_shadows: shadow_views
                    .map(|light| Frustum::new(&light.view_projection))
                    .collect(),
                reaches_everything: rays_go_anywhere || !post.gpu_culling_enabled,
            },
            captured_probe,
            manager: self.manager,
        };
        let mut instances = sections::time("render.gather.instances", || {
            Instances::new(&source, self.assets)
        });
        let has_plants = instances.has_copies_with_shadows;
        let cascades =
            world
                .sun_shadows
                .place_cascades(gpu, &camera, view.to_sun, environment, has_plants);
        let geometry = &mut self.assets.geometry;
        let moved = world
            .deform
            .reserve(gpu, geometry, instances.deform.vertex_count)?;
        instances.place_deformed(moved);
        let has_surface_code = world.surfaces.prepare(
            gpu,
            self.manager.files().as_ref(),
            &instances,
            post.visualization_mode,
            scene.wait_for_assets,
        );
        lights.order.apply_to(&mut instances.data);
        let emitters = transparent_items(&scene.particle_emitters, camera.world_origin);
        let transparent_runs = transparent_runs(instances.transparent().chain(emitters).collect());
        let source = ParticleSource {
            scene,
            view: &view,
            manager: self.manager,
            runs: &transparent_runs,
        };
        world
            .particles
            .prepare(gpu, &mut self.encoder, &source, self.assets, &mut instances)?;
        sections::time("render.gather.textures", || {
            self.assets
                .stream_textures(gpu, self.manager, scene.urgency());
        });
        // Once nothing can bring another mesh: the buffer with the vertices may have grown into a new one for it.
        world.deform.record(
            gpu,
            &mut self.encoder,
            &self.assets.geometry,
            scene,
            &instances.deform,
        )?;
        let folds = &mut self.assets.cloth_folds;
        world
            .mix_cloth_folds
            .record(gpu, &mut self.encoder, folds)?;

        let has_objects = !instances.data.is_empty();
        let has_reflections = ScreenReflections::is_wanted(scene)
            && self.targets.post_process.last_picture().is_some();
        traced.sun &= has_objects;
        traced.rect_lights &= has_objects;
        traced.reflections &= has_reflections;
        let (mut gi_grid_count, mut needed_light_frames) = (0, 0);
        if let Some(rays) = world.rays.as_mut().filter(|_| ProbeGi::is_wanted(scene)) {
            let probe_gi = &mut rays.probe_gi;
            let camera = Frustum::new(&view.view_projection);
            let first = if settles_light {
                ProbesFirst::ReadBy(&instances.boxes)
            } else {
                ProbesFirst::InView(&camera)
            };
            gi_grid_count = probe_gi.place(gpu, &mut self.encoder, scene, first);
            needed_light_frames = probe_gi.settle_frames(scene);
            self.settled_light
                .check(scene, &instances, self.assets.materials.revision);
        }
        let mut singles = instances.singles.iter();
        let places_of = |place: u32| (moved + place, place);
        let sea_vertices = instances.deform.sea_vertex_base.map(places_of);
        let snow_vertices = instances.deform.snow_vertex_base.map(places_of);
        Ok(FrameContent {
            looks_behind: singles.any(|draw| draw.is_transparent && draw.custom_shader.is_some()),
            toon_passes: ToonPasses::of_frame(&scene.toon.shading, &instances),
            culls_hidden: post.gpu_culling_enabled && post.occlusion_culling_enabled && has_objects,
            has_occlusion: ScreenOcclusion::is_wanted(scene),
            has_reflections,
            gi_grid_count,
            needed_light_frames,
            traced,
            rays_hit_characters,
            waits_for_surface_code: !has_surface_code,
            sea_vertices,
            snow_vertices,
            drops: if view.shows_air {
                falling_drops(&scene.weather)
            } else {
                Vec::new()
            },
            cascades,
            lights,
            decals,
            instances,
            transparent_runs,
        })
    }
}

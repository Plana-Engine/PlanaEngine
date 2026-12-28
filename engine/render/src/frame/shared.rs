//! What the shaders of many passes read: the values of the frame, the buffers of the scene and the images with its light.

use plana_core::error::Result;
use plana_rhi::BindResource;

use super::content::FrameContent;
use super::{Frame, FrameBuffers, Targets};
use crate::assets::GpuAssets;
use crate::globals::scene_globals;
use crate::gpu_types::GpuSceneGlobals;
use crate::light_buffers::LightBuffers;
use crate::pass_set::WorldPasses;
use crate::passes::SharedGroups;
use crate::passes::probe_gi::ProbeGi;
use crate::passes::ray_scene::SceneRays;
use crate::passes::sky_light::Sky;
use crate::reflection_probes::AroundProbes;
use crate::soft_ground::PlantLeans;
use crate::toon::fill_toon_look;
use crate::uploads::Urgency;

type Named<'a> = (&'static str, BindResource<'a>);

/// The GI volumes, when they light the frame.
pub(super) fn lit_gi<'a>(world: &'a WorldPasses, content: &FrameContent) -> Option<&'a ProbeGi> {
    let rays = world.rays.as_ref().filter(|_| content.has_gi());
    rays.map(|rays| &rays.probe_gi)
}

/// The group `Scene` of the shaders.
pub(super) fn scene_buffers<'a>(
    world: &'a WorldPasses,
    assets: &'a GpuAssets,
    FrameBuffers { globals, instances }: &'a FrameBuffers,
    light_buffers: &'a LightBuffers,
    content: &FrameContent,
) -> Vec<Named<'a>> {
    let extra_vertices = &assets.geometry.extra_vertices.buffer;
    let mut buffers = vec![
        ("Globals", (&globals.buffer).into()),
        ("Instances", (&instances.buffer).into()),
        ("Materials", assets.materials.uploaded().into()),
        ("ExtraVertices", extra_vertices.into()),
        ("MeshCopies", (&assets.copies.buffer).into()),
        ("DeformedVertices", (&world.deform.moved.buffer).into()),
        ("PlantLeans", (&world.plant_leans.buffer).into()),
        ("FogParams", world.fog.params().into()),
        ("Exposure", world.post_process.exposure().into()),
        world.reflection_probes.table(),
    ];
    buffers.extend(light_buffers.bindings());
    buffers.extend(lit_gi(world, content).map(ProbeGi::volumes));
    buffers
}

impl Frame<'_> {
    /// Of the group `Lighting`, what every view sees.
    fn scene_light(&self, content: &FrameContent) -> Vec<Named<'_>> {
        let world = &*self.world;
        let (sky, cubes) = (&world.sky_light, world.sky_light.cubes());
        let mut light = vec![
            ("ShadowArray", world.sun_shadows.maps().into()),
            ("CascadeCasterMaps", world.sun_shadows.characters().into()),
            ("LocalShadowAtlas", world.local_shadows.atlas().into()),
            ("LocalCasterMaps", world.local_shadows.characters().into()),
            ("SkyCube", (&cubes.sky.view).into()),
            ("IrradianceCube", (&cubes.irradiance.view).into()),
            ("PrefilteredCube", (&cubes.prefiltered.view).into()),
            ("BrdfLut", sky.brdf().into()),
            ("SkyTable", sky.sky_table().into()),
            ("AirTable", sky.air_table().into()),
            ("CloudNoise", sky.cloud_noise().into()),
            ("SkyCover", world.sky_cover.map().into()),
            ("WaterRipple", world.water_ripples.heights().into()),
            ("FogIntegrated", world.fog.in_front_of_cells()),
            (
                "AreaLightTable",
                self.light_buffers.area_light_table().into(),
            ),
            ("ToonRampAtlas", world.toon_images.ramps().into()),
            ("ToonMatCap", world.toon_images.mat_cap().into()),
        ];
        let [marks, mark_heights] = world.ground_marks.maps();
        light.push(("GroundMarks", marks.into()));
        light.push(("GroundMarkHeights", mark_heights.into()));
        light.extend(world.sea.bindings());
        light.extend(lit_gi(world, content).iter().flat_map(|gi| gi.light()));
        light.extend(world.reflection_probes.light());
        light
    }

    /// Of the group `Lighting`, the images that the passes before the surfaces drew for each pixel of the view.
    fn view_light(&self, content: &FrameContent) -> Vec<Named<'_>> {
        let Targets {
            surfaces,
            toon,
            sun_visibility,
            rect_light_visibility,
            gi_lookup,
            occlusion,
            reflections,
            ..
        } = &*self.targets;
        let mut light = vec![("PrepassDepth", (&surfaces.depth.read_view).into())];
        if let Some(behind) = surfaces.behind.as_ref().filter(|_| content.looks_behind) {
            light.push(("SceneBehindColor", (&behind.read_view).into()));
        }
        let toon_passes = content.toon_passes;
        for (name, is_drawn, target) in [
            ("ToonHairDepth", toon_passes.hair_depth, &toon.hair),
            ("ToonFaceDepth", toon_passes.face_depth, &toon.face),
            ("ToonLidDepth", toon_passes.lid_depth, &toon.lids),
        ] {
            let target = target.as_ref().filter(|_| is_drawn);
            light.push((name, target.map(|target| &target.read_view).into()));
        }
        if let Some(own) = sun_visibility.as_ref().filter(|_| content.traced.sun) {
            light.push(("SunVisibility", own.finished().into()));
        }
        if let Some(occlusion) = occlusion.as_ref().filter(|_| content.has_occlusion) {
            light.push(("ScreenOcclusion", (&occlusion.finished.read_view).into()));
        }
        if let Some(own) = rect_light_visibility
            .as_ref()
            .filter(|_| content.traced.rect_lights)
        {
            light.push(("RectLightDiffuse", own.diffuse().into()));
            light.push(("RectLightSpecular", own.specular().into()));
        }
        if let Some(gi_lookup) = gi_lookup.as_ref().filter(|_| content.looks_up_gi()) {
            light.push(("GiLookup", (&gi_lookup.read_view).into()));
        }
        if content.has_reflections {
            light.push(("ScreenReflection", reflections.newest().into()));
        }
        if content.has_reflecting_glass()
            && let Some(depth) = &surfaces.reflector_depth
        {
            light.push(("ReflectionDepth", (&depth.read_view).into()));
        }
        light
    }

    /// Draws the light of the sky and writes all that the passes share. The images of the view are not in it yet.
    pub(super) fn share(&mut self, content: &FrameContent) -> Result<SharedGroups> {
        let (gpu, scene, view) = (self.gpu, self.scene, self.view);
        let environment = &scene.environment;
        let sky_textures = self
            .assets
            .sky_textures(gpu, self.manager, environment, Urgency::Now);
        let world = &mut *self.world;
        let sky = Sky::new(scene, view.to_sun, sky_textures);
        let is_shown = world.sky_light.shows(&sky);
        if is_shown && world.sky_light.is_settled() || sky.panorama().is_none() {
            self.assets.free_sky_panorama();
        }
        let panorama = sky.panorama().filter(|_| !is_shown);
        let panorama_place = panorama.and_then(|panorama| {
            self.assets
                .sky_panorama(gpu, self.manager, panorama, Urgency::Now)
        });
        let table = world.surfaces.lit_pipeline().shared_group(0)?;
        let table = self.assets.textures.group(gpu, table)?;
        world.sky_light.record(
            gpu,
            &mut self.encoder,
            &table,
            sky,
            panorama_place,
            self.is_first,
        )?;
        world
            .sky_cover
            .place(gpu, &scene.weather, view.camera.world_origin);
        world.fog.prepare(gpu, scene, &view, &content.lights.beams);
        let camera = view.camera.world_origin;
        world
            .water_ripples
            .record(gpu, &mut self.encoder, &scene.water_steps, camera)?;
        world
            .ground_marks
            .record(gpu, &mut self.encoder, scene, camera)?;
        world.toon_images.update(gpu, &scene.toon.ramp_rows);
        let has_toon = content.has_toon();
        world.sun_shadows.set_marks_characters(gpu, has_toon);
        let marks_characters = has_toon && content.lights.has_shadowed_key_light();
        world
            .local_shadows
            .set_marks_characters(gpu, marks_characters);
        let surfaces = &mut self.targets.surfaces;
        if content.reads_normals() {
            surfaces.prepare_normal_roughness(gpu, view.size);
        }
        if content.looks_behind {
            surfaces.prepare_behind(gpu, view.size);
        }
        if content.has_reflecting_glass() {
            surfaces.prepare_reflector_depth(gpu, view.size);
        }
        self.targets
            .toon
            .prepare(gpu, view.size, content.toon_passes);

        let globals = self.make_globals(content);
        let instances = &content.instances;
        self.buffers.globals.write(gpu, &[globals]);
        self.buffers.instances.write(gpu, &instances.data);
        self.assets.materials.upload(gpu);
        let world = &mut *self.world;
        let mut ray_scene = world.rays.as_mut().map(|rays| &mut rays.scene);
        ray_scene = ray_scene.filter(|_| content.traces_rays());
        if let Some(ray_scene) = &mut ray_scene {
            ray_scene.place(gpu, instances, content.rays_hit_characters);
        }
        world.particles.record_meshes(
            gpu,
            &mut self.encoder,
            &self.buffers.instances.buffer,
            ray_scene.as_deref().map(SceneRays::instances),
        )?;

        let layouts = self.world.surfaces.lit_pipeline();
        let buffers = scene_buffers(
            self.world,
            self.assets,
            self.buffers,
            self.light_buffers,
            content,
        );
        let light = self.scene_light(content);
        let shared = SharedGroups {
            groups: [
                table,
                layouts.shared_group(1)?.bind(gpu, "scene", &buffers)?,
                layouts.shared_group(2)?.bind(gpu, "lighting", &light)?,
            ],
            rays: None,
        };
        self.lay_sea_and_snow(content, &shared)?;
        Ok(shared)
    }

    /// Moves the grids of the sea and of the snow to where they lie now.
    fn lay_sea_and_snow(&mut self, content: &FrameContent, shared: &SharedGroups) -> Result<()> {
        let (gpu, scene, view) = (self.gpu, self.scene, self.view);
        self.world.sea.record(
            gpu,
            &mut self.encoder,
            shared,
            &self.assets.geometry,
            &self.world.deform.moved.buffer,
        )?;
        let world = &mut *self.world;
        world.snow_mesh.record(
            gpu,
            &mut self.encoder,
            shared,
            scene,
            view.camera.world_origin,
            content.snow_vertices,
            &self.assets.geometry,
            &world.deform.moved.buffer,
            &self.buffers.globals.buffer,
        )
    }

    /// The groups with the images of the view.
    pub(super) fn share_view(
        &self,
        content: &FrameContent,
        shared: &SharedGroups,
    ) -> Result<SharedGroups> {
        let mut light = self.scene_light(content);
        light.extend(self.view_light(content));
        let layout = self.world.surfaces.lit_pipeline().shared_group(2)?;
        let lighting = layout.bind(self.gpu, "lighting", &light)?;
        let [table, scene, _] = shared.groups.clone();
        Ok(SharedGroups {
            groups: [table, scene, lighting],
            rays: None,
        })
    }

    fn make_globals(&mut self, content: &FrameContent) -> GpuSceneGlobals {
        let (gpu, scene, view) = (self.gpu, self.scene, &self.view);
        let world = &mut *self.world;
        let resolution = world.sun_shadows.resolution();
        let sky_light = &world.sky_light;
        let mut globals = scene_globals(scene, view, &content.cascades, resolution, sky_light);
        self.wind.blow(&scene.wind, !self.is_first);
        self.wind.fill(&scene.wind, &mut globals);
        globals.rays_miss_casters = u32::from(content.instances.has_copies_with_shadows);
        globals.gi_volume_count = content.gi_volume_count;
        self.light_buffers.write(
            gpu,
            &view.camera,
            &content.lights,
            &content.decals,
            &mut globals,
        );
        world.sky_cover.fill(&mut globals);
        let camera = view.camera.world_origin;
        world.water_ripples.fill(&mut globals, camera);
        world.ground_marks.fill(&mut globals, camera);
        if let Some(leans) = PlantLeans::new(&scene.plant_pushes, scene.delta_sec, camera) {
            leans.fill(&mut globals);
            world.plant_leans.write(gpu, &leans.cells);
        }
        world
            .sea
            .prepare(gpu, scene, view, content.sea_vertices, &mut globals);
        let has_all_light = self.settled_light.is_settled(content.needed_light_frames);
        let gi = lit_gi(world, content).and_then(|gi| gi.around_reflection_probes(has_all_light));
        fill_toon_look(&mut globals, &scene.toon.shading, view.size.1);
        let around = AroundProbes {
            to_sun: view.to_sun,
            sky_changes: world.sky_light.changes,
            has_new_assets: self.assets.has_uploaded(),
            gi,
        };
        let lights = &content.lights.lights_around_probe;
        world
            .reflection_probes
            .prepare(gpu, scene, &around, lights, &mut globals);

        // Only this view has these, no capture of a probe.
        globals.has_sun_visibility = u32::from(content.traced.sun);
        globals.has_rect_light_diffuse = u32::from(content.traced.rect_lights);
        globals.has_gi_lookup = u32::from(content.looks_up_gi());
        globals.has_prepass_depth = 1;
        globals.has_screen_occlusion = u32::from(content.has_occlusion);
        globals.has_screen_reflection = u32::from(content.has_reflections);
        globals.has_reflection_depth = u32::from(content.has_reflecting_glass());
        globals.has_cascade_caster_maps = u32::from(content.has_toon());
        globals.has_local_caster_maps = u32::from(world.local_shadows.characters().is_some());
        globals.has_scene_behind_color = u32::from(content.looks_behind);
        globals.has_fog_params = u32::from(world.fog.is_in_frame());
        globals.has_toon_hair_depth = u32::from(content.toon_passes.hair_depth);
        globals.has_toon_face_depth = u32::from(content.toon_passes.face_depth);
        globals.has_toon_lid_depth = u32::from(content.toon_passes.lid_depth);
        globals
    }
}

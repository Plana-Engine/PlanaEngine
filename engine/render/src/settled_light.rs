//! Whether the light probes still hold the light of the scene, so that a second still picture need not wait for it.

use plana_core::math::Vec3;

use crate::instances::Instances;
use crate::passes::fog::Fog;
use crate::passes::ray_scene::hits_of_probes;
use crate::probe_grids::ProbeGrid;
use crate::scene::{LocalLight, ReflectionProbe, RenderScene, SceneObject};
use crate::settings::{AdvancedSettings, EnvironmentSettings, GiSettings};

/// Everything that the light in the probes comes from.
#[derive(PartialEq)]
struct ProbeLight {
    direction_to_sun: Vec3,
    camera_exposure: f32,
    camera_exposure_ev100: f32,
    environment: EnvironmentSettings,
    lightning_illuminance: f32,
    lightning_direction: Vec3,
    gi: GiSettings,
    advanced: AdvancedSettings,
    objects: Vec<SceneObject>,
    local_lights: Vec<LocalLight>,
    reflection_probes: Vec<ReflectionProbe>,
    /// The air then has light too.
    has_fog: bool,
    has_particles: bool,
    /// What the rays of the probes hit. More appears while assets load.
    hit_instances: Vec<(u32, u8)>,
    materials_revision: u64,
}

/// Without what only the view, the motion or a character's pose changes.
fn as_probes_see(object: &SceneObject) -> SceneObject {
    SceneObject {
        previous_placement: None,
        bones: None,
        morph_channels: 0..0,
        face: None,
        ..object.clone()
    }
}

impl ProbeLight {
    fn of_scene(scene: &RenderScene, instances: &Instances, materials_revision: u64) -> Self {
        Self {
            direction_to_sun: scene.direction_to_sun,
            camera_exposure: scene.camera_exposure,
            camera_exposure_ev100: scene.post_process.camera_exposure_ev100,
            environment: scene.environment.clone(),
            lightning_illuminance: scene.weather.lightning_illuminance,
            lightning_direction: scene.weather.lightning_direction,
            gi: scene.post_process.gi,
            advanced: scene.post_process.advanced,
            objects: scene.objects.iter().map(as_probes_see).collect(),
            local_lights: scene.local_lights.clone(),
            reflection_probes: scene.reflection_probes.clone(),
            has_fog: Fog::is_wanted(scene),
            has_particles: !scene.particle_emitters.is_empty(),
            hit_instances: hits_of_probes(instances).collect(),
            materials_revision,
        }
    }
}

/// How long the probes have gathered the same light.
#[derive(Default)]
pub struct SettledLight {
    light: Option<ProbeLight>,
    /// Where the light was gathered.
    grids: Vec<ProbeGrid>,
    pub frames: u32,
}

impl SettledLight {
    pub fn forget(&mut self) {
        *self = Self::default();
    }

    /// Forgets the light when the scene has another one now.
    pub fn check(&mut self, scene: &RenderScene, instances: &Instances, materials_revision: u64) {
        let grids = ProbeGrid::of_scene(scene);
        let differs = |light: &ProbeLight| {
            grids.len() != self.grids.len()
                || !grids
                    .iter()
                    .zip(&self.grids)
                    .all(|(now, then)| now.is_close_to(then))
                || *light != ProbeLight::of_scene(scene, instances, materials_revision)
        };
        if self.light.as_ref().is_some_and(differs) {
            self.forget();
        }
    }

    pub fn count_frame(
        &mut self,
        scene: &RenderScene,
        instances: &Instances,
        materials_revision: u64,
    ) {
        if self.light.is_none() {
            let light = ProbeLight::of_scene(scene, instances, materials_revision);
            self.light = Some(light);
            self.grids = ProbeGrid::of_scene(scene);
        }
        self.frames += 1;
    }

    /// `needed_frames` with the same light were seen, but for the one that is drawn next.
    pub fn is_settled(&self, needed_frames: u32) -> bool {
        self.light.is_some() && self.frames + 1 >= needed_frames
    }
}

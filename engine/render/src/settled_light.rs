//! Whether the light probes still hold the light of the scene, so that a second still picture need not wait for it.

use plana_core::math::Vec3;

use crate::instances::Instances;
use crate::passes::ray_scene::hits_of_probes;
use crate::scene::{GiVolume, LocalLight, ReflectionProbe, RenderScene, SceneObject};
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
    gi_volumes: Vec<GiVolume>,
    reflection_probes: Vec<ReflectionProbe>,
    /// What the rays of the probes hit. More appears while assets load.
    hit_instances: Vec<(u32, u8)>,
    materials_revision: u64,
}

/// Without what only the view, the motion or a character's pose changes.
fn as_probes_see(object: &SceneObject) -> SceneObject {
    SceneObject {
        previous_placement: None,
        wait_for_assets: false,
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
            gi_volumes: scene.gi_volumes.clone(),
            reflection_probes: scene.reflection_probes.clone(),
            hit_instances: hits_of_probes(instances).collect(),
            materials_revision,
        }
    }
}

/// How long the probes have gathered the same light.
#[derive(Default)]
pub struct SettledLight {
    light: Option<ProbeLight>,
    pub frames: u32,
}

impl SettledLight {
    pub fn forget(&mut self) {
        *self = Self::default();
    }

    /// Forgets the light when the scene has another one now.
    pub fn check(&mut self, scene: &RenderScene, instances: &Instances, materials_revision: u64) {
        let differs = |light: &ProbeLight| {
            *light != ProbeLight::of_scene(scene, instances, materials_revision)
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
        self.light
            .get_or_insert_with(|| ProbeLight::of_scene(scene, instances, materials_revision));
        self.frames += 1;
    }

    /// `needed_frames` with the same light were seen, but for the one that is drawn next.
    pub fn is_settled(&self, needed_frames: u32) -> bool {
        self.light.is_some() && self.frames + 1 >= needed_frames
    }
}

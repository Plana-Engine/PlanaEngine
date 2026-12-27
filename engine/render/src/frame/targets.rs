//! The images that a frame draws into.

use plana_rhi::{Gpu, TargetTexture};

use crate::passes::particle_refraction::SHIFT_FORMAT;
use crate::passes::probe_gi::ProbeGi;
use crate::passes::rect_light_visibility::RectLightVisibilityTargets;
use crate::passes::screen_occlusion::ScreenOcclusionTargets;
use crate::passes::screen_reflections::ScreenReflectionTargets;
use crate::passes::sun_visibility::SunVisibilityTargets;
use crate::passes::surfaces::SurfaceTargets;
use crate::passes::toon::ToonTargets;
use crate::post_process::PostProcessTargets;

/// Images in the size of the view.
pub struct Targets {
    pub size: (u32, u32),
    pub surfaces: SurfaceTargets,
    pub toon: ToonTargets,
    /// How far particles bend the view.
    pub shift: TargetTexture,
    pub sun_visibility: SunVisibilityTargets,
    /// Once there is such a light.
    pub rect_light_visibility: Option<RectLightVisibilityTargets>,
    pub gi_lookup: TargetTexture,
    pub occlusion: ScreenOcclusionTargets,
    pub reflections: ScreenReflectionTargets,
    pub post_process: PostProcessTargets,
}

impl Targets {
    pub fn new(gpu: &Gpu, size: (u32, u32)) -> Self {
        Self {
            size,
            surfaces: SurfaceTargets::new(gpu, size),
            toon: ToonTargets::default(),
            shift: gpu.target("particle shift", size, SHIFT_FORMAT),
            sun_visibility: SunVisibilityTargets::new(gpu, size),
            rect_light_visibility: None,
            gi_lookup: ProbeGi::lookup_target(gpu, size),
            occlusion: ScreenOcclusionTargets::new(gpu, size),
            reflections: ScreenReflectionTargets::new(size),
            post_process: PostProcessTargets::new(gpu, size),
        }
    }
}

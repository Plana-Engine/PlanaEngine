//! The images that a frame draws into.

use plana_rhi::{Gpu, TargetTexture};

use crate::passes::rect_light_visibility::RectLightVisibilityTargets;
use crate::passes::screen_occlusion::ScreenOcclusionTargets;
use crate::passes::screen_reflections::ScreenReflectionTargets;
use crate::passes::sun_visibility::SunVisibilityTargets;
use crate::passes::surfaces::SurfaceTargets;
use crate::passes::toon::ToonTargets;
use crate::post_process::PostProcessTargets;

/// Images in the size of the view. Those in an `Option` are made when a frame first needs them.
pub struct Targets {
    pub size: (u32, u32),
    pub surfaces: SurfaceTargets,
    pub toon: ToonTargets,
    /// How far particles bend the view.
    pub shift: Option<TargetTexture>,
    pub sun_visibility: Option<SunVisibilityTargets>,
    pub rect_light_visibility: Option<RectLightVisibilityTargets>,
    pub gi_lookup: Option<TargetTexture>,
    pub occlusion: Option<ScreenOcclusionTargets>,
    pub reflections: ScreenReflectionTargets,
    pub post_process: PostProcessTargets,
}

impl Targets {
    pub fn new(gpu: &Gpu, size: (u32, u32)) -> Self {
        Self {
            size,
            surfaces: SurfaceTargets::new(gpu, size),
            toon: ToonTargets::default(),
            shift: None,
            sun_visibility: None,
            rect_light_visibility: None,
            gi_lookup: None,
            occlusion: None,
            reflections: ScreenReflectionTargets::new(size),
            post_process: PostProcessTargets::new(gpu, size),
        }
    }
}

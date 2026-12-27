use plana_core::asset_path::ColorLutPath;
use plana_core::math::{FloatExt, Vec3, WorldPosition};
use plana_render::settings::{
    AmbientOcclusionSettings, BloomSettings, ColorGradingSettings, MotionBlurSettings,
    PostProcessSettings, ScreenEffectSettings,
};
use plana_world::components::{Camera, GlobalTransform, Transform};
use plana_world::{Component, Reflect};

/// Cinematic post-processing of the camera (auto-exposure range, Bokeh DoF, motion blur, Mip-chain Dual-Kawase bloom,
/// color grading + 3D LUT, screen-space AO, vignette, film grain).
#[derive(Clone, Debug, PartialEq, Reflect, Component)]
#[component(requires(Camera))]
pub struct PostProcess {
    #[field(range(-8.0, 8.0))]
    pub exposure_compensation_ev: f32,
    /// Lowest auto-exposure adjustment in stops relative to the camera's EV100 (darkest)
    #[field(default = -2.737, range(-16.0, 0.0), advanced)]
    pub auto_exposure_min_compensation_ev: f32,
    /// Highest auto-exposure adjustment in stops relative to the camera's EV100, local exposure of dark areas
    /// included (brightest; near 0 keeps dark rooms dark)
    #[field(default = 2.0, range(0.0, 16.0), advanced)]
    pub auto_exposure_max_compensation_ev: f32,
    #[field(default = 14.0, range(1.0, 32.0), advanced)]
    pub dof_max_coc_radius_pixels: f32,
    #[field(flatten)]
    pub motion_blur: MotionBlurSettings,
    #[field(flatten)]
    pub bloom: BloomSettings,
    #[field(flatten)]
    pub color_grading: ColorGradingSettings,
    pub lut_path: Option<ColorLutPath>,
    #[field(flatten)]
    pub ao: AmbientOcclusionSettings,
    #[field(flatten)]
    pub screen_effects: ScreenEffectSettings,
}

impl PostProcess {
    pub fn apply_to(&self, settings: &mut PostProcessSettings) {
        settings.exposure_compensation_ev = self.exposure_compensation_ev;
        settings.auto_exposure_min_compensation_ev = self.auto_exposure_min_compensation_ev;
        settings.auto_exposure_max_compensation_ev = self.auto_exposure_max_compensation_ev;
        settings.depth_of_field.max_coc_radius_pixels = self.dof_max_coc_radius_pixels;
        settings.motion_blur = self.motion_blur;
        settings.bloom = self.bloom;
        settings.color_grading = self.color_grading.clone();
        settings.ambient_occlusion = self.ao;
        settings.screen_effects = self.screen_effects;
    }
}

/// Box that changes the camera's PostProcess values while the camera is in or near it. Only the values set here change;
/// the rest stay the camera's. Volumes blend in order of Priority
#[derive(Clone, Debug, PartialEq, Reflect, Component)]
#[component(requires(Transform))]
pub struct PostProcessVolume {
    /// Cover the whole scene instead of the box
    pub infinite_extent: bool,
    /// Half size of the box in meters, before the entity's rotation and scale
    #[field(default = Vec3::new(5.0, 3.0, 5.0), at_least = 0.0, step = 0.1)]
    pub half_extents_m: Vec3,
    /// Distance outside the box over which the volume fades out (0 = a hard border)
    #[field(default = 1.0, at_least = 0.0, step = 0.05)]
    pub outer_blend_distance_m: f32,
    /// Where volumes overlap, the higher priority blends last and wins
    pub priority: i32,
    /// How far the values move from the camera's to the volume's inside the box (0 = off, 1 = fully)
    #[field(default = 1.0, range(0.0, 1.0))]
    pub blend_weight: f32,
    #[field(overrides = PostProcess)]
    pub exposure_compensation_ev: Option<f32>,
    #[field(overrides = PostProcess)]
    pub auto_exposure_min_compensation_ev: Option<f32>,
    #[field(overrides = PostProcess)]
    pub auto_exposure_max_compensation_ev: Option<f32>,
    #[field(flatten)]
    pub motion_blur: MotionBlurOverrides,
    #[field(flatten)]
    pub bloom: BloomOverrides,
    #[field(flatten)]
    pub color_grading: ColorGradingOverrides,
    #[field(flatten)]
    pub ao: AmbientOcclusionOverrides,
    #[field(flatten)]
    pub screen_effects: ScreenEffectOverrides,
}

#[derive(Clone, Copy, Debug, PartialEq, Reflect)]
pub struct MotionBlurOverrides {
    #[field(overrides = MotionBlurSettings)]
    pub shutter_fraction: Option<f32>,
}

#[derive(Clone, Copy, Debug, PartialEq, Reflect)]
pub struct BloomOverrides {
    #[field(overrides = BloomSettings)]
    pub threshold_ratio: Option<f32>,
    #[field(overrides = BloomSettings)]
    pub soft_knee_ratio: Option<f32>,
    #[field(overrides = BloomSettings)]
    pub intensity_scale: Option<f32>,
    #[field(overrides = BloomSettings)]
    pub scatter_fraction: Option<f32>,
    #[field(overrides = BloomSettings)]
    pub diffusion_strength: Option<f32>,
    #[field(overrides = BloomSettings)]
    pub diffusion_scatter_fraction: Option<f32>,
}

#[derive(Clone, Copy, Debug, PartialEq, Reflect)]
pub struct ColorGradingOverrides {
    #[field(overrides = ColorGradingSettings)]
    pub shadow_tint: Option<Vec3>,
    #[field(overrides = ColorGradingSettings)]
    pub midtone_tint: Option<Vec3>,
    #[field(overrides = ColorGradingSettings)]
    pub highlight_tint: Option<Vec3>,
    #[field(overrides = ColorGradingSettings)]
    pub shadow_mid_pivot: Option<f32>,
    #[field(overrides = ColorGradingSettings)]
    pub mid_highlight_pivot: Option<f32>,
    #[field(overrides = ColorGradingSettings)]
    pub saturation: Option<f32>,
    #[field(overrides = ColorGradingSettings)]
    pub contrast: Option<f32>,
}

#[derive(Clone, Copy, Debug, PartialEq, Reflect)]
pub struct AmbientOcclusionOverrides {
    #[field(overrides = AmbientOcclusionSettings)]
    pub radius_m: Option<f32>,
    #[field(overrides = AmbientOcclusionSettings)]
    pub power_exponent: Option<f32>,
}

#[derive(Clone, Copy, Debug, PartialEq, Reflect)]
pub struct ScreenEffectOverrides {
    #[field(overrides = ScreenEffectSettings)]
    pub vignette_strength: Option<f32>,
    #[field(overrides = ScreenEffectSettings)]
    pub vignette_start_fraction: Option<f32>,
    #[field(overrides = ScreenEffectSettings)]
    pub film_grain_strength: Option<f32>,
}

impl PostProcessVolume {
    /// How much the volume counts for a camera: 0 = not at all, `blend_weight` = inside the box.
    pub fn weight_at(&self, place: &GlobalTransform, camera: WorldPosition) -> f32 {
        if self.infinite_extent {
            return self.blend_weight;
        }
        let from_center = camera.offset_from(place.position).as_vec3();
        let in_box = place.rotation.inverse() * from_center;
        let half_extents = self.half_extents_m * place.scale.abs();
        let outside_m = (in_box.abs() - half_extents).max(Vec3::ZERO).length();
        if outside_m <= 0.0 {
            self.blend_weight
        } else if outside_m < self.outer_blend_distance_m {
            self.blend_weight * (1.0 - outside_m / self.outer_blend_distance_m)
        } else {
            0.0
        }
    }

    /// Moves every set value of `look` toward this volume's by `weight`. An effect that `look` has off starts from zero
    /// strength, so it fades in instead of appearing at the border.
    pub fn blend_over(&self, look: &mut PostProcess, weight: f32) {
        self.turn_on_at_zero_strength(look);
        macro_rules! blend {
            ($look:expr, $set:expr; $($field:ident)*) => { $(
                if let Some(value) = $set.$field {
                    $look.$field = $look.$field.lerp(value, weight);
                }
            )* };
        }
        blend!(look, self; exposure_compensation_ev auto_exposure_min_compensation_ev auto_exposure_max_compensation_ev);
        blend!(look.motion_blur, self.motion_blur; shutter_fraction);
        blend!(look.bloom, self.bloom; threshold_ratio soft_knee_ratio intensity_scale scatter_fraction
            diffusion_strength diffusion_scatter_fraction);
        blend!(look.color_grading, self.color_grading; shadow_tint midtone_tint highlight_tint shadow_mid_pivot
            mid_highlight_pivot saturation contrast);
        blend!(look.ao, self.ao; radius_m power_exponent);
        blend!(look.screen_effects, self.screen_effects; vignette_strength vignette_start_fraction
            film_grain_strength);
    }

    fn turn_on_at_zero_strength(&self, look: &mut PostProcess) {
        if !look.motion_blur.enabled && self.motion_blur.shutter_fraction.is_some() {
            look.motion_blur.enabled = true;
            look.motion_blur.shutter_fraction = 0.0;
        }
        let shows_bloom =
            self.bloom.intensity_scale.is_some() || self.bloom.diffusion_strength.is_some();
        if !look.bloom.enabled && shows_bloom {
            look.bloom.enabled = true;
            look.bloom.intensity_scale = 0.0;
            look.bloom.diffusion_strength = 0.0;
        }
        if !look.color_grading.enabled && self.color_grading != ColorGradingOverrides::default() {
            // The default values of the settings change no color.
            look.color_grading = ColorGradingSettings {
                enabled: true,
                lut_strength: 0.0,
                ..ColorGradingSettings::default()
            };
        }
        if !look.ao.enabled && self.ao.power_exponent.is_some() {
            look.ao.enabled = true;
            look.ao.power_exponent = 0.0;
        }
    }
}

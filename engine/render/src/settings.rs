//! How a scene looks. The descriptions and limits here are those of the tunings and components that hold these values.

use std::sync::Arc;

use bytemuck::NoUninit;
use plana_asset::format::PartRole;
use plana_core::asset_path::TexturePath;
use plana_core::math::{FloatExt, Vec2, Vec3};
use plana_core::{NamedEnum, Reflect};

/// Widths in pixels are for a picture of this height.
pub const REFERENCE_HEIGHT_PIXELS: f32 = 1080.0;

/// World patterns and what moves with the wind or the rain repeat after this many meters, as in RenderModes.slang.
pub const WORLD_PATTERN_PERIOD_M: u32 = 1024;
/// The pattern of the high clouds repeats after this distance, as in RenderModes.slang.
pub const CLOUD_TILE_KM: u32 = 36;

/// In the order of RenderModes.slang.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum, NoUninit)]
#[repr(u32)]
pub enum VisualizationMode {
    #[default]
    Lit,
    WorldNormal,
    OrmMaterial,
    CsmCascades,
    ScreenOcclusion,
    ToonRamp,
    ToonShadow,
    ToonFaceSdf,
    PartRole,
    Unlit,
    BaseColor,
    LightingOnly,
    DetailLighting,
    Roughness,
    Metallic,
    ShadingModel,
    Wireframe,
    MeshLod,
    SceneDepth,
    MotionVectors,
    LightComplexity,
    ScreenReflections,
    ToonTones,
}

impl VisualizationMode {
    /// Whether the colors stand for values, so that nothing may change them on their way to the display.
    pub fn shows_values(self) -> bool {
        !matches!(
            self,
            Self::Lit | Self::CsmCascades | Self::LightingOnly | Self::DetailLighting
        )
    }
}

/// In the order of RenderModes.slang.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum, NoUninit)]
#[repr(u32)]
pub enum SpotBeamMethod {
    Raymarch,
    #[default]
    Analytic,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum ToneMapOperator {
    Aces,
    Agx,
    Neutral,
    Gt,
    AgxPunchy,
    #[default]
    Gt7,
    TonyMcMapface,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum AntiAliasingMode {
    None,
    Fxaa,
    #[default]
    Taa,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, PartialOrd, Ord, NamedEnum)]
pub enum ScreenReflectionQuality {
    #[default]
    Off,
    Low,
    Medium,
    High,
}

/// What the colors of the sky and the sunlight are multiplied by, for a painted look. 1 leaves them as in nature.
#[derive(Clone, Copy, Debug, PartialEq, Reflect)]
pub struct SkyColorFactors {
    #[field(default = Vec3::splat(1.0), range(0.0, 8.0))]
    pub zenith_factor: Vec3,
    #[field(default = Vec3::splat(1.0), range(0.0, 8.0))]
    pub horizon_factor: Vec3,
    #[field(default = Vec3::splat(1.0), range(0.0, 8.0))]
    pub toward_sun_factor: Vec3,
    #[field(default = Vec3::splat(1.0), range(0.0, 8.0))]
    pub sunlight_factor: Vec3,
}

#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Wind {
    /// along x and z
    pub velocity_mps: Vec2,
    /// how much gusts add to the speed and take from it, as a share of it
    pub gustiness: f32,
    pub time_sec: f32,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct SkyAtmosphereSettings {
    pub haze_scale: f32,
    pub ground_height_m: f32,
    pub colors: SkyColorFactors,
}

impl Default for SkyAtmosphereSettings {
    fn default() -> Self {
        Self {
            haze_scale: 1.0,
            ground_height_m: 0.0,
            colors: SkyColorFactors::default(),
        }
    }
}

#[derive(Clone, Debug, PartialEq)]
pub struct EnvironmentSettings {
    /// Draws the sky from the air and the sun in place of the colors or the texture below.
    pub sky_atmosphere: Option<SkyAtmosphereSettings>,
    pub sky_zenith_color: Vec3,
    pub sky_horizon_color: Vec3,
    pub ground_color: Vec3,
    pub sky_texture_path: Option<TexturePath>,
    pub sky_yaw_radians: f32,
    pub sun_color: Vec3,
    pub sun_intensity: f32,
    pub sky_intensity: f32,
    /// The share of the sky that clouds hide, and the share of the light that comes through them.
    pub cloud_cover: f32,
    pub cloud_transmittance: f32,
    /// The color that light takes inside the clouds; its brightness does not count.
    pub cloud_color: Vec3,
    pub shadow_max_distance_m: f32,
    pub shadow_normal_bias_m: f32,
    pub shadow_cascade_count: u32,
    pub shadow_cascade_split_blend: f32,
    pub shadow_map_resolution: u32,
    pub contact_shadow_length_m: f32,
}

impl Default for EnvironmentSettings {
    fn default() -> Self {
        Self {
            sky_atmosphere: None,
            sky_zenith_color: Vec3::new(0.1, 0.27, 0.68),
            sky_horizon_color: Vec3::new(0.58, 0.74, 0.94),
            ground_color: Vec3::new(0.14, 0.13, 0.12),
            sky_texture_path: None,
            sky_yaw_radians: 0.0,
            sun_color: Vec3::new(1.0, 0.96, 0.9),
            sun_intensity: 0.0,
            sky_intensity: 1.0,
            cloud_cover: 0.0,
            cloud_transmittance: 1.0,
            cloud_color: Vec3::splat(1.0),
            shadow_max_distance_m: 85.0,
            shadow_normal_bias_m: 0.025,
            shadow_cascade_count: 4,
            shadow_cascade_split_blend: 0.65,
            shadow_map_resolution: 2048,
            contact_shadow_length_m: 0.0,
        }
    }
}

impl EnvironmentSettings {
    /// How far the sky has closed to an even grey. A computed sky draws its clouds one by one until they close.
    pub fn closed_cloud_share(&self) -> f32 {
        if self.sky_atmosphere.is_some() {
            self.cloud_cover.smoothstep(0.75, 1.0)
        } else {
            self.cloud_cover
        }
    }
    pub fn sun_intensity_below_clouds(&self) -> f32 {
        self.sun_intensity * (1.0 - self.closed_cloud_share())
    }
    /// The share of a clear day's light that is left on level ground.
    pub fn daylight_below_clouds(&self) -> f32 {
        1.0_f32.lerp(self.cloud_transmittance, self.closed_cloud_share())
    }
}

/// The weather below the clouds.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct WeatherSettings {
    pub rain_mm_per_hour: f32,
    pub snow_mm_per_hour: f32,
    /// How far the drops, the flakes and the air have moved, wrapped to the period of the world pattern.
    pub rain_travel_m: Vec3,
    pub snow_travel_m: Vec3,
    pub air_travel_m: Vec3,
    /// The clouds', over a longer period. Not in EnvironmentSettings: drifting clouds are no new light to
    /// wait for.
    pub cloud_travel_m: Vec3,
    pub rain_velocity_mps: Vec3,
    pub snow_velocity_mps: Vec3,
    pub wind_velocity_mps: Vec3,
    pub fog_density_per_m: f32,
    pub dust_density_per_m: f32,
    pub ground_wetness: f32,
    pub puddle_fill: f32,
    pub snow_cover: f32,
    /// The light of a flash of lightning on the ground, exposed like `sun_intensity`; 0 when there is none.
    pub lightning_illuminance: f32,
    /// Level, toward the lightning.
    pub lightning_direction: Vec3,
    pub lightning_distance_m: f32,
    pub lightning_seed: u32,
}

impl Default for WeatherSettings {
    fn default() -> Self {
        Self {
            rain_mm_per_hour: 0.0,
            snow_mm_per_hour: 0.0,
            rain_travel_m: Vec3::ZERO,
            snow_travel_m: Vec3::ZERO,
            air_travel_m: Vec3::ZERO,
            cloud_travel_m: Vec3::ZERO,
            rain_velocity_mps: Vec3::new(0.0, -8.0, 0.0),
            snow_velocity_mps: Vec3::new(0.0, -1.2, 0.0),
            wind_velocity_mps: Vec3::ZERO,
            fog_density_per_m: 0.0,
            dust_density_per_m: 0.0,
            ground_wetness: 0.0,
            puddle_fill: 0.0,
            snow_cover: 0.0,
            lightning_illuminance: 0.0,
            lightning_direction: Vec3::NEG_Z,
            lightning_distance_m: 1000.0,
            lightning_seed: 0,
        }
    }
}

impl WeatherSettings {
    pub fn air_density_per_m(&self) -> f32 {
        self.fog_density_per_m + self.dust_density_per_m
    }
    /// Whether anything of it differs between open ground and a roofed place.
    pub fn stops_at_roofs(&self) -> bool {
        self.rain_mm_per_hour > 0.0
            || self.snow_mm_per_hour > 0.0
            || self.air_density_per_m() > 0.0
            || self.ground_wetness > 0.0
            || self.snow_cover > 0.0
    }
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct DepthOfFieldSettings {
    pub enabled: bool,
    pub focus_distance_m: f32,
    pub aperture_f_stop: f32,
    pub sensor_height_mm: f32,
    pub max_coc_radius_pixels: f32,
}

impl Default for DepthOfFieldSettings {
    fn default() -> Self {
        Self {
            enabled: false,
            focus_distance_m: 2.0,
            aperture_f_stop: 2.0,
            sensor_height_mm: 24.0,
            max_coc_radius_pixels: 14.0,
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Reflect)]
pub struct MotionBlurSettings {
    pub enabled: bool,
    #[field(default = 0.5, range(0.0, 1.0))]
    pub shutter_fraction: f32,
    #[field(default = 24.0, range(1.0, 64.0), advanced)]
    pub max_radius_pixels: f32,
    #[field(default = 12, range(2, 32), advanced)]
    pub sample_count: u32,
}

#[derive(Clone, Copy, Debug, PartialEq, Reflect)]
pub struct BloomSettings {
    pub enabled: bool,
    #[field(default = 1.0, at_least = 0.0, slider(0.0, 4.0))]
    pub threshold_ratio: f32,
    #[field(default = 0.5, range(0.0, 1.0), advanced)]
    pub soft_knee_ratio: f32,
    #[field(default = 0.06, range(0.0, 4.0))]
    pub intensity_scale: f32,
    #[field(default = 0.7, range(0.0, 1.0))]
    pub scatter_fraction: f32,
    #[field(default = 5, range(1, 6), advanced)]
    pub mip_count: u32,
    #[field(range(0.0, 1.0), advanced)]
    pub diffusion_strength: f32,
    #[field(default = 0.8, range(0.0, 1.0), advanced)]
    pub diffusion_scatter_fraction: f32,
}

/// The colors of a lookup table as a picture: its blue slices stand side by side, each `size` x `size` pixels, red to the
/// right and green down.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ColorLut {
    pub size: u32,
    /// Another one for other colors.
    pub revision: u64,
    pub strip_rgba8: Arc<[u8]>,
}

#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct ColorGradingSettings {
    pub enabled: bool,
    #[field(default = Vec3::splat(1.0), linear_color)]
    pub shadow_tint: Vec3,
    #[field(default = Vec3::splat(1.0), linear_color)]
    pub midtone_tint: Vec3,
    #[field(default = Vec3::splat(1.0), linear_color)]
    pub highlight_tint: Vec3,
    #[field(default = 0.25, range(0.001, 0.499), advanced)]
    pub shadow_mid_pivot: f32,
    #[field(default = 0.65, range(0.5, 0.999), advanced)]
    pub mid_highlight_pivot: f32,
    #[field(default = 1.0, range(0.0, 4.0))]
    pub saturation: f32,
    #[field(default = 1.0, range(0.001, 4.0))]
    pub contrast: f32,
    #[field(default = 1.0, range(0.0, 1.0))]
    pub lut_strength: f32,
    /// Of the lookup table's file, once it is read.
    #[field(skip)]
    pub lut: Option<ColorLut>,
}

#[derive(Clone, Copy, Debug, PartialEq, Reflect)]
pub struct AmbientOcclusionSettings {
    pub enabled: bool,
    #[field(default = 0.75, range(0.001, 8.0), slider(0.001, 3.0))]
    pub radius_m: f32,
    #[field(default = 0.6, range(0.001, 1.0), advanced)]
    pub falloff_range_fraction: f32,
    #[field(default = 1.6, range(0.5, 8.0))]
    pub power_exponent: f32,
    #[field(default = 2, range(1, 4), advanced)]
    pub slice_count: u32,
    #[field(default = 4, range(1, 8), advanced)]
    pub steps_per_slice: u32,
}

#[derive(Clone, Copy, Debug, PartialEq, Reflect)]
pub struct ScreenReflectionSettings {
    /// Screen-space reflections of Lit PBR surfaces: Off, Low (half resolution, 16 steps), Medium (half resolution,
    /// 32 steps), High (full resolution, 48 steps). Runs only with AntiAliasing Taa; where a ray misses, reflection
    /// probes and the sky IBL stay
    #[field(default = ScreenReflectionQuality::Off)]
    pub quality: ScreenReflectionQuality,
    /// Surfaces rougher than this keep only probe / IBL reflections (the last quarter fades out). High quality on a
    /// GPU that traces rays has no limit: rough surfaces trace at one pixel in four
    #[field(default = 0.5, range(0.0, 1.0))]
    pub max_roughness: f32,
    /// Longest screen-space reflection ray in meters
    #[field(default = 30.0, range(0.5, 500.0))]
    pub max_distance_m: f32,
    /// Assumed thickness of surfaces a reflection ray passes behind, in meters at 1 m view depth
    #[field(default = 0.15, range(0.01, 2.0))]
    pub thickness_m: f32,
}

#[derive(Clone, Copy, Debug, PartialEq, Reflect)]
pub struct GiSettings {
    /// Realtime probe GI inside GiVolume boxes (needs GPU ray tracing; off = sky IBL and reflection probes only)
    #[field(default = true)]
    pub enabled: bool,
    /// GI probes re-traced per frame over every volume; more probes than this update less often
    #[field(default = 2048, range(64, 16384))]
    pub probes_per_frame: u32,
    /// Share of its old light a GI probe keeps per update (higher = steadier, slower to follow lights)
    #[field(default = 0.98, range(0.0, 0.99))]
    pub history_weight: f32,
}

#[derive(Clone, Copy, Debug, PartialEq, Reflect)]
pub struct ScreenEffectSettings {
    #[field(range(0.0, 1.0))]
    pub vignette_strength: f32,
    #[field(default = 0.4, range(0.0, 0.99))]
    pub vignette_start_fraction: f32,
    #[field(range(0.0, 1.0))]
    pub film_grain_strength: f32,
}

#[derive(Clone, Copy, Debug, PartialEq, Reflect)]
pub struct AdvancedSettings {
    /// Darkest average scene luminance auto exposure reacts to, where 1 is diffuse white (higher = dark scenes stay
    /// darker)
    #[field(default = 0.04, range(0.0005, 1.0))]
    pub exposure_min_metered_ratio: f32,
    /// Brightest average scene luminance auto exposure reacts to, where 1 is diffuse white (lower = bright scenes
    /// stay brighter)
    #[field(default = 16.0, range(1.0, 64.0))]
    pub exposure_max_metered_ratio: f32,
    /// Share of the darkest pixels auto exposure ignores when it averages the picture
    #[field(default = 0.1, range(0.0, 1.0))]
    pub exposure_metered_low_fraction: f32,
    /// Share of the pixels, from the darkest up, auto exposure averages; the brighter rest is ignored
    #[field(default = 0.9, range(0.0, 1.0))]
    pub exposure_metered_high_fraction: f32,
    /// Share of the EV difference from middle grey auto exposure makes up (0 = the camera's EV100 alone, 1 = every
    /// picture averages middle grey)
    #[field(default = 0.5, range(0.0, 1.0))]
    pub exposure_compensated_fraction: f32,
    /// Contrast kept between areas brighter than middle grey and middle grey, with auto exposure on (1 = unchanged,
    /// lower = bright areas come down)
    #[field(default = 0.8, range(0.0, 1.0))]
    pub local_exposure_highlight_contrast_scale: f32,
    /// Contrast kept between areas darker than middle grey and middle grey, with auto exposure on (1 = unchanged,
    /// lower = shade comes up)
    #[field(default = 0.6, range(0.0, 1.0))]
    pub local_exposure_shadow_contrast_scale: f32,
    /// How much an area's brightness counts its surroundings instead of only pixels of like brightness (higher =
    /// softer steps, more halo at edges)
    #[field(default = 0.2, range(0.0, 1.0))]
    pub local_exposure_surroundings_fraction: f32,
    /// Softness of sun shadow edges where they come from the shadow map (1 = smooth over 5x5 texels, higher =
    /// softer with visible texel steps, and the shadow starts a little further from its caster)
    #[field(default = 1.0, range(1.0, 3.0))]
    pub sun_shadow_filter_scale: f32,
    /// Softness of local light shadow edges: spacing of the 3x3 shadow atlas taps in texels
    #[field(default = 1.0, range(0.5, 2.0))]
    pub local_shadow_filter_scale: f32,
    /// Samples along a sun contact shadow ray (more = fewer gaps under thin objects)
    #[field(default = 24, range(4, 64))]
    pub contact_shadow_steps: u32,
    /// How thick a contact shadow ray assumes every surface to be, in meters
    #[field(default = 0.02, range(0.001, 0.5))]
    pub contact_shadow_thickness_m: f32,
    /// Contact shadow thickness added per meter of view distance, in meters
    #[field(default = 0.008, range(0.0, 0.1))]
    pub contact_shadow_thickness_per_m: f32,
    /// Share of the current frame in the Taa result on a still image (lower = smoother, more ghosting)
    #[field(default = 0.1, range(0.05, 0.5))]
    pub taa_current_weight: f32,
    /// Taa current-frame share added where the image moves fast (higher = less smearing, more aliasing)
    #[field(default = 0.25, range(0.0, 0.45))]
    pub taa_motion_current_weight: f32,
    /// How far Taa history may differ from the current neighborhood, in standard deviations (lower = less ghosting,
    /// more flicker)
    #[field(default = 1.25, range(0.25, 4.0))]
    pub taa_history_clamp_scale: f32,
    /// Sharpening that gives back the detail Taa loses where the image moves (0 = off, a still is not touched)
    #[field(default = 0.35, range(0.0, 1.0))]
    pub taa_motion_sharpen_strength: f32,
    /// Bisection steps that sharpen a screen-space reflection hit
    #[field(default = 5, range(0, 16))]
    pub screen_reflection_refine_steps: u32,
    /// Width of the fade of screen-space reflections at the screen border, as a fraction of the screen
    #[field(default = 0.08, range(0.005, 0.5))]
    pub screen_reflection_edge_fade_fraction: f32,
    /// Screen-space reflection thickness added per meter of view distance, in meters
    #[field(default = 0.02, range(0.0, 0.2))]
    pub screen_reflection_thickness_per_m: f32,
    /// Depth difference in meters over which motion blur treats one surface as behind another
    #[field(default = 0.15, range(0.01, 2.0))]
    pub motion_blur_depth_extent_m: f32,
    /// How far fog history may differ from its neighborhood, in standard deviations (lower = less trailing, more
    /// noise)
    #[field(default = 1.25, range(0.25, 4.0))]
    pub fog_history_clamp_scale: f32,
    /// Shadowed pieces along the view ray through an analytic spot beam (more = sharper shadow shafts)
    #[field(default = 8, range(1, 32))]
    pub fog_beam_shadow_segments: u32,
    /// Shadow tests in each piece of an analytic spot beam (more = less noise)
    #[field(default = 4, range(1, 16))]
    pub fog_beam_shadow_taps: u32,
    /// Rays a GI probe traces per update, rounded to a multiple of 32 (more = steadier light)
    #[field(default = 128, range(32, 256))]
    pub gi_rays_per_probe: u32,
    /// Most of its old light a GI probe keeps where the light changed a lot (lower = follows switched lights
    /// faster)
    #[field(default = 0.8, range(0.0, 0.99))]
    pub gi_fast_history_weight: f32,
    /// Offset of the GI lookup from the surface, as a fraction of the probe spacing (higher = less self-shadowing,
    /// more light leaking)
    #[field(default = 0.3, range(0.0, 1.0))]
    pub gi_surface_bias_fraction: f32,
    /// Size in texels per cube face of the sky drawn from the three sky colors; reflections keep half of it
    #[field(default = 128, range(64, 1024))]
    pub sky_gradient_cube_resolution: u32,
    /// Size in texels per cube face of a sky panorama; mirror-like reflections keep a quarter of it
    #[field(default = 1024, range(256, 2048))]
    pub sky_panorama_cube_resolution: u32,
    /// Samples per texel when the sky and the reflection probes are blurred into rough reflections; a change bakes
    /// them again
    #[field(default = 64, range(16, 256))]
    pub sky_light_sample_count: u32,
}

#[derive(Clone, Copy, Debug, PartialEq, Reflect, NoUninit)]
#[repr(C)]
pub struct ToneCurveSettings {
    /// Neutral: brightness where highlight compression starts
    #[field(default = 0.76, range(0.0, 0.95))]
    pub neutral_compression_start_ratio: f32,
    /// Neutral: how fast compressed highlights turn white
    #[field(default = 0.15, range(0.0, 1.0))]
    pub neutral_desaturation_strength: f32,
    /// AgxPunchy: contrast power
    #[field(default = 1.35, range(0.5, 3.0))]
    pub agx_punchy_exponent: f32,
    /// AgxPunchy: saturation
    #[field(default = 1.4, range(0.0, 3.0))]
    pub agx_punchy_saturation: f32,
    /// Gt: slope of the linear section
    #[field(default = 1.0, range(0.5, 2.0))]
    pub gt_contrast: f32,
    /// Gt: where the linear section starts (below it the toe)
    #[field(default = 0.22, range(0.01, 0.9))]
    pub gt_linear_start_ratio: f32,
    /// Gt: length of the linear section (above it the shoulder)
    #[field(default = 0.4, range(0.0, 0.9))]
    pub gt_linear_length_fraction: f32,
    /// Gt: toe power (higher = deeper blacks)
    #[field(default = 1.33, range(1.0, 3.0))]
    pub gt_toe_exponent: f32,
    /// Gt: brightness added to black
    #[field(range(0.0, 0.2))]
    pub gt_pedestal_fraction: f32,
    /// Gt7: brightest output in nits (higher = later highlight compression)
    #[field(default = 250.0, range(100.0, 1000.0))]
    pub gt7_paper_white_nits: f32,
    /// Gt7: shoulder softness
    #[field(default = 0.25, range(0.0, 0.9))]
    pub gt7_shoulder_alpha: f32,
    /// Gt7: where the toe ends
    #[field(default = 0.538, range(0.05, 2.0))]
    pub gt7_toe_end_ratio: f32,
    /// Gt7: where the shoulder starts, as a fraction of the peak
    #[field(default = 0.444, range(0.05, 0.95))]
    pub gt7_linear_section_fraction: f32,
    /// Gt7: toe power (higher = deeper blacks)
    #[field(default = 1.28, range(1.0, 3.0))]
    pub gt7_toe_strength: f32,
    /// Gt7: share of the hue-keeping result (0 = per channel, 1 = hue kept)
    #[field(default = 0.6, range(0.0, 1.0))]
    pub gt7_chroma_blend: f32,
    /// Gt7: brightness relative to the peak where colors start to fade to white
    #[field(default = 0.98, range(0.0, 2.0))]
    pub gt7_chroma_fade_start_ratio: f32,
    /// Gt7: brightness relative to the peak where colors are fully white
    #[field(default = 1.16, range(0.05, 4.0))]
    pub gt7_chroma_fade_end_ratio: f32,
}

#[derive(Clone, Debug, PartialEq)]
pub struct PostProcessSettings {
    pub tone_mapper: ToneMapOperator,
    pub anti_aliasing: AntiAliasingMode,
    pub taa_reactive_current_weight: f32,
    pub auto_exposure_enabled: bool,
    pub camera_exposure_ev100: f32,
    pub exposure_compensation_ev: f32,
    pub auto_exposure_min_compensation_ev: f32,
    pub auto_exposure_max_compensation_ev: f32,
    pub exposure_adaptation_per_sec: f32,
    pub force_instant_exposure: bool,
    pub gpu_culling_enabled: bool,
    pub occlusion_culling_enabled: bool,
    pub ray_traced_shadows: bool,
    pub texture_max_anisotropy: u32,
    pub reflection_probe_resolution: u32,
    pub visualization_mode: VisualizationMode,
    pub depth_of_field: DepthOfFieldSettings,
    pub motion_blur: MotionBlurSettings,
    pub bloom: BloomSettings,
    pub color_grading: ColorGradingSettings,
    pub ambient_occlusion: AmbientOcclusionSettings,
    pub screen_reflections: ScreenReflectionSettings,
    pub gi: GiSettings,
    pub screen_effects: ScreenEffectSettings,
    pub advanced: AdvancedSettings,
    pub tone_curve: ToneCurveSettings,
}

impl Default for PostProcessSettings {
    fn default() -> Self {
        Self {
            tone_mapper: ToneMapOperator::Gt7,
            anti_aliasing: AntiAliasingMode::Taa,
            taa_reactive_current_weight: 0.75,
            auto_exposure_enabled: true,
            camera_exposure_ev100: 0.0,
            exposure_compensation_ev: 0.0,
            auto_exposure_min_compensation_ev: -2.737,
            auto_exposure_max_compensation_ev: 2.0,
            exposure_adaptation_per_sec: 3.0,
            force_instant_exposure: false,
            gpu_culling_enabled: true,
            occlusion_culling_enabled: true,
            ray_traced_shadows: true,
            texture_max_anisotropy: 8,
            reflection_probe_resolution: 128,
            visualization_mode: VisualizationMode::Lit,
            depth_of_field: DepthOfFieldSettings::default(),
            motion_blur: MotionBlurSettings::default(),
            bloom: BloomSettings::default(),
            color_grading: ColorGradingSettings::default(),
            ambient_occlusion: AmbientOcclusionSettings::default(),
            screen_reflections: ScreenReflectionSettings::default(),
            gi: GiSettings::default(),
            screen_effects: ScreenEffectSettings::default(),
            advanced: AdvancedSettings::default(),
            tone_curve: ToneCurveSettings::default(),
        }
    }
}

/// The colors of one part of a toon character, from the brightest to the darkest, and where the shades start.
#[derive(Clone, Copy, Debug, PartialEq, Reflect)]
pub struct ToonRampRow {
    /// Color of the shine, multiplied with the shine of the light. White leaves it as it is.
    #[field(default = Vec3::splat(1.0), linear_color)]
    pub highlight_tint: Vec3,
    /// Color of the lit side, multiplied with the surface's own color. White leaves it as it is.
    #[field(default = Vec3::splat(1.0), linear_color)]
    pub base_tint: Vec3,
    /// Color of the shade next to the light, multiplied with the surface's own color.
    #[field(default = Vec3::new(0.6, 0.58, 0.72), linear_color)]
    pub first_shade_tint: Vec3,
    /// Color of the darkest shade, farthest from the light, multiplied with the surface's own color.
    #[field(default = Vec3::new(0.4, 0.38, 0.55), linear_color)]
    pub second_shade_tint: Vec3,
    /// How much of the surface is in shade. 0.5 puts the edge halfway round from the light.
    #[field(default = 0.5, range(0.0, 1.0), advanced)]
    pub first_shade_amount_ratio: f32,
    /// How soft the edge of the shade is. Near 0 cuts it sharp, as in cel animation.
    #[field(default = 0.045, range(0.0, 1.0), slider(0.0, 0.3), advanced)]
    pub first_shade_softness_ratio: f32,
    /// How much of the surface is in the darkest shade. 0 turns it off.
    #[field(default = 0.18, range(0.0, 1.0), advanced)]
    pub second_shade_amount_ratio: f32,
    /// How soft the edge of the darkest shade is.
    #[field(default = 0.1, range(0.0, 1.0), slider(0.0, 0.3), advanced)]
    pub second_shade_softness_ratio: f32,
}

#[derive(Clone, Copy, Debug, PartialEq, Reflect)]
pub struct ToonLightParams {
    /// Brightness of the sun and moon on characters.
    #[field(default = 1.0, at_least = 0.0, slider(0.0, 2.0))]
    pub direct_scale: f32,
    /// Brightness of the sky and the surroundings on characters. Raise it to lift dark shadows.
    #[field(default = 1.0, at_least = 0.0, slider(0.0, 2.0))]
    pub ambient_scale: f32,
    /// How much the shade takes the color of the sky instead of the sun's, so that it follows the time of day.
    #[field(range(0.0, 1.0))]
    pub shade_sky_color_blend: f32,
    /// How much skin keeps its warm color under blue light such as moonlight.
    #[field(range(0.0, 1.0), advanced)]
    pub skin_warming_ratio: f32,
    /// Most light a character takes, as a share of what shows as white. Lower it when faces wash out.
    #[field(default = 1.0, at_least = 0.001, slider(0.1, 2.0), advanced)]
    pub max_ratio: f32,
    /// Least light a shadow keeps.
    #[field(at_least = 0.0, slider(0.0, 1.0), advanced)]
    pub min_shadow_ratio: f32,
    /// How bright the side away from the light may get, as a share of the shade colors.
    #[field(default = 0.35, range(0.0, 1.0), advanced)]
    pub far_side_shadow_ratio: f32,
    /// How dark creases and corners get.
    #[field(default = 0.5, range(0.0, 1.0), advanced)]
    pub screen_ao_strength: f32,
    /// How much overlapping lamps leave a character only as bright as the brightest of them.
    #[field(default = 0.8, range(0.0, 1.0), advanced)]
    pub local_value_preserve_blend: f32,
    /// How evenly the surroundings light a character from every side.
    #[field(default = 0.75, range(0.0, 1.0), advanced)]
    pub ibl_flatten_blend: f32,
    /// How much the light of the surroundings comes from the camera's side.
    #[field(default = 0.35, range(0.0, 1.0), advanced)]
    pub indirect_camera_pull_blend: f32,
    /// How much the surroundings light the head as if it were a ball.
    #[field(default = 1.0, range(0.0, 1.0), advanced)]
    pub indirect_head_spherical_blend: f32,
    /// Most color the surroundings may give clothes and hair.
    #[field(default = 0.45, range(0.0, 1.0), advanced)]
    pub indirect_max_saturation: f32,
    /// Most color the surroundings may give skin.
    #[field(default = 0.6, range(0.0, 1.0), advanced)]
    pub indirect_skin_saturation: f32,
    /// Least brightness the surroundings give, as a share of their average.
    #[field(default = 0.6, range(0.0, 1.0), advanced)]
    pub indirect_min_value_ratio: f32,
    /// Most brightness the surroundings give, as a share of their average.
    #[field(default = 1.25, at_least = 1.0, slider(1.0, 4.0), advanced)]
    pub indirect_max_value_ratio: f32,
}

#[derive(Clone, Copy, Debug, PartialEq, Reflect)]
pub struct ToonSkinGlowParams {
    /// How much light seems to glow through the skin where a shadow begins.
    #[field(default = 0.22, at_least = 0.0, slider(0.0, 1.0))]
    pub strength: f32,
    /// Color of that glow.
    #[field(default = Vec3::new(1.0, 0.42, 0.3), linear_color)]
    pub tint: Vec3,
}

#[derive(Clone, Copy, Debug, PartialEq, Reflect)]
pub struct ToonRimParams {
    /// Draws a bright edge along the character.
    #[field(default = true)]
    pub enabled: bool,
    /// How bright the edge is.
    #[field(default = 0.55, at_least = 0.0, slider(0.0, 3.0))]
    pub strength: f32,
    /// How wide the edge is, in pixels of a 1080p picture.
    #[field(default = 3.5, range(0.0, 64.0), slider(0.0, 12.0))]
    pub width_pixels: f32,
    /// Color of the edge.
    #[field(default = Vec3::new(1.0, 0.97, 0.92), linear_color)]
    pub color: Vec3,
    /// How much of the edge is left on the side away from the light.
    #[field(default = 0.35, range(0.0, 1.0), advanced)]
    pub shadow_side_scale: f32,
    /// How much the edge keeps to the side the light comes from.
    #[field(default = 1.0, range(0.0, 1.0), advanced)]
    pub light_facing_blend: f32,
    /// How much of the edge black surfaces show. Lower it when black clothes look gray at the edge.
    #[field(default = 1.0, range(0.0, 1.0), advanced)]
    pub black_surface_scale: f32,
    /// Darkens the edge where the light does not reach it.
    #[field(default = 0.12, range(0.0, 1.0), advanced)]
    pub dark_strength: f32,
    /// Higher keeps the edge closer to the outline.
    #[field(default = 2.0, range(0.25, 16.0), advanced)]
    pub fresnel_exponent: f32,
    /// How far behind the character the background must be for the edge to show.
    #[field(default = 0.06, at_least = 0.001, slider(0.001, 0.5), advanced)]
    pub depth_threshold_m: f32,
}

#[derive(Clone, Copy, Debug, PartialEq, Reflect)]
pub struct ToonFaceParams {
    /// How soft the edge of the shadow on the face is, for faces with a shadow map (face_sdf).
    #[field(default = 0.04, range(0.0, 1.0), slider(0.0, 0.3))]
    pub sdf_softness_ratio: f32,
    /// How strong the drawn line of the nose is, for faces whose map holds one.
    #[field(default = 0.45, range(0.0, 1.0))]
    pub nose_line_strength: f32,
    /// How much a face without a shadow map is shaded as a ball, which hides bumps.
    #[field(default = 0.8, range(0.0, 1.0), advanced)]
    pub spherical_normal_blend: f32,
    /// Height of the middle of the face above the head bone.
    #[field(default = 0.085, slider(-0.2, 0.3), advanced)]
    pub center_height_m: f32,
    /// Size of the face, from its middle to its edge.
    #[field(default = 0.13, at_least = 0.001, slider(0.05, 0.4), advanced)]
    pub radius_m: f32,
}

#[derive(Clone, Copy, Debug, PartialEq, Reflect)]
pub struct ToonBangsShadowParams {
    /// Draws the shadow the bangs cast on the face.
    #[field(default = true)]
    pub enabled: bool,
    /// How dark that shadow is.
    #[field(default = 0.55, range(0.0, 1.0))]
    pub strength: f32,
    /// How far the shadow reaches from the hair, in pixels of a 1080p picture.
    #[field(default = 7.0, range(0.0, 64.0), slider(0.0, 24.0))]
    pub offset_pixels: f32,
    /// Hair farther in front of the face than this casts no such shadow.
    #[field(default = 0.12, at_least = 0.001, slider(0.001, 0.5), advanced)]
    pub max_depth_m: f32,
}

#[derive(Clone, Copy, Debug, PartialEq, Reflect)]
pub struct ToonHairShineParams {
    /// Brightness of the shine band on the hair.
    #[field(default = 0.2, at_least = 0.0, slider(0.0, 1.0))]
    pub strength: f32,
    /// Higher makes the shine band thinner and sharper.
    #[field(default = 220.0, at_least = 1.0, slider(1.0, 500.0))]
    pub exponent: f32,
    /// Moves the shine band along the hair.
    #[field(default = 0.12, slider(-0.5, 0.5))]
    pub shift_ratio: f32,
    /// How far the shine band splits into pointed teeth along the strands.
    #[field(range(0.0, 1.0))]
    pub strand_split: f32,
    /// How strongly fine strands show in the shine.
    #[field(range(0.0, 1.0))]
    pub fine_strand_strength: f32,
    /// Brightness of the wide, soft second band in the hair's own color.
    #[field(default = 0.06, at_least = 0.0, slider(0.0, 1.0), advanced)]
    pub secondary_strength: f32,
    /// Higher makes the second band thinner.
    #[field(default = 40.0, at_least = 1.0, slider(1.0, 200.0), advanced)]
    pub secondary_exponent: f32,
    /// Moves the second band along the hair.
    #[field(default = -0.18, slider(-0.5, 0.5), advanced)]
    pub secondary_shift_ratio: f32,
    /// How much the shine follows a ball around the head instead of each lock.
    #[field(default = 0.65, range(0.0, 1.0), advanced)]
    pub spherical_blend: f32,
    /// How much the shade on the hair follows a ball around the head instead of each lock.
    #[field(range(0.0, 1.0), advanced)]
    pub shade_spherical_blend: f32,
    /// How much the shine stays in place when the camera moves.
    #[field(default = 0.3, range(0.0, 1.0), advanced)]
    pub view_lock_blend: f32,
}

#[derive(Clone, Copy, Debug, PartialEq, Reflect)]
pub struct ToonEyesParams {
    /// Brightness of the light spot in the eyes.
    #[field(default = 1.4, at_least = 0.0, slider(0.0, 4.0))]
    pub highlight_strength: f32,
    /// How bright the eyes stay when the face is in shadow.
    #[field(default = 0.72, range(0.0, 1.0))]
    pub always_lit_ratio: f32,
    /// How far the eyes are built up of layers as in Japanese animation: the shade of the lid, a deep pupil and
    /// light gathered in the iris.
    #[field(range(0.0, 1.0))]
    pub layers_blend: f32,
    /// Higher makes the light spot smaller.
    #[field(default = 180.0, at_least = 1.0, slider(1.0, 500.0), advanced)]
    pub highlight_exponent: f32,
    /// How deep the iris seems to lie in the eye, for materials that turn Eye Parallax on.
    #[field(default = 0.012, range(-0.25, 0.25), slider(-0.05, 0.05), advanced)]
    pub parallax_depth_uv: f32,
}

#[derive(Clone, Copy, Debug, PartialEq, Reflect)]
pub struct ToonEyesThroughHairParams {
    /// Shows the eyes and brows faintly through the hair in front of them.
    #[field(default = true)]
    pub enabled: bool,
    /// How clearly brows, eyelashes and the eye line show through.
    #[field(default = 0.45, range(0.0, 1.0))]
    pub brow_opacity: f32,
    /// How clearly the eyes show through.
    #[field(default = 0.2, range(0.0, 1.0))]
    pub eye_opacity: f32,
    /// Hair farther in front of the eyes than this hides them.
    #[field(default = 0.18, range(0.01, 2.0), advanced)]
    pub max_depth_m: f32,
    /// How far the face may turn sideways before the eyes stop showing through.
    #[field(default = 70.0, range(5.0, 90.0), advanced)]
    pub horizontal_angle_deg: f32,
    /// How far the face may tilt up or down before the eyes stop showing through.
    #[field(default = 45.0, range(5.0, 90.0), advanced)]
    pub vertical_angle_deg: f32,
}

#[derive(Clone, Copy, Debug, PartialEq, Reflect)]
pub struct ToonShineParams {
    /// Brightness of highlights on skin, cloth and metal.
    #[field(default = 0.85, at_least = 0.0, slider(0.0, 2.0))]
    pub specular_strength: f32,
    /// How strongly metal shows its painted reflection.
    #[field(default = 0.65, range(0.0, 1.0))]
    pub mat_cap_strength: f32,
    /// Soft glow on the edges of cloth whose material turns Fabric Sheen on.
    #[field(default = 0.35, range(0.0, 2.0))]
    pub fabric_sheen_strength: f32,
    /// How far cloth takes its feel from its roughness: rough wool gets a soft shade, smooth leather reflects.
    #[field(range(0.0, 1.0))]
    pub fabric_roughness_look_blend: f32,
    /// Light that cloth fibers return whatever their color, so that black cloth keeps its form.
    #[field(range(0.0, 1.0), advanced)]
    pub fabric_fiber_ratio: f32,
    /// How much of the metal's reflection is left in shadow.
    #[field(default = 0.55, range(0.0, 1.0), advanced)]
    pub mat_cap_shadow_scale: f32,
    /// Darkens the edges of that cloth.
    #[field(default = 0.25, range(0.0, 1.0), advanced)]
    pub fabric_rim_darkening_strength: f32,
}

#[derive(Clone, Copy, Debug, PartialEq, Reflect)]
pub struct ToonOutlineParams {
    /// Draws a line around the character.
    #[field(default = true)]
    pub enabled: bool,
    /// How thick the line is, in pixels of a 1080p picture. The line stops growing at Max Width, so raise both when
    /// a thicker line does not show.
    #[field(default = 1.6, range(0.0, 32.0), slider(0.0, 5.0))]
    pub width_pixels: f32,
    /// The thickest the line gets on the character itself, in meters. It keeps a far character from being drawn all
    /// in line.
    #[field(default = 0.004, at_least = 0.0, slider(0.0, 0.02))]
    pub max_width_m: f32,
    /// Color the line takes on. The line is a darker version of the surface it surrounds, multiplied by this.
    #[field(default = Vec3::new(0.28, 0.22, 0.26), linear_color)]
    pub tint: Vec3,
    /// Distance from the camera where the line starts to thin out.
    #[field(default = 14.0, at_least = 0.0, slider(0.0, 50.0), advanced)]
    pub fade_start_m: f32,
    /// Distance over which the line thins out to nothing.
    #[field(default = 24.0, at_least = 0.01, slider(0.01, 50.0), advanced)]
    pub fade_length_m: f32,
    /// Pushes the line behind the surface, so that it does not show inside the face or the clothes.
    #[field(default = 0.0006, range(0.0, 0.05), slider(0.0, 0.005), advanced)]
    pub depth_bias_ndc: f32,
    /// How much the line only grows sideways on the screen: 0 grows toward the camera too, 1 not at all.
    #[field(default = 0.6, range(0.0, 1.0), advanced)]
    pub flatten_view_z_blend: f32,
}

/// What the toon look sets besides the shadow colors, one group per part of the character.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct ToonShadingParams {
    pub light: ToonLightParams,
    pub skin_glow: ToonSkinGlowParams,
    pub rim: ToonRimParams,
    pub face: ToonFaceParams,
    pub bangs_shadow: ToonBangsShadowParams,
    pub hair_shine: ToonHairShineParams,
    pub eyes: ToonEyesParams,
    pub eyes_through_hair: ToonEyesThroughHairParams,
    pub shine: ToonShineParams,
    pub outline: ToonOutlineParams,
}

#[derive(Clone, Debug, Default, PartialEq)]
pub struct ToonSettings {
    pub shading: ToonShadingParams,
    /// Of each `PartRole`.
    pub ramp_rows: [ToonRampRow; PartRole::ALL.len()],
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct LocalLightSettings {
    pub max_shadowed_lights: u32,
    pub shadow_atlas_resolution: u32,
}

impl Default for LocalLightSettings {
    fn default() -> Self {
        Self {
            max_shadowed_lights: 8,
            shadow_atlas_resolution: 4096,
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct DecalSettings {
    pub max_decals: u32,
}

impl Default for DecalSettings {
    fn default() -> Self {
        Self { max_decals: 256 }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Reflect)]
pub struct VolumetricSettings {
    pub enabled: bool,
    #[field(range(0.0, 10.0), slider(0.0, 0.2))]
    pub density_per_m: f32,
    #[field(range(0.0, 10.0), slider(0.0, 0.2))]
    pub height_density_per_m: f32,
    #[field(slider(-50.0, 50.0))]
    pub base_height_m: f64,
    #[field(default = 0.5, range(0.0, 100.0), slider(0.0, 2.0))]
    pub height_falloff_per_m: f32,
    #[field(default = Vec3::splat(1.0), linear_color)]
    pub albedo: Vec3,
    #[field(default = 0.3, range(-0.95, 0.95), advanced)]
    pub anisotropy: f32,
    #[field(default = 1.0, range(0.0, 100.0), slider(0.0, 10.0))]
    pub sun_scatter_scale: f32,
    #[field(default = 1.0, range(0.0, 100.0), slider(0.0, 10.0), advanced)]
    pub local_light_scatter_scale: f32,
    #[field(advanced)]
    pub ambient_radiance_nits: Vec3,
    #[field(default = 64.0, range(1.0, 2000.0), slider(1.0, 500.0))]
    pub max_distance_m: f32,
    #[field(default = 8, range(4, 32), advanced)]
    pub froxel_tile_size_pixels: u32,
    #[field(default = 48, range(8, 256), advanced)]
    pub froxel_slices: u32,
    #[field(default = 0.85, range(0.0, 0.98), advanced)]
    pub temporal_blend: f32,
    pub spot_beams_enabled: bool,
    #[field(default = 8, range(0, 64), advanced)]
    pub beam_max_lights: u32,
    #[field(default = 24, range(4, 128), advanced)]
    pub beam_steps: u32,
    /// How beams are drawn: Analytic (default) or Raymarch (quality reference)
    #[field(default = SpotBeamMethod::Analytic, advanced)]
    pub beam_method: SpotBeamMethod,
}

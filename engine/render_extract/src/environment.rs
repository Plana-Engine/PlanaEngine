use plana_core::angle::Degrees;
use plana_core::math::{FloatExt, Vec3};
use plana_render::settings::{SkyColorFactors, VolumetricSettings};
use plana_world::components::Environment;
use plana_world::{Component, Reflect};

/// Volumetric fog of the scene: froxel in-scatter (sun + clustered local lights), height fog, spot beams.
#[derive(Clone, Debug, PartialEq, Reflect, Component)]
#[component(root_only, requires(Environment))]
pub struct Fog {
    #[field(flatten)]
    pub fog: VolumetricSettings,
}

impl Fog {
    pub fn to_settings(&self) -> VolumetricSettings {
        let has_density = self.fog.density_per_m > 0.0 || self.fog.height_density_per_m > 0.0;
        VolumetricSettings {
            enabled: self.fog.enabled && has_density,
            ..self.fog
        }
    }
}

/// Draws the sky from the air of an Earth-like planet and the direction of the sun, which also colors the sunlight.
/// illuminance_lux of the sun is then its light above the air (about 128000), and of the Environment only ground_color is
/// used.
#[derive(Clone, Debug, PartialEq, Reflect, Component)]
#[component(root_only, requires(Environment))]
pub struct SkyAtmosphere {
    /// How much dust and moisture the air holds: 1 = a clear day, 5 = hazy
    #[field(default = 1.0, range(0.0, 50.0), slider(0.0, 10.0))]
    pub haze_scale: f32,
    /// Height of the world's y = 0 above the sea
    #[field(range(0.0, 20000.0), slider(0.0, 4000.0))]
    pub ground_height_m: f32,
}

/// Clouds that drift with the wind of the Environment
#[derive(Clone, Debug, PartialEq, Reflect, Component)]
#[component(root_only, requires(Environment))]
pub struct Clouds {
    /// Share of the sky that they hide (0 = none, 1 = closed); they dim the sun by the same share
    #[field(range(0.0, 1.0))]
    pub cover_ratio: f32,
    /// Share of the daylight that comes through them
    #[field(default = 0.5, range(0.0, 1.0))]
    pub transmittance_ratio: f32,
    /// The color that light takes inside them; its brightness does not count
    #[field(default = Vec3::new(0.72, 0.98, 1.45), linear_color)]
    pub color: Vec3,
}

/// Gives the sky of SkyAtmosphere a painted look: its colors are multiplied by these factors, and 1 leaves them as in
/// nature. high_sun holds from 30 degrees above the horizon, low_sun at 3 degrees and set_sun from 6 degrees below it;
/// between them the factors blend. The light on the ground and on the clouds follows.
#[derive(Clone, Debug, PartialEq, Reflect, Component)]
#[component(root_only, requires(SkyAtmosphere))]
pub struct SkyColors {
    #[field(flatten)]
    pub high_sun: SkyColorFactors,
    #[field(flatten)]
    pub low_sun: SkyColorFactors,
    #[field(flatten)]
    pub set_sun: SkyColorFactors,
}

impl SkyColors {
    pub fn at_sun_height(&self, elevation: Degrees) -> SkyColorFactors {
        const HIGH_DEG: f32 = 30.0;
        const LOW_DEG: f32 = 3.0;
        const SET_DEG: f32 = -6.0;
        let (from, to, share) = if elevation.0 > LOW_DEG {
            (
                &self.low_sun,
                &self.high_sun,
                elevation.0.smoothstep(LOW_DEG, HIGH_DEG),
            )
        } else {
            (
                &self.set_sun,
                &self.low_sun,
                elevation.0.smoothstep(SET_DEG, LOW_DEG),
            )
        };
        let blend = |of: fn(&SkyColorFactors) -> Vec3| of(from).lerp(of(to), share);
        SkyColorFactors {
            zenith_factor: blend(|factors| factors.zenith_factor),
            horizon_factor: blend(|factors| factors.horizon_factor),
            toward_sun_factor: blend(|factors| factors.toward_sun_factor),
            sunlight_factor: blend(|factors| factors.sunlight_factor),
        }
    }
}

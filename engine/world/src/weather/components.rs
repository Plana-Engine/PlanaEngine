use crate::{Component, Reflect, Resource};
use plana_core::math::Vec3;

use super::WeatherKey;

/// The weather of the whole scene; one per scene. Clouds, sunlight, fog, rain, snow, wind and wet or snowy ground
/// follow by themselves. Start from a prefab in engine://prefabs/weather/ (rain, storm, snow and more) and change any
/// value, also while the game runs: rain with snow_per_hour_mm 3 is sleet, a clear sky with puddle_fill_ratio 1 is the
/// street after the rain
#[derive(Clone, Debug, PartialEq, Reflect, Component)]
pub struct Weather {
    /// Share of the sky that clouds hide (0 = none, 1 = closed); they dim the sun by the same share
    #[field(range(0.0, 1.0))]
    pub cloud_cover_ratio: f32,
    /// Share of the daylight that comes through the clouds
    #[field(default = 0.5, range(0.0, 1.0))]
    pub cloud_transmittance_ratio: f32,
    /// The color that light takes inside the clouds; its brightness does not count
    #[field(default = Vec3::new(0.72, 0.98, 1.45), linear_color)]
    pub cloud_color: Vec3,
    /// Rainfall in mm per hour (light 2, moderate 8, violent 50)
    #[field(at_least = 0.0)]
    pub rain_per_hour_mm: f32,
    /// Snowfall in mm of melted water per hour (light 1, heavy 5)
    #[field(at_least = 0.0)]
    pub snow_per_hour_mm: f32,
    /// Fog per meter; one sees about 3.9 / density meters far
    #[field(at_least = 0.0, step = 0.001)]
    pub fog_density_per_m: f32,
    /// Blown sand per meter; one sees about 3.9 / density meters far
    #[field(at_least = 0.0, step = 0.001)]
    pub dust_density_per_m: f32,
    /// Wind that this weather adds to the scene's, in meters per second
    #[field(at_least = 0.0)]
    pub wind_speed_mps: f32,
    /// Lightning flashes per second, on average
    #[field(at_least = 0.0)]
    pub lightnings_per_sec: f32,
    /// Keeps open ground this wet, whatever falls (0 = dry, 1 = soaked); unset follows the rain
    #[field(range(0.0, 1.0))]
    pub ground_wetness_ratio: Option<f32>,
    /// Keeps the puddles this full, whatever falls (0 = none, 1 = full); unset follows the rain
    #[field(range(0.0, 1.0))]
    pub puddle_fill_ratio: Option<f32>,
    /// Keeps this much snow on open ground, whatever falls (0 = bare, 1 = white); unset follows the snow
    #[field(range(0.0, 1.0))]
    pub snow_cover_ratio: Option<f32>,
    /// How deep the snow lies where it covers the ground; feet sink into it, and terrain rises by it
    #[field(default = 0.1, range(0.0, 1.0))]
    pub snow_depth_m: f32,
    /// Seconds that a change of the values above takes; snow and puddles take longer to come and go
    #[field(default = 20.0, at_least = 0.0)]
    pub change_sec: f32,
}

/// How fast the ground follows the weather
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(tuning = "weather")]
pub struct WeatherTuning {
    /// Seconds of rain until dry ground is wet
    #[field(default = 20.0, at_least = 0.1)]
    pub ground_wet_sec: f32,
    /// Seconds without rain until wet ground is dry
    #[field(default = 150.0, at_least = 0.1)]
    pub ground_dry_sec: f32,
    /// Seconds of rain until the puddles are full
    #[field(default = 70.0, at_least = 0.1)]
    pub puddle_fill_sec: f32,
    /// Seconds without rain until full puddles are gone
    #[field(default = 300.0, at_least = 0.1)]
    pub puddle_dry_sec: f32,
    /// Seconds of snowfall until open ground is white
    #[field(default = 90.0, at_least = 0.1)]
    pub snow_cover_sec: f32,
    /// Seconds without snowfall until white ground is bare; rain melts it twice as fast
    #[field(default = 150.0, at_least = 0.1)]
    pub snow_melt_sec: f32,
    /// Seconds of snowfall until the marks that feet and bodies left in the snow are full again
    #[field(default = 120.0, at_least = 0.1)]
    pub snow_mark_fill_sec: f32,
}

/// The weather at this moment, on its way to what the scene asks for
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = WeatherKey, runtime_of = Weather)]
pub struct WeatherRuntime {
    pub started: bool,
    /// What the scene asks for
    pub following: Weather,
    /// How long the change to it still takes
    pub change_left_sec: f32,
    pub now: Weather,
    pub age_sec: f64,
    /// How strong the wind is at this moment, around 1
    #[field(default = 1.0)]
    pub gust_scale: f32,
    /// How strong the rain and the snow are at this moment, around 1
    #[field(default = 1.0)]
    pub spell_scale: f32,
    pub ground_wetness_ratio: f32,
    pub puddle_fill_ratio: f32,
    pub snow_cover_ratio: f32,
    /// How much snow fell into the marks on the ground since the start
    pub fallen_snow_m: f32,
    /// How far a drop has moved since the start, wrapped to `TRAVEL_PERIOD_M` on each axis
    pub rain_travel_m: Vec3,
    /// The same for a flake
    pub snow_travel_m: Vec3,
    /// The same for the air
    pub air_travel_m: Vec3,
    /// The same for the clouds, wrapped to `CLOUD_TRAVEL_PERIOD_M`
    pub cloud_travel_m: Vec3,
    pub cloud_velocity_mps: Vec3,
    pub rain_velocity_mps: Vec3,
    pub snow_velocity_mps: Vec3,
    pub wind_velocity_mps: Vec3,
    /// Of the latest lightning; counts on until the next
    #[field(default = 1.0e6)]
    pub lightning_age_sec: f32,
    pub lightning_bearing_rad: f32,
    #[field(default = 1000.0)]
    pub lightning_distance_m: f32,
    pub lightning_seed: u32,
}

impl WeatherRuntime {
    pub const TRAVEL_PERIOD_M: f32 = 1024.0;
    /// The clouds of a closed sky never repeat and jump where this wraps, so it takes hours of wind to get there. Single
    /// clouds repeat many times on the way.
    pub const CLOUD_TRAVEL_PERIOD_M: f32 = 360_000.0;

    /// Of open ground at this moment. Thin snow leaves bare patches before it gains height.
    pub fn snow_depth_m(&self) -> f32 {
        self.now.snow_depth_m * self.snow_cover_ratio * self.snow_cover_ratio
    }
}

/// How bright a lightning is at an age, from 0 to 1. The strokes of one lightning flicker.
pub fn lightning_brightness(age_sec: f32, seed: u32) -> f32 {
    const LONGEST_SEC: f32 = 0.8;
    const STROKE_FADE_SEC: f32 = 0.045;
    if !(0.0..=LONGEST_SEC).contains(&age_sec) {
        return 0.0;
    }
    let mut brightness = 0.0_f32;
    let mut stroke_start_sec = 0.0;
    for stroke in 0..=seed % 4 {
        let varied = ((seed >> (4 + stroke * 5)) & 31) as f32 / 31.0;
        if age_sec >= stroke_start_sec {
            let strength = if stroke == 0 {
                1.0
            } else {
                0.35 + 0.5 * varied
            };
            let fade = (-(age_sec - stroke_start_sec) / STROKE_FADE_SEC).exp();
            brightness = brightness.max(strength * fade);
        }
        stroke_start_sec += 0.05 + 0.12 * varied;
    }
    brightness
}

//! The sky, the air and the weather.

use plana_core::angle::{Degrees, Radians};
use plana_core::math::{Quat, Vec2, Vec3};
use plana_render::scene::RenderScene;
use plana_render::settings::{
    CLOUD_TILE_KM, SkyAtmosphereSettings, SkyColorFactors, WORLD_PATTERN_PERIOD_M, WeatherSettings,
    Wind,
};
use plana_render::sky_atmosphere::{light_through_atmosphere, radius_km_at};
use plana_world::SystemParam;
use plana_world::components::Environment;
use plana_world::query::Query;
use plana_world::weather::{WeatherRuntime, lightning_brightness};

use crate::environment::{Fog, SkyAtmosphere, SkyColors};
use crate::frame::Frame;

const _: () = {
    assert!(WeatherRuntime::TRAVEL_PERIOD_M as u32 == WORLD_PATTERN_PERIOD_M);
    let cloud_period_m = WeatherRuntime::CLOUD_TRAVEL_PERIOD_M as u32;
    assert!(cloud_period_m.is_multiple_of(CLOUD_TILE_KM * 1000));
};

type SceneEnvironment = (
    &'static Environment,
    Option<&'static SkyAtmosphere>,
    Option<&'static SkyColors>,
    Option<&'static Fog>,
);

#[derive(SystemParam)]
pub(crate) struct Sky<'w> {
    environments: Query<'w, SceneEnvironment>,
    weather: Query<'w, &'static WeatherRuntime>,
}

impl Sky<'_> {
    /// Needs the sun and the exposure of the scene.
    pub fn extract(&self, frame: &Frame, scene: &mut RenderScene) {
        let exposure = scene.camera_exposure;
        let fog = if let Some((environment, atmosphere, colors, fog)) = self.environments.first() {
            let sky = &mut scene.environment;
            sky.sky_zenith_color = environment.sky_zenith_color;
            sky.sky_horizon_color = environment.sky_horizon_color;
            sky.ground_color = environment.ground_color;
            sky.sky_intensity = environment.sky_luminance_nits * exposure;
            environment
                .sky_texture_path
                .as_str()
                .clone_into(&mut sky.sky_texture_path);
            sky.sky_yaw_radians = Radians::from(environment.sky_yaw_deg).0;
            scene.wind = wind_of(environment, frame);
            if let Some(atmosphere) = atmosphere {
                light_through_air(atmosphere, colors, scene);
            }
            fog.cloned().unwrap_or_default()
        } else {
            let environment = Environment::default();
            scene.environment.sky_intensity = environment.sky_luminance_nits * exposure;
            scene.wind = wind_of(&environment, frame);
            Fog::default()
        };
        scene.volumetrics = fog.to_settings();
        scene.volumetrics.ambient_radiance_nits =
            scene.volumetrics.ambient_radiance_nits * exposure;
        if let Some(weather) = self.weather.first() {
            show_weather(weather, frame, scene);
        }
    }
}

fn wind_of(environment: &Environment, frame: &Frame) -> Wind {
    let toward = environment.wind_direction();
    Wind {
        velocity_mps: Vec2::new(toward.x, toward.z) * environment.wind_speed_mps.max(0.0),
        gustiness: environment.wind_gust_strength.clamp(0.0, 1.0),
        time_sec: frame.drawn_time_sec().max(0.0) as f32,
    }
}

fn light_through_air(
    atmosphere: &SkyAtmosphere,
    colors: Option<&SkyColors>,
    scene: &mut RenderScene,
) {
    let sun_height = scene.direction_to_sun.y;
    let elevation = Degrees::from(Radians(sun_height.clamp(-1.0, 1.0).asin()));
    let air = SkyAtmosphereSettings {
        haze_scale: atmosphere.haze_scale,
        ground_height_m: atmosphere.ground_height_m,
        colors: colors.map_or_else(SkyColorFactors::default, |colors| {
            colors.at_sun_height(elevation)
        }),
    };
    let sky = &mut scene.environment;
    // The sky is lit by the same sun as the ground, but from above the air.
    sky.sky_intensity = sky.sun_intensity;
    sky.sun_color = sky.sun_color
        * air.colors.sunlight_factor
        * light_through_atmosphere(air.haze_scale, radius_km_at(&air, 0.0), sun_height);
    sky.sky_atmosphere = Some(air);
}

fn show_weather(weather: &WeatherRuntime, frame: &Frame, scene: &mut RenderScene) {
    const LIGHTNING_LUX_AT_ONE_KM: f32 = 9000.0;
    let now = &weather.now;
    let sky = &mut scene.environment;
    sky.cloud_cover = now.cloud_cover_ratio;
    sky.cloud_transmittance = now.cloud_transmittance_ratio;
    sky.cloud_color = now.cloud_color;

    let behind_sec = frame.behind_sec();
    let lightning_km = weather.lightning_distance_m * 0.001;
    let lightning_age_sec = weather.lightning_age_sec - behind_sec;
    let lightning_lux = LIGHTNING_LUX_AT_ONE_KM / (lightning_km * lightning_km)
        * lightning_brightness(lightning_age_sec, weather.lightning_seed);
    let to_lightning = Quat::from_axis_angle(Vec3::UP, weather.lightning_bearing_rad);
    scene.weather = WeatherSettings {
        rain_mm_per_hour: now.rain_per_hour_mm * weather.spell_scale,
        snow_mm_per_hour: now.snow_per_hour_mm * weather.spell_scale,
        rain_travel_m: weather.rain_travel_m - weather.rain_velocity_mps * behind_sec,
        snow_travel_m: weather.snow_travel_m - weather.snow_velocity_mps * behind_sec,
        air_travel_m: weather.air_travel_m - weather.wind_velocity_mps * behind_sec,
        cloud_travel_m: weather.cloud_travel_m - weather.cloud_velocity_mps * behind_sec,
        rain_velocity_mps: weather.rain_velocity_mps,
        snow_velocity_mps: weather.snow_velocity_mps,
        wind_velocity_mps: weather.wind_velocity_mps,
        fog_density_per_m: now.fog_density_per_m * weather.spell_scale,
        dust_density_per_m: now.dust_density_per_m * weather.gust_scale,
        ground_wetness: weather.ground_wetness_ratio,
        puddle_fill: weather.puddle_fill_ratio,
        snow_cover: weather.snow_cover_ratio,
        lightning_illuminance: lightning_lux * scene.camera_exposure,
        lightning_direction: to_lightning * Vec3::FORWARD,
        lightning_distance_m: weather.lightning_distance_m,
        lightning_seed: weather.lightning_seed,
    };
    let wind = weather.wind_velocity_mps;
    scene.wind.velocity_mps += Vec2::new(wind.x, wind.z);
}

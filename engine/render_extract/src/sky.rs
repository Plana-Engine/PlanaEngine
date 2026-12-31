//! The sky, the air and the clouds.

use plana_core::angle::{Degrees, Radians};
use plana_core::math::{DVec3, Vec2};
use plana_render::scene::RenderScene;
use plana_render::settings::{CLOUD_TILE_KM, SkyAtmosphereSettings, SkyColorFactors, Wind};
use plana_render::sky_atmosphere::{light_through_atmosphere, radius_km_at};
use plana_world::SystemParam;
use plana_world::components::Environment;
use plana_world::query::Query;

use crate::environment::{Clouds, Fog, SkyAtmosphere, SkyColors};
use crate::frame::Frame;

type SceneEnvironment = (
    &'static Environment,
    Option<&'static SkyAtmosphere>,
    Option<&'static SkyColors>,
    Option<&'static Clouds>,
    Option<&'static Fog>,
);

#[derive(SystemParam)]
pub(crate) struct Sky<'w> {
    environments: Query<'w, SceneEnvironment>,
}

impl Sky<'_> {
    /// Needs the sun and the exposure of the scene.
    pub fn extract(&self, frame: &Frame, scene: &mut RenderScene) {
        let exposure = scene.camera_exposure;
        let fog = if let Some((environment, atmosphere, colors, clouds, fog)) =
            self.environments.first()
        {
            let sky = &mut scene.environment;
            sky.sky_zenith_color = environment.sky_zenith_color;
            sky.sky_horizon_color = environment.sky_horizon_color;
            sky.ground_color = environment.ground_color;
            sky.sky_intensity = environment.sky_luminance_nits * exposure;
            sky.sky_texture_path
                .clone_from(&environment.sky_texture_path);
            sky.sky_yaw_radians = Radians::from(environment.sky_yaw_deg).0;
            scene.wind = wind_of(environment, frame);
            scene.snow_depth_m = environment.snow_depth_m;
            if let Some(clouds) = clouds {
                show_clouds(clouds, environment, frame, scene);
            }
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
        scene.volumetrics.ambient_radiance_nits *= exposure;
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

fn show_clouds(clouds: &Clouds, environment: &Environment, frame: &Frame, scene: &mut RenderScene) {
    /// The air is never still at the height of the clouds.
    const SPEED_MPS: f64 = 10.0;
    // Single clouds repeat after a tile. Those of a closed sky never do and jump here, so it takes hours to get there.
    const PERIOD_M: f64 = 10_000.0 * CLOUD_TILE_KM as f64;
    let sky = &mut scene.environment;
    sky.cloud_cover = clouds.cover_ratio;
    sky.cloud_transmittance = clouds.transmittance_ratio;
    sky.cloud_color = clouds.color;
    let travelled_m = frame.drawn_time_sec() * SPEED_MPS;
    let travel_m = DVec3::from(environment.wind_direction()) * travelled_m;
    scene.cloud_travel_m = travel_m.rem_euclid(DVec3::splat(PERIOD_M)).as_vec3();
}

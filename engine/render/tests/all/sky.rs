use plana_core::math::Vec3;
use plana_render::settings::{EnvironmentSettings, SkyAtmosphereSettings};
use plana_render::sky_atmosphere::{light_through_atmosphere, radius_km_at};

use crate::is_near;

fn light_at(elevation_deg: f32) -> Vec3 {
    let air = SkyAtmosphereSettings::default();
    let radius_km = radius_km_at(&air, 0.0);
    light_through_atmosphere(air.haze_scale, radius_km, elevation_deg.to_radians().sin())
}

#[test]
fn the_air_dims_and_reddens_the_light_of_a_low_sun() {
    // Integrated offline with 2000 steps.
    let references = [
        (90.0, Vec3::new(0.9048, 0.8674, 0.7668)),
        (10.0, Vec3::new(0.5818, 0.4586, 0.2289)),
        (2.0, Vec3::new(0.1997, 0.0840, 0.0068)),
    ];
    for (elevation_deg, expected) in references {
        let share = light_at(elevation_deg);
        for (value, expected) in share.to_array().into_iter().zip(expected.to_array()) {
            assert!(is_near(value, expected, 0.004), "sun at {elevation_deg}");
        }
    }
    assert_eq!(light_at(-2.0), Vec3::ZERO);
}

#[test]
fn the_disc_of_the_sun_sets_bit_by_bit() {
    let mut previous = light_at(0.5).x;
    for step in (-11..=9).rev() {
        let now = light_at(0.05 * step as f32).x;
        assert!(now <= previous && previous - now < 0.02);
        previous = now;
    }
}

#[test]
fn a_computed_sky_closes_only_when_its_clouds_do_and_any_other_bit_by_bit() {
    let mut sky = EnvironmentSettings {
        sun_intensity: 100.0,
        cloud_cover: 0.5,
        cloud_transmittance: 0.2,
        ..EnvironmentSettings::default()
    };
    assert_eq!(sky.sun_intensity_below_clouds(), 50.0);
    sky.sky_atmosphere = Some(SkyAtmosphereSettings::default());
    assert_eq!(sky.sun_intensity_below_clouds(), 100.0);
    assert_eq!(sky.daylight_below_clouds(), 1.0);
    sky.cloud_cover = 1.0;
    assert_eq!(sky.sun_intensity_below_clouds(), 0.0);
    assert!(is_near(sky.daylight_below_clouds(), 0.2, 1e-6));
}

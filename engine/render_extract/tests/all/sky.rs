use plana_asset::format::PartRole;
use plana_core::angle::Degrees;
use plana_core::json_object;
use plana_core::math::Vec3;
use plana_render::settings::{SkyColorFactors, VolumetricSettings};
use plana_render_extract::{Fog, SkyColors, Toon};
use plana_world::weather::Weather;

use crate::stage::Stage;

#[test]
fn the_colors_of_a_painted_sky_blend_with_the_height_of_the_sun() {
    let mut colors = SkyColors::default();
    assert_eq!(
        colors.at_sun_height(Degrees(12.0)),
        SkyColorFactors::default()
    );
    colors.high_sun.zenith_factor = Vec3::new(1.0, 1.0, 3.0);
    colors.low_sun.zenith_factor = Vec3::new(2.0, 1.0, 1.0);
    colors.set_sun.zenith_factor = Vec3::new(1.0, 0.5, 1.0);
    let zenith_at = |elevation_deg| colors.at_sun_height(Degrees(elevation_deg)).zenith_factor;
    assert_eq!(zenith_at(90.0), colors.high_sun.zenith_factor);
    assert_eq!(zenith_at(3.0), colors.low_sun.zenith_factor);
    assert_eq!(zenith_at(-40.0), colors.set_sun.zenith_factor);
    let mut previous = zenith_at(-10.0);
    for step in -99..350 {
        let now = zenith_at(0.1 * step as f32);
        assert!((now - previous).length() < 0.05);
        previous = now;
    }
}

#[test]
fn fog_without_density_is_off() {
    let with_density = |density_per_m| Fog {
        fog: VolumetricSettings {
            enabled: true,
            density_per_m,
            ..VolumetricSettings::default()
        },
    };
    assert!(with_density(0.1).to_settings().enabled);
    assert!(!with_density(0.0).to_settings().enabled);
}

#[test]
fn each_part_of_a_toon_character_takes_the_colors_of_its_group() {
    let toon = Toon::default();
    let rows = toon.to_settings().ramp_rows;
    for (role, row) in [
        (PartRole::None, toon.other),
        (PartRole::Face, toon.skin),
        (PartRole::Skin, toon.skin),
        (PartRole::Hair, toon.hair),
        (PartRole::Eye, toon.other),
        (PartRole::Brow, toon.hair),
        (PartRole::Cloth, toon.cloth),
        (PartRole::Metal, toon.metal),
    ] {
        assert_eq!(rows[role as usize], row, "{role:?}");
    }
}

#[test]
fn a_lightning_at_half_the_distance_is_four_times_as_bright() {
    let (mut stage, _) = Stage::with_camera();
    let weather = stage.spawn("Weather", [0.0; 3], Weather::default());
    let mut light_at = |distance_m: f32| {
        let flash = json_object! { "lightning_age_sec": 0.0, "lightning_distance_m": distance_m };
        let state = json_object! { "WeatherRuntime": flash };
        let world = &mut stage.world;
        world.restore_engine_state_json(weather, &state).unwrap();
        stage.draw().weather.lightning_illuminance
    };
    let (far, near) = (light_at(1000.0), light_at(500.0));
    assert!(far > 0.0);
    assert!((near / far - 4.0).abs() < 1e-3, "{near} and {far}");
}

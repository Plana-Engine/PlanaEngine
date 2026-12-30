//! The stage of the toon level: the sun and the sky are the chosen light.

use plana_core::angle::Radians;
use plana_core::math::{Quat, Vec3};
use plana_gameplay::game::GameSystems;
use plana_world::components::{DirectionalLight, Environment, Exposure, Transform};
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::params::Res;

use crate::material_showcase::aged_units_camera::aim_at_unit;
use crate::toon_showcase::toon_character::cast_toon_character;
use crate::toon_showcase::toon_looks::{ToonChoice, ToonLooks};
use crate::ui_showcase::hero_camera::film_hero;

pub(super) fn light_toon_stage(
    choice: Res<ToonChoice>,
    mut cameras: Query<(&ToonLooks, &mut Exposure)>,
    mut suns: Query<(&mut Transform, &mut DirectionalLight, &mut Environment)>,
) {
    let (Some((looks, exposure)), Some((mut place, rays, sky))) =
        (cameras.first_mut(), suns.first_mut())
    else {
        return;
    };
    let Some(light) = looks.lights.get(choice.light as usize) else {
        return;
    };
    let side = Radians::from(light.side + choice.light_turn);
    let turn = Quat::from_axis_angle(Vec3::Y, side.0)
        * Quat::from_axis_angle(Vec3::X, -Radians::from(light.height).0);
    place.edit(|place| place.rotation = turn);
    rays.color = light.color;
    rays.illuminance_lux = light.illuminance_lux;
    sky.sky_texture_path = light.sky_texture_path.clone();
    sky.sky_luminance_nits = light.sky_luminance_nits;
    sky.sky_yaw_deg = light.sky_yaw;
    exposure.ev100 = light.ev100;
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, light_toon_stage)
        .after(cast_toon_character)
        .after(film_hero)
        .after(aim_at_unit);
}

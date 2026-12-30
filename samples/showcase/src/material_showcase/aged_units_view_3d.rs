//! The 3D View of the units: the camera films the chosen one.

use plana_core::math::{Vec3, WorldPosition};
use plana_gameplay::game::GameSystems;
use plana_world::components::Transform;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::params::Res;

use crate::material_showcase::aged_units::AgedUnit;
use crate::material_showcase::aged_units_view_model::AgedUnitChoice;
use crate::view_camera::{ViewCamera, film_view};

/// The first view shows the whole row, the others are the same for each unit, so that they compare the same spot.
pub(crate) fn aim_at_unit(
    units: Query<(&AgedUnit, &Transform)>,
    choice: Res<AgedUnitChoice>,
    mut cameras: Query<&mut ViewCamera>,
) {
    let mut units: Vec<_> = units.iter().collect();
    units.sort_by_key(|(unit, _)| unit.order);
    let (Some(film), Some((_, place))) = (cameras.first_mut(), units.get(choice.unit as usize))
    else {
        return;
    };
    film.origin = if film.view == 0 {
        Vec3::ZERO
    } else {
        let from_middle = place.position.offset_from(WorldPosition::default());
        from_middle.as_vec3()
    };
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, aim_at_unit)
        .before(film_view);
}

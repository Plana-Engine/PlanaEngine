//! The Model of the units' stage: which unit the camera films.

use plana_core::math::{Vec3, WorldPosition};
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_world::components::Transform;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::params::Res;
use plana_world::{Reflect, Resource};

use crate::material_showcase::aged_units::AgedUnit;
use crate::view_camera::{ViewCamera, film_view};

/// Material showcase: the unit that the camera films
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct AgedUnitChoice {
    /// Its place in the row, from 0
    #[field(transient, read_only)]
    pub unit: u32,
    /// How often a unit or a view was picked
    #[field(transient, read_only)]
    pub changes: u32,
}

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

pub fn register_types(types: &mut GameTypes) {
    types.resource::<AgedUnitChoice>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, aim_at_unit)
        .before(film_view);
}

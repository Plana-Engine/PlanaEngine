//! Keeps the navigation mesh like the static colliders and the obstacles.

use plana_core::math::WorldPosition;
use plana_physics::breakable::BrokenMessage;
use plana_physics::queries::{Physics, StandingShapes};
use plana_world::components::GlobalTransform;
use plana_world::query::{Query, With};
use plana_world::time::FixedTime;
use plana_world::world::params::{Messages, Res, ResMut, Sender, Taker};

use super::components::{NavigationObstacle, NavigationRebuildRequest, NavigationSurface};
use super::navigation_mesh::{NavigationMeshConfig, ObstacleBox};
use super::navigation_state::NavigationState;

pub(crate) fn build_navmesh(
    mut navigation: ResMut<NavigationState>,
    mut rebuilds: Taker<NavigationRebuildRequest>,
    surfaces: Query<(), With<NavigationSurface>>,
    obstacles: Query<(&NavigationObstacle, &GlobalTransform)>,
    physics: Physics,
    time: Res<FixedTime>,
) {
    let is_rebuild_asked = !rebuilds.take().is_empty();
    if surfaces.is_empty() {
        if navigation.is_built() {
            navigation.reset();
        }
        return;
    }
    navigation.continue_rebuild(time.delta_sec);
    if is_rebuild_asked {
        navigation.ask_for_rebuild();
    }
    let begins_rebuild = navigation.takes_rebuild();
    if !navigation.is_built() {
        let level = collect_ground(&physics, &navigation, navigation.fixed_origin());
        navigation.build(level.origin, &level.with_far().triangles());
    } else if begins_rebuild {
        let level = collect_ground(&physics, &navigation, Some(navigation.origin()));
        navigation.begin_rebuild(level.origin, move || level.with_far().triangles());
    }
    let origin = navigation.origin();
    let boxes = obstacles.iter().map(|(obstacle, place)| ObstacleBox {
        center: place.position.offset_from(origin).as_vec3(),
        half_extents: obstacle.half_extents_m,
    });
    navigation.update_obstacles(boxes.collect());
}

fn collect_ground(
    physics: &Physics,
    navigation: &NavigationState,
    origin: Option<WorldPosition>,
) -> StandingShapes {
    let Some(area) = navigation.area() else {
        return physics.collect_standing_shapes(origin);
    };
    // A tile sees a little more than what is in it.
    let more_m = 2.0 * f64::from(NavigationMeshConfig::default().tile_size_m());
    let around = area.around.iter();
    let around: Vec<_> = around
        .map(|&(place, reach_m)| (place, reach_m + more_m))
        .collect();
    physics.collect_standing_shapes_around(origin, &around)
}

/// A hole in a wall is a new way through.
pub(crate) fn rebuild_after_a_break(
    broken: Messages<BrokenMessage>,
    mut rebuilds: Sender<NavigationRebuildRequest>,
) {
    if broken.iter().any(|broken| !broken.had_fallen) {
        rebuilds.send(NavigationRebuildRequest {});
    }
}

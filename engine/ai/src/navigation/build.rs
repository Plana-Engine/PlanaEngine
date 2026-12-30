//! Keeps the navigation mesh like the static colliders and the obstacles.

use plana_physics::breakable::BrokenMessage;
use plana_physics::queries::Physics;
use plana_world::components::GlobalTransform;
use plana_world::query::{Query, With};
use plana_world::time::FixedTime;
use plana_world::world::params::{Messages, Res, ResMut, Sender, Taker};

use super::components::{NavigationObstacle, NavigationRebuildRequest, NavigationSurface};
use super::navigation_mesh::ObstacleBox;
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
        let level = physics.collect_standing_shapes(navigation.fixed_origin());
        navigation.build(level.origin, &level.triangles());
    } else if begins_rebuild {
        let level = physics.collect_standing_shapes(Some(navigation.origin()));
        navigation.begin_rebuild(level.origin, move || level.triangles());
    }
    let origin = navigation.origin();
    let boxes = obstacles.iter().map(|(obstacle, place)| ObstacleBox {
        center: place.position.offset_from(origin).as_vec3(),
        half_extents: obstacle.half_extents_m,
    });
    navigation.update_obstacles(boxes.collect());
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

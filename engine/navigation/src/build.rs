//! Keeps the navigation mesh like the static colliders and the obstacles.

use plana_physics::queries::Physics;
use plana_world::components::GlobalTransform;
use plana_world::query::{Query, With};
use plana_world::world::params::{ResMut, Taker};

use crate::components::{NavigationObstacle, NavigationRebuildRequest, NavigationSurface};
use crate::navigation_mesh::ObstacleBox;
use crate::navigation_state::NavigationState;

pub(crate) fn build_navmesh(
    mut navigation: ResMut<NavigationState>,
    mut rebuilds: Taker<NavigationRebuildRequest>,
    surfaces: Query<(), With<NavigationSurface>>,
    obstacles: Query<(&NavigationObstacle, &GlobalTransform)>,
    physics: Physics,
) {
    let is_rebuild_asked = !rebuilds.take().is_empty();
    if surfaces.is_empty() {
        if navigation.is_built() {
            navigation.reset();
        }
        return;
    }
    navigation.finish_rebuild();
    if !navigation.is_built() || is_rebuild_asked {
        let level = physics.collect_navigation_geometry();
        let (triangles, _) = level.triangles.as_chunks::<3>();
        if navigation.is_built() {
            navigation.begin_rebuild(level.origin, triangles.to_vec());
        } else {
            navigation.build(level.origin, triangles);
        }
    }
    let origin = navigation.origin();
    let boxes = obstacles.iter().map(|(obstacle, place)| ObstacleBox {
        center: place.position.offset_from(origin).as_vec3(),
        half_extents: obstacle.half_extents_m,
    });
    navigation.update_obstacles(boxes.collect());
}

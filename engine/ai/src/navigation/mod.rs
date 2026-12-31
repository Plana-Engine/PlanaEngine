//! Navigation: where characters can walk, and walking them there.

mod build;
pub mod components;
pub mod cooked;
mod follow_paths;
pub mod navigation_mesh;
pub mod navigation_state;
mod tiles;

use plana_world::components::GlobalOutOfSight;
use plana_world::scheduler::Scheduler;
use plana_world::system::SystemStage::{Physics, PostPhysics, PrePhysics};
use plana_world::system::{ScopeOrder, WhilePaused};
use plana_world::world::World;

use build::{build_navmesh, rebuild_after_a_break};
use components::{
    NavigationAgent, NavigationAgentRuntime, NavigationMoveRequest, NavigationObstacle,
    NavigationRebuildRequest, NavigationStopRequest, NavigationSurface,
};
use follow_paths::{follow_paths, walk_out_of_sight};
use navigation_state::{NAVIGATION_WRITE, NavigationState};

/// Adds the components, requests, state and systems.
pub fn add_navigation(world: &mut World, systems: &mut Scheduler) {
    world.register::<NavigationSurface>();
    world.register::<NavigationObstacle>();
    world.register::<NavigationAgent>();
    world.register::<NavigationAgentRuntime>();
    world.register_request::<NavigationRebuildRequest>();
    world.register_request::<NavigationMoveRequest>();
    world.register_request::<NavigationStopRequest>();
    world.set_resource(NavigationState::default());
    systems
        .add_with(&NAVIGATION_WRITE, Physics, build_navmesh)
        .before(plana_physics::systems::step)
        .before(plana_world::world_systems::sync_transforms)
        .in_pause(WhilePaused::RunsInAnyPause);
    systems.add(PostPhysics, rebuild_after_a_break);
    systems
        .add_with(&NAVIGATION_WRITE, PrePhysics, follow_paths)
        .writes_only_with::<NavigationAgent>(ScopeOrder::BeforeOthers);
    systems
        .add(PrePhysics, walk_out_of_sight)
        .after(follow_paths)
        .writes_only_with::<GlobalOutOfSight>(ScopeOrder::BeforeOthers);
}

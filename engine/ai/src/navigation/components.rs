//! The components and requests of navigation.

use plana_core::math::{Vec3, WorldPosition};
use plana_world::entity::EntityRef;
use plana_world::world::Request;
use plana_world::{Component, NamedEnum, Reflect};

use super::navigation_state::{NavigationKey, OUTPOST_REACH_M};

/// Gives the scene a navigation mesh, built from its static colliders when the scene starts
#[derive(Clone, Debug, Reflect, Component)]
pub struct NavigationSurface {}

/// Blocks walking inside a world-axis box centered at the entity's global position
#[derive(Clone, Debug, Reflect, Component)]
pub struct NavigationObstacle {
    /// World half-extents in meters, independent of rotation and scale
    #[field(default = Vec3::splat(0.5), at_least = 0.0)]
    pub half_extents_m: Vec3,
}

/// Walks the entity's character along the navigation mesh where a NavigationMoveRequest sends it
#[derive(Clone, Debug, Reflect, Component)]
pub struct NavigationAgent {
    /// How close to the destination counts as there
    #[field(default = 0.3, at_least = 0.01)]
    pub arrive_distance_m: f32,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum NavigationAgentStatus {
    #[default]
    Idle,
    Moving,
    Arrived,
    Unreachable,
}

/// Where a navigation agent is going and the way it found (runtime only)
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = NavigationKey, runtime_of = NavigationAgent)]
pub struct NavigationAgentRuntime {
    pub status: NavigationAgentStatus,
    pub destination: WorldPosition,
    pub corners: Vec<WorldPosition>,
    /// The way ends where the mesh ends for now, not at the destination
    pub ends_early: bool,
    /// The corners tell how high the ground is all along the way, for who walks it without physics
    pub follows_ground: bool,
    /// So much mesh around it is what it needs to find a way
    #[field(default = OUTPOST_REACH_M)]
    pub mesh_reach_m: f64,
    pub next_corner: u32,
    pub planned_mesh_version: Option<u64>,
    pub planned_teleport_serial: u32,
    // The distance to the next corner when it last came nearer.
    pub progress_from_m: f32,
    pub since_progress_sec: f32,
    pub replanned_when_stuck: bool,
    pub checked_size: bool,
}

/// Rebuilds changed navigation tiles from the current static colliders, by the next tick or in a very large level within two seconds
#[derive(Clone, Debug, Reflect)]
pub struct NavigationRebuildRequest {}
impl Request for NavigationRebuildRequest {}

/// Sends a navigation agent walking to a place
#[derive(Clone, Debug, Reflect)]
pub struct NavigationMoveRequest {
    /// Uuid of the NavigationAgent entity
    pub agent: EntityRef,
    /// Where it walks to
    pub destination: WorldPosition,
}
impl Request for NavigationMoveRequest {}

/// Stops a navigation agent where it is
#[derive(Clone, Debug, Reflect)]
pub struct NavigationStopRequest {
    /// Uuid of the NavigationAgent entity
    pub agent: EntityRef,
}
impl Request for NavigationStopRequest {}

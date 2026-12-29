//! Entities whose model breaks into pieces.

use plana_asset::fracture::FractureMaterial;
use plana_core::asset_path::PrefabPath;
use plana_core::math::{Vec3, WorldPosition};
use plana_world::entity::EntityRef;
use plana_world::world::{Message, Request};
use plana_world::{Component, Reflect};

use crate::components::{Collider, PhysicsKey};
use plana_world::components::Mesh;

/// Lets a BreakRequest knock pieces out of the Mesh, whose cook sidecar has a fracture. A static body loses what is
/// hit and what nothing holds up any more; a body that moves breaks altogether
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Mesh, Collider), root_only)]
pub struct Breakable {}

/// What is left of a Breakable (runtime only, added by physics)
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = PhysicsKey, runtime_of = Breakable, saved_in_game)]
pub struct BreakableRuntime {
    /// Numbers of the pieces that came loose, sorted; empty while it is whole
    #[field(replicated)]
    pub loose_pieces: Vec<u32>,
    /// The BreakRequest that knocked out the last of them
    #[field(replicated)]
    pub last_hit_position: WorldPosition,
    #[field(replicated)]
    pub last_hit_radius_m: f32,
    #[field(replicated)]
    pub last_hit_impulse_ns: Vec3,
}

/// Knocks pieces out of a Breakable, or breaks up what fell off it
#[derive(Clone, Debug, Reflect)]
pub struct BreakRequest {
    /// Entity with a Breakable
    pub target: EntityRef,
    /// World position of the hit
    pub position: WorldPosition,
    /// Every piece within this distance comes loose; 0 = only the nearest one
    #[field(at_least = 0.0)]
    pub radius_m: f32,
    /// Impulse that the loose pieces share
    pub impulse_ns: Vec3,
}
impl Request for BreakRequest {}

/// Pieces of a Breakable came loose
#[derive(Clone, Debug, Reflect)]
pub struct BrokenMessage {
    /// Entity with the Breakable
    pub entity: EntityRef,
    /// World positions of the centers of the loose pieces
    pub positions: Vec<WorldPosition>,
    /// They were part of something that fell and now broke up
    pub had_fallen: bool,
    /// How many of all pieces still stand
    pub standing_count: u32,
    pub material: FractureMaterial,
    /// Dust and crumbs to raise there
    pub dust: PrefabPath,
}
impl Message for BrokenMessage {}

//! The grass and flowers on the ground.

use crate::ground_marks::GroundMarks;
use plana_core::angle::Degrees;
use plana_core::asset_path::SoundCuePath;
use plana_core::math::{Vec2, Vec4};
use plana_world::components::Mesh;
use plana_world::world::World;
use plana_world::{Component, Reflect};

pub fn register_ground_cover(world: &mut World) {
    world.register::<GroundCover>();
    world.set_resource(GroundMarks::default());
}

/// Grass, flowers and pebbles: repeats the entity's Mesh over an area around it, on the terrain if there is one. For
/// what nobody bumps into; trees, rocks and anything placed on purpose are entities of their own
#[derive(Clone, Debug, PartialEq, Reflect, Component)]
#[component(requires(Mesh))]
pub struct GroundCover {
    /// Size of the area along the entity's X and Z, in meters
    #[field(default = Vec2::splat(10.0), at_least = 0.0)]
    pub size_m: Vec2,
    /// Distance between neighboring copies on average; an area gets at most 1,000,000 copies
    #[field(default = 0.3, at_least = 0.01)]
    pub spacing_m: f32,
    /// Another number gives other places
    pub seed: u32,
    /// Size of the smallest copies relative to the mesh
    #[field(default = 0.8, at_least = 0.0)]
    pub min_scale: f32,
    /// Size of the largest copies relative to the mesh
    #[field(default = 1.2, at_least = 0.0)]
    pub max_scale: f32,
    /// How far a copy may lean from upright
    #[field(default = Degrees(6.0), range(0.0, 90.0))]
    pub max_tilt_deg: Degrees,
    /// Up to this distance from the camera every copy is drawn; further away they thin out
    #[field(default = 15.0, at_least = 0.0)]
    pub full_density_distance_m: f32,
    /// From this distance from the camera on no copy is drawn
    #[field(default = 50.0, at_least = 0.0)]
    pub view_distance_m: f32,
    /// 0: copies stand upright on a slope, 1: at a right angle to it
    #[field(default = 1.0, range(0.0, 1.0))]
    pub slope_align_weight: f32,
    /// Nothing grows where the terrain is steeper
    #[field(default = Degrees(50.0), range(0.0, 90.0))]
    pub max_slope_deg: Degrees,
    /// Share of the density on each of the terrain's four layers, 0 to 1
    #[field(default = Vec4::splat(1.0), range(0.0, 1.0))]
    pub layer_density_scale: Vec4,
    /// Width of the groups in which the copies grow: closer together, of one height and leaning one way, as reeds do.
    /// Without it they stand evenly
    #[field(at_least = 0.1)]
    pub clump_size_m: Option<f32>,
    /// Heard where somebody brushes through it, louder the faster they are; none for what does not rustle, such as
    /// pebbles
    pub brush_cue: Option<SoundCuePath>,
}

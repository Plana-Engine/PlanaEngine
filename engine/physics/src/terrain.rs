//! The look of terrain, and the grass and flowers on it.

use crate::components::Collider;
use crate::ground_marks::GroundMarks;
use plana_core::angle::Degrees;
use plana_core::asset_path::{MaterialPath, SoundCuePath};
use plana_core::math::{Vec2, Vec4};
use plana_world::components::Mesh;
use plana_world::world::World;
use plana_world::{Component, Reflect};

pub fn register_terrain(world: &mut World) {
    world.register::<GroundCover>();
    world.register::<Terrain>();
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

/// A ground material of a Terrain
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct TerrainLayer {
    /// Cooked material key, such as game://materials/grass
    #[field(required)]
    pub material_asset_path: MaterialPath,
    /// Size of one repeat of the material's pictures
    #[field(default = 2.0, at_least = 0.01)]
    pub tile_size_m: f32,
    /// How deep feet sink into it when it is soaked: 0 is firm ground, 0.08 a muddy path. Dry, it hardly gives way
    #[field(range(0.0, 0.5))]
    pub mud_depth_m: f32,
}

impl TerrainLayer {
    /// Snow melts on it.
    pub fn is_mud(&self) -> bool {
        self.mud_depth_m > 0.0
    }
}

/// The look of hills and plains, centered on the entity. Their form is the terrain of the entity's Collider, whose
/// shape must be Terrain
#[derive(Clone, Debug, PartialEq, Reflect, Component)]
#[component(requires(Collider))]
pub struct Terrain {
    /// Up to four ground materials, in the order of the red, green, blue and alpha of the terrain's layers image:
    /// [{"material_asset_path": ..., "tile_size_m": 2}]. The alpha of a base color texture is the height that decides which
    /// material sticks out where two meet. A mud_depth_m makes it mud that feet and bodies leave marks in
    pub layers: Vec<TerrainLayer>,
    /// Hills cast shadows
    #[field(default = true)]
    pub cast_shadows: bool,
}

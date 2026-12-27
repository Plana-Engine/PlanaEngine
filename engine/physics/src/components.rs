//! Bodies and sensors: their components and messages.

use plana_core::asset_path::{MeshPath, TerrainPath};
use plana_core::math::{Quat, Vec3, WorldPosition};
use plana_core::string_id::StringId;
use plana_world::components::Transform;
use plana_world::entity::{EntityId, EntityRef};
use plana_world::world::{Entities, Message};
use plana_world::{Component, NamedEnum, Reflect, write_key};

use crate::layers::DEFAULT_LAYER;
use crate::surface::SurfaceType;

write_key! {
    pub PhysicsKey;
}
/// Besides physics itself, gameplay starts ragdolls with it.
pub const PHYSICS_WRITE: PhysicsKey = PhysicsKey(());

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum BodyMotionKind {
    #[default]
    Static,
    Kinematic,
    Dynamic,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum ColliderShapeKind {
    #[default]
    Box,
    Sphere,
    Capsule,
    Cylinder,
    ConvexHull,
    StaticTriangleMesh,
    Terrain,
}

/// Body of the Collider that physics moves, that pushes others, or that stands still
#[derive(Clone, Debug, PartialEq, Reflect, Component)]
#[component(requires(Collider, Transform), root_only, moves_entity = |body: &Self| body.motion_kind != BodyMotionKind::Static)]
pub struct RigidBody {
    /// Static, Kinematic, or Dynamic simulation behavior
    #[field(default = BodyMotionKind::Dynamic)]
    pub motion_kind: BodyMotionKind,
    /// Body mass in kilograms
    #[field(default = 25.0, at_least = 0.05, step = 0.1)]
    pub mass_kg: f32,
    /// Linear velocity damping factor
    #[field(default = 0.05, range(0.0, 1.0), step = 0.01)]
    pub linear_damping_per_sec: f32,
    /// Angular velocity damping factor
    #[field(default = 0.05, range(0.0, 1.0), step = 0.01)]
    pub angular_damping_per_sec: f32,
    /// Gravity multiplier (1.0 = normal, 0.0 = weightless)
    #[field(default = 1.0)]
    pub gravity_scale: f32,
    /// Allow body to sleep when stationary
    #[field(default = true)]
    pub allow_sleeping: bool,
    /// Keep a fast body from passing through thin things that move (what stands still always stops it)
    pub continuous_collision_detection: bool,
    /// World-space linear velocity [vx, vy, vz] in m/s a dynamic body starts with (its velocity after that is
    /// RigidBodyRuntime; change it with SetBodyVelocityRequest); at most 500 m/s
    pub initial_linear_velocity_mps: Vec3,
    /// World-space angular velocity [wx, wy, wz] in rad/s a dynamic body starts with; at most 47 rad/s
    pub initial_angular_velocity_rad_per_sec: Vec3,
    /// Whether this rigid body participates in physics simulation
    #[field(default = true)]
    pub enabled: bool,
}

/// Axes a RigidBody's body may not move or turn along (without it every axis is free)
#[derive(Clone, Debug, PartialEq, Reflect, Component)]
#[component(requires(RigidBody))]
pub struct LockedAxes {
    /// Keep the body from moving along world X
    pub lock_translation_x: bool,
    /// Keep the body from moving along world Y
    pub lock_translation_y: bool,
    /// Keep the body from moving along world Z
    pub lock_translation_z: bool,
    /// Keep the body from turning about world X
    pub lock_rotation_x: bool,
    /// Keep the body from turning about world Y
    pub lock_rotation_y: bool,
    /// Keep the body from turning about world Z
    pub lock_rotation_z: bool,
}

/// The velocity physics gives a rigid body each step (runtime only, added by physics)
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = PhysicsKey, runtime_of = RigidBody)]
pub struct RigidBodyRuntime {
    /// World-space linear velocity [vx, vy, vz] in m/s
    pub linear_velocity_mps: Vec3,
    /// World-space angular velocity [wx, wy, wz] in rad/s
    pub angular_velocity_rad_per_sec: Vec3,
    /// Physics has made the body: a body made again keeps these velocities
    pub had_body: bool,
}

/// Collision shape, physics layer, and SurfaceType material tag
#[derive(Clone, Debug, PartialEq, Reflect, Component)]
#[component(requires(Transform), root_only)]
pub struct Collider {
    /// Geometric collision shape
    pub shape: ColliderShapeKind,
    /// Named collision layer from physics_layers tuning
    #[field(default = StringId::new(DEFAULT_LAYER))]
    pub layer: StringId,
    /// Box unscaled half-extents [hx, hy, hz] (multiplied by Transform.Scale)
    #[field(default = Vec3::splat(0.5), at_least = 0.0, step = 0.01)]
    pub half_extents_m: Vec3,
    /// Sphere, Capsule, or Cylinder radius in meters
    #[field(default = 0.5, at_least = 0.0, step = 0.01)]
    pub radius_m: f32,
    /// Capsule cylindrical segment half-height or Cylinder half-height in meters
    #[field(default = 0.5, at_least = 0.0, step = 0.01)]
    pub cylinder_half_height_m: f32,
    /// Shape center offset in local entity space
    pub local_offset_m: Vec3,
    /// Shape orientation offset, degrees [pitch, yaw, roll]
    pub local_rotation: Quat,
    /// Physical material SurfaceType shared with audio and VFX
    pub surface: SurfaceType,
    /// Explicit friction (>= 0) or -1.0 to inherit from the surface_materials tuning
    #[field(default = -1.0, at_least = -1.0, step = 0.01)]
    pub override_friction: f32,
    /// Explicit restitution [0..1] or -1.0 to inherit from the surface_materials tuning
    #[field(default = -1.0, range(-1.0, 1.0), step = 0.01)]
    pub override_restitution: f32,
    /// Mesh for ConvexHull or StaticTriangleMesh shapes: cooked mesh key or built-in engine://primitives/<shape>
    pub mesh_asset_path: Option<MeshPath>,
    /// Terrain for the Terrain shape, cooked from a .terrain.json; the entity's Terrain component draws it
    pub terrain_asset_path: Option<TerrainPath>,
    /// Enable collision shape
    #[field(default = true)]
    pub enabled: bool,
}

/// Makes the collider a trigger volume: blocks nothing, reports what comes in and goes out
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Collider))]
pub struct Sensor {
    /// Physics layers this sensor reports (empty = characters and moving non-sensor bodies on collidable layers)
    pub detect_layers: Vec<StringId>,
}

/// What is inside the sensor after the last step
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = PhysicsKey, runtime_of = Sensor)]
pub struct SensorRuntime {
    /// Entities inside, sorted
    pub inside: Vec<EntityRef>,
}

/// One contact of a physics step (a trigger overlap is a SensorEnteredMessage)
#[derive(Clone, Debug, Reflect)]
pub struct CollisionMessage {
    /// Entity with the lower id
    pub entity_a: EntityRef,
    /// The other entity
    pub entity_b: EntityRef,
    /// World contact point
    pub contact_point: WorldPosition,
    /// Normal from A to B
    #[field(default = Vec3::Y)]
    pub a_to_b_normal: Vec3,
    /// Estimated impulse along the normal
    pub normal_impulse_ns: f32,
    /// Speed of A relative to B at the contact
    pub relative_speed_mps: f32,
    /// Surface of A
    pub surface_a: SurfaceType,
    /// Surface of B
    pub surface_b: SurfaceType,
}
impl Message for CollisionMessage {}

/// A contact as one of the two entities sees it.
#[derive(Clone, Copy, Debug)]
pub struct ContactSide {
    /// `None` when it is gone.
    pub mine: Option<EntityId>,
    pub other: Option<EntityId>,
    pub normal_to_other: Vec3,
}

impl CollisionMessage {
    pub fn sides(&self, entities: &Entities) -> [ContactSide; 2] {
        let [a, b] = [&self.entity_a, &self.entity_b].map(|entity| entities.resolve(entity));
        let side = |mine, other, normal_to_other| ContactSide {
            mine,
            other,
            normal_to_other,
        };
        [
            side(a, b, self.a_to_b_normal),
            side(b, a, -self.a_to_b_normal),
        ]
    }
}

/// Something came into a sensor this step
#[derive(Clone, Debug, Reflect)]
pub struct SensorEnteredMessage {
    /// The sensor
    pub sensor: EntityRef,
    /// What came in
    pub other: EntityRef,
}
impl Message for SensorEnteredMessage {}

/// Something left a sensor this step
#[derive(Clone, Debug, Reflect)]
pub struct SensorExitedMessage {
    /// The sensor
    pub sensor: EntityRef,
    /// What went out
    pub other: EntityRef,
}
impl Message for SensorExitedMessage {}

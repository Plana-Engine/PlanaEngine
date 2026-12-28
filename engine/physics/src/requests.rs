use plana_core::math::{Quat, Vec3, WorldPosition};
use plana_world::Reflect;
use plana_world::entity::EntityRef;
use plana_world::world::Request;

/// Starts a character jump
#[derive(Clone, Debug, Reflect)]
pub struct CharacterJumpRequest {
    /// Entity with a CharacterController
    pub target: EntityRef,
}
impl Request for CharacterJumpRequest {}

/// Throws a character off the ground or through the air (jump pad, stomp bounce, knockback). The last one in a tick
/// wins; a ragdoll, an externally controlled and a disabled character ignore it
#[derive(Clone, Debug, Reflect)]
pub struct CharacterLaunchRequest {
    /// Entity with a CharacterController
    pub target: EntityRef,
    /// World velocity the character gets; its old velocity is gone. Root motion does not move it until it lands;
    /// without an upward part it stays on the ground, where braking or root motion stops the push
    pub velocity_mps: Vec3,
    /// Adds the character's own horizontal velocity, so a runner keeps running through a jump pad
    pub keep_horizontal: bool,
}
impl Request for CharacterLaunchRequest {}

/// Moves a character by animation root motion this step
#[derive(Clone, Debug, Reflect)]
pub struct CharacterRootMotionRequest {
    /// Character entity
    pub target: EntityRef,
    /// World move
    pub world_delta_m: Vec3,
    /// Yaw turn
    pub yaw_delta_rad: f32,
}
impl Request for CharacterRootMotionRequest {}

/// The animation's own turn this step, which the character's facing follows
#[derive(Clone, Debug, Reflect)]
pub struct CharacterAnimationTurnRequest {
    /// Character entity
    pub target: EntityRef,
    /// Yaw turn
    pub yaw_delta_rad: f32,
}
impl Request for CharacterAnimationTurnRequest {}

/// Turns a Ragdoll on with an impulse, or pushes an active one
#[derive(Clone, Debug, Reflect)]
pub struct RagdollActivateRequest {
    /// Entity with a Ragdoll
    pub target: EntityRef,
    /// Impulse
    pub impulse_ns: Vec3,
}
impl Request for RagdollActivateRequest {}

/// Ends an active ragdoll and gets up
#[derive(Clone, Debug, Reflect)]
pub struct RagdollRecoverRequest {
    /// Entity with a Ragdoll
    pub target: EntityRef,
}
impl Request for RagdollRecoverRequest {}

/// An impulse on a dynamic body or active ragdoll
#[derive(Clone, Debug, Reflect)]
pub struct BodyImpulseRequest {
    /// Body entity
    pub target: EntityRef,
    /// Impulse
    pub impulse_ns: Vec3,
}
impl Request for BodyImpulseRequest {}

/// Lifts and drags a dynamic body or active ragdoll by the water it is in, for one step
#[derive(Clone, Debug, Reflect)]
pub struct BodyBuoyancyRequest {
    /// Body entity
    pub target: EntityRef,
    /// A point of the water surface; the body is in the water below it
    pub water_surface: WorldPosition,
    /// World-space direction out of the water at that point
    #[field(default = Vec3::Y)]
    pub water_normal: Vec3,
    /// World-space velocity of the water
    pub water_velocity_mps: Vec3,
    /// The surface goes up and down, so a body in it never comes to rest
    pub water_has_waves: bool,
}
impl Request for BodyBuoyancyRequest {}

/// Puts an entity physics moves at a new place, stopped; carried out during a pause too
#[derive(Clone, Debug, Reflect)]
pub struct TeleportRequest {
    /// Body or character entity
    pub target: EntityRef,
    /// New world position
    pub position: WorldPosition,
    /// New world rotation
    pub rotation: Quat,
}
impl Request for TeleportRequest {}

/// Sets the velocity of a dynamic body
#[derive(Clone, Debug, Reflect)]
pub struct SetBodyVelocityRequest {
    /// Body entity
    pub target: EntityRef,
    /// World-space linear velocity; left out, the body keeps its own
    pub linear_velocity_mps: Option<Vec3>,
    /// World-space angular velocity; left out, the body keeps its own
    pub angular_velocity_rad_per_sec: Option<Vec3>,
}
impl Request for SetBodyVelocityRequest {}

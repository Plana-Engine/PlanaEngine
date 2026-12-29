//! Ragdolls: their components, and how one starts.

use plana_asset::humanoid::{Avatar, BoneId};
use plana_core::angle::Degrees;
use plana_core::math::{Mat4, Quat, Vec3, WorldPosition};
use plana_world::components::Transform;
use plana_world::entity::EntityId;
use plana_world::{Component, NamedEnum, Reflect};

use crate::components::PhysicsKey;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum RagdollState {
    #[default]
    Inactive,
    ActivePhysics,
    GettingUpFaceDown,
    GettingUpFaceUp,
}

pub const LIMB_COUNT: usize = 11;

/// A body in the pose in which it starts to fall.
#[derive(Clone, Copy)]
pub struct RagdollStart<'a> {
    pub entity: EntityId,
    pub transform: &'a Transform,
    pub ragdoll: &'a Ragdoll,
    /// Without one the limbs are those of a grown person in the T pose.
    pub avatar: Option<&'a Avatar>,
    /// Where every joint of the avatar is in the space of the model.
    pub model_matrices: &'a [Mat4],
    pub velocity_mps: Vec3,
    pub impulse_ns: Vec3,
}

/// Where physics has a limb.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct RagdollLimbPose {
    pub bone: BoneId,
    /// `None` when the model has no such bone.
    pub joint: Option<u32>,
    pub position: WorldPosition,
    pub rotation: Quat,
}

pub const DEFAULT_BOUNDS_RADIUS_M: f32 = 1.25;
pub const RECOVERING_BOUNDS_RADIUS_M: f32 = 1.85;

/// Humanoid ragdoll physical simulation, requested activation, and get-up recovery.
#[derive(Clone, Debug, PartialEq, Reflect, Component)]
#[component(root_only)]
pub struct Ragdoll {
    #[field(default = true)]
    pub enabled: bool,
    #[field(default = true)]
    pub auto_recover_when_settled: bool,
    #[field(default = 75.0, at_least = 10.0)]
    pub total_mass_kg: f32,
    #[field(default = 0.10, at_least = 0.0)]
    pub linear_damping_per_sec: f32,
    #[field(default = 0.50, at_least = 0.0)]
    pub angular_damping_per_sec: f32,
    #[field(default = 0.68, at_least = 0.0)]
    pub friction: f32,
    #[field(default = 0.06, range(0.0, 1.0))]
    pub restitution: f32,
    #[field(default = 1.5, at_least = 0.0)]
    pub joint_max_friction_torque_nm: f32,
    #[field(default = 0.135, at_least = 0.03)]
    pub pelvis_radius_m: f32,
    #[field(default = 0.145, at_least = 0.03)]
    pub torso_radius_m: f32,
    #[field(default = 0.105, at_least = 0.03)]
    pub head_radius_m: f32,
    #[field(default = 0.055, at_least = 0.02)]
    pub upper_arm_radius_m: f32,
    #[field(default = 0.048, at_least = 0.02)]
    pub lower_arm_radius_m: f32,
    #[field(default = 0.078, at_least = 0.02)]
    pub upper_leg_radius_m: f32,
    #[field(default = 0.062, at_least = 0.02)]
    pub lower_leg_radius_m: f32,
    #[field(default = Degrees(32.0), range(5.0, 120.0))]
    pub spine_swing_limit_deg: Degrees,
    #[field(default = Degrees(22.0), range(2.0, 90.0))]
    pub spine_twist_deg: Degrees,
    #[field(default = Degrees(36.0), range(5.0, 120.0))]
    pub neck_swing_limit_deg: Degrees,
    #[field(default = Degrees(35.0), range(2.0, 90.0))]
    pub neck_twist_deg: Degrees,
    #[field(default = Degrees(90.0), range(5.0, 120.0))]
    pub shoulder_swing_limit_deg: Degrees,
    #[field(default = Degrees(42.0), range(2.0, 90.0))]
    pub shoulder_twist_deg: Degrees,
    #[field(default = Degrees(132.0), range(15.0, 160.0))]
    pub elbow_max_bend_deg: Degrees,
    #[field(default = Degrees(50.0), range(5.0, 120.0))]
    pub hip_swing_limit_deg: Degrees,
    #[field(default = Degrees(35.0), range(2.0, 90.0))]
    pub hip_twist_deg: Degrees,
    #[field(default = Degrees(110.0), range(15.0, 160.0))]
    pub knee_max_bend_deg: Degrees,
    #[field(default = Degrees(-3.0), range(-20.0, 0.0))]
    pub hinge_min_angle_deg: Degrees,
    #[field(default = 0.65, range(0.0, 2.0))]
    pub hinge_friction_scale: f32,
    #[field(default = 0.40, range(0.0, 1.0))]
    pub torso_impulse_fraction: f32,
    #[field(default = 0.12, at_least = 0.0)]
    pub fallback_ground_offset_m: f32,
    #[field(default = 0.60, at_least = 0.1)]
    pub min_active_duration_sec: f32,
    /// The body lies still below this speed, a root mean square over its mass with turning included; one forearm that
    /// tips over late hardly counts
    #[field(default = 0.20, at_least = 0.05)]
    pub settle_speed_mps: f32,
    #[field(default = 0.50, at_least = 0.05)]
    pub settle_required_duration_sec: f32,
    #[field(default = 2.2, at_least = 0.1)]
    pub get_up_duration_sec: f32,
}

/// Ragdoll simulation state (runtime only, added by physics): state, timers, limb speed, bounds
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = PhysicsKey, runtime_of = Ragdoll)]
pub struct RagdollRuntime {
    #[field(replicated(owner))]
    pub state: RagdollState,
    pub active_elapsed_sec: f32,
    pub settled_elapsed_sec: f32,
    pub recovery_elapsed_sec: f32,
    pub max_limb_linear_speed_mps: f32,
    #[field(default = DEFAULT_BOUNDS_RADIUS_M)]
    pub current_bounds_radius_m: f32,
}

impl RagdollRuntime {
    pub fn is_physics_active(&self) -> bool {
        self.state == RagdollState::ActivePhysics
    }
    pub fn is_recovering(&self) -> bool {
        matches!(
            self.state,
            RagdollState::GettingUpFaceDown | RagdollState::GettingUpFaceUp
        )
    }
    pub fn draw_bounds_radius_m(&self) -> f32 {
        if self.is_physics_active() {
            self.current_bounds_radius_m
        } else if self.is_recovering() {
            self.current_bounds_radius_m.max(RECOVERING_BOUNDS_RADIUS_M)
        } else {
            0.0
        }
    }
}

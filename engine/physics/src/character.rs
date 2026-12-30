//! Characters: their components.

use plana_core::angle::{Degrees, Radians};
use plana_core::ground_motion::GroundMoveLimits;
use plana_core::math::{Quat, Vec2, Vec3};
use plana_world::components::Transform;
use plana_world::{Component, NamedEnum, Reflect};

use crate::components::PhysicsKey;
use crate::surface::SurfaceType;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum CharacterMovementState {
    #[default]
    Grounded,
    Jumping,
    Falling,
    Crouching,
    ExternalControl,
    Ragdoll,
    RecoveringFromRagdoll,
}

/// Capsule character movement: wall sliding, steps, slope limit. The scale of the Transform scales the capsule, no speed
/// or step height
#[derive(Clone, Debug, PartialEq, Reflect, Component)]
#[component(requires(Transform), root_only)]
pub struct CharacterMovement {
    #[field(default = true)]
    pub enabled: bool,
    #[field(default = 0.35, range(0.08, 2.0), step = 0.01)]
    pub capsule_radius_m: f32,
    #[field(default = 0.55, range(0.1, 3.0), step = 0.01)]
    pub standing_cylinder_half_height_m: f32,
    #[field(default = 0.25, range(0.05, 3.0), step = 0.01)]
    pub crouch_cylinder_half_height_m: f32,
    #[field(default = 75.0, at_least = 5.0, step = 1.0)]
    pub character_mass_kg: f32,
    #[field(default = 950.0, at_least = 10.0, step = 10.0)]
    pub max_push_strength_n: f32,
    /// False lets other characters walk through it, for crowds that must pass a narrow way
    #[field(default = true)]
    pub collides_with_characters: bool,
    #[field(default = 1.6, at_least = 0.0, step = 0.05)]
    pub walk_speed_mps: f32,
    #[field(default = 4.0, at_least = 0.0, step = 0.05)]
    pub sprint_speed_mps: f32,
    #[field(default = 1.6, at_least = 0.0, step = 0.05)]
    pub crouch_speed_mps: f32,
    #[field(default = 34.0, at_least = 0.0, step = 0.5)]
    pub ground_acceleration_mps2: f32,
    /// Above 0: seconds to reach the asked speed, slow or fast; replaces ground_acceleration_mps2
    #[field(at_least = 0.0, step = 0.05)]
    pub ground_full_speed_sec: f32,
    #[field(default = 28.0, at_least = 0.0, step = 0.5)]
    pub ground_deceleration_mps2: f32,
    /// Above 0: brakes from its asked speed in this time to stop right in front of a wall
    #[field(at_least = 0.0, step = 0.01)]
    pub wall_stop_sec: f32,
    #[field(default = 10.0, at_least = 0.0, step = 0.5)]
    pub air_control_acceleration_mps2: f32,
    #[field(at_least = 0.0, step = 0.5)]
    pub ground_turn_friction_per_sec: f32,
    pub face_before_accelerating: bool,
    #[field(default = 1.0, range(0.1, 10.0), step = 0.1)]
    pub facing_response_scale: f32,
    #[field(default = 5.4, at_least = 0.0, step = 0.05)]
    pub jump_velocity_mps: f32,
    #[field(default = 0.12, at_least = 0.0, step = 0.01)]
    pub coyote_time_sec: f32,
    #[field(default = 0.12, at_least = 0.0, step = 0.01)]
    pub jump_buffer_time_sec: f32,
    #[field(at_least = 0.0, step = 0.01)]
    pub jump_takeoff_delay_sec: f32,
    #[field(default = 1.25, at_least = 0.0, step = 0.05)]
    pub gravity_scale: f32,
    #[field(default = Degrees(45.0), range(15.0, 80.0), step = 0.5)]
    pub max_slope_angle_deg: Degrees,
    /// Height the capsule is lifted to get over a step; its round foot climbs about 0.1 m more, so a step that must
    /// block has to be higher than that
    #[field(default = 0.42, at_least = 0.0, step = 0.01)]
    pub max_step_height_m: f32,
    #[field(default = 0.45, at_least = 0.0, step = 0.01)]
    pub stick_to_floor_step_down_m: f32,
    #[field(default = 0.1, at_least = 0.0, step = 0.01)]
    pub perch_radius_m: f32,
    #[field(default = 540.0, at_least = 0.0, step = 5.0)]
    pub turn_speed_deg_per_sec: f32,
    #[field(range(0.0, 1.0), step = 0.05)]
    pub turn_follows_animation_blend: f32,
}

/// The size of a character in the world.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct CharacterCapsule {
    pub radius_m: f32,
    pub cylinder_half_height_m: f32,
}

impl CharacterCapsule {
    /// From the feet to the middle.
    pub fn half_height_m(&self) -> f32 {
        self.radius_m + self.cylinder_half_height_m
    }
}

impl CharacterMovement {
    /// `scale` is that of its Transform. It makes the capsule larger as it does a capsule of a `Collider`.
    pub fn capsule(&self, is_crouching: bool, scale: Vec3) -> CharacterCapsule {
        let scale = scale.abs().max(Vec3::splat(0.001));
        let cylinder_half_height_m = if is_crouching {
            self.crouch_cylinder_half_height_m
        } else {
            self.standing_cylinder_half_height_m
        };
        CharacterCapsule {
            radius_m: (self.capsule_radius_m * scale.x.max(scale.z)).max(0.01),
            cylinder_half_height_m: (cylinder_half_height_m * scale.y).max(0.005),
        }
    }
}

/// Where the game or an AI asks a character to move this tick, in the stage Input or PrePhysics. MoveInput and Crouch
/// are forgotten before the next one, so whoever moves it asks in every tick
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(CharacterMovement))]
pub struct CharacterMoveInput {
    #[field(transient, replicated(owner, precision = 0.01))]
    pub move_input: Vec2,
    #[field(transient, replicated(owner, precision = 0.01))]
    pub reference_yaw_rad: Radians,
    // World yaw to face whatever the move direction, also while standing still. `None`: turns toward the move.
    #[field(transient)]
    pub facing_yaw_rad: Option<Radians>,
    #[field(default = 1.6, transient, at_least = 0.0, step = 0.05)]
    pub move_speed_mps: f32,
    #[field(transient, replicated(owner, precision = 0.01))]
    pub crouch: bool,
}

impl CharacterMoveInput {
    pub fn world_move_input(&self) -> Vec3 {
        let Vec2 {
            x: right,
            y: forward,
        } = self.move_input;
        Quat::from_rotation_y(self.reference_yaw_rad.0) * Vec3::new(right, 0.0, -forward)
    }
}

/// While present, physics leaves the character alone and other gameplay logic moves its Transform. Sensors still find it
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(CharacterMovement))]
pub struct CharacterExternalControl {}

/// Character movement physics produced (runtime only, added by physics): state, velocity, ground, timers
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = PhysicsKey, runtime_of = CharacterMovement)]
pub struct CharacterMovementRuntime {
    #[field(replicated(owner, precision = 0.01))]
    pub state: CharacterMovementState,
    #[field(replicated(owner, precision = 0.01))]
    pub velocity_mps: Vec3,
    /// Velocity of the ground that carries it, a lift or a moving platform
    #[field(replicated(owner, precision = 0.01))]
    pub ground_velocity_mps: Vec3,
    // How far that ground has carried the character since it was made; only the change between two ticks has a meaning.
    #[field(skip)]
    pub ground_travel_m: plana_core::math::DVec3,
    /// Speed over the ground it stands on
    #[field(replicated(owner, precision = 0.01))]
    pub speed_over_ground_mps: f32,
    #[field(replicated(owner, precision = 0.01))]
    pub is_grounded: bool,
    pub ground_surface: SurfaceType,
    pub coyote_remaining_sec: f32,
    pub jump_buffer_remaining_sec: f32,
    pub jump_takeoff_remaining_sec: f32,
    #[field(replicated(owner, precision = 0.01))]
    pub using_crouch_shape: bool,
    /// Flies from a CharacterLaunchRequest and has not landed yet; root motion does not move it
    pub is_launched: bool,
    #[field(replicated(owner, precision = 0.01))]
    pub blocked_velocity_mps: Vec3,
    /// It asks to walk straight against something that does not give way
    #[field(replicated(owner, precision = 0.01))]
    pub is_way_closed: bool,
    /// How far a character that brakes in front of a wall can still go
    #[field(replicated(owner, precision = 0.01))]
    pub wall_ahead_m: Option<f32>,
}

impl CharacterMovementRuntime {
    /// The velocity it moves with over the ground, without what carries it.
    pub fn move_velocity_mps(&self) -> Vec3 {
        self.velocity_mps - self.ground_velocity_mps
    }
}

pub fn ground_move_limits_of(
    character: &CharacterMovement,
    input: &CharacterMoveInput,
) -> GroundMoveLimits {
    let response = if input.facing_yaw_rad.is_some() {
        character.facing_response_scale
    } else {
        1.0
    };
    GroundMoveLimits {
        acceleration_mps2: character.ground_acceleration_mps2 * response,
        full_speed_sec: character.ground_full_speed_sec / response,
        deceleration_mps2: character.ground_deceleration_mps2 * response,
        turn_rate_rad_per_sec: character.turn_speed_deg_per_sec.to_radians(),
        turn_friction_per_sec: character.ground_turn_friction_per_sec,
        // A character asked to face elsewhere never faces its move, so waiting for that would hold it in place.
        face_before_accelerating: character.face_before_accelerating
            && input.facing_yaw_rad.is_none(),
    }
}

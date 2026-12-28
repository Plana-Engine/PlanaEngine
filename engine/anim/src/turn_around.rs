//! Sharp turns of a moving character with a clip of their own.

use std::f32::consts::FRAC_PI_2;

use plana_core::angle::Degrees;
use plana_core::math::{Vec3, wrap_signed_rad};
use plana_core::reflect::Reflect;

#[derive(Clone, Debug, Reflect)]
pub struct TurnAroundDescription {
    pub clips: Vec<String>,
    pub run_clips: Vec<String>,
    #[field(default = 2.6)]
    pub run_speed_mps: f32,
    #[field(default = 0.5, at_least = 0.05)]
    pub duration_sec: f32,
    #[field(default = 0.8, at_least = 0.0)]
    pub min_speed_mps: f32,
    #[field(default = Degrees(130.0), at_least = 1.0)]
    pub min_angle_deg: Degrees,
    #[field(default = 0.1, at_least = 0.0)]
    pub blend_half_life_sec: f32,
    #[field(default = 0.3, at_least = 0.01)]
    pub entry_window_sec: f32,
    #[field(default = Degrees(40.0), at_least = 1.0)]
    pub cancel_angle_deg: Degrees,
    #[field(default = 0.7, at_least = 0.01)]
    pub contact_speed_mps: f32,
    #[field(default = 0.07, at_least = 0.001)]
    pub contact_height_m: f32,
    #[field(default = 0.25, at_least = 0.01)]
    pub stride_return_sec: f32,
}

impl TurnAroundDescription {
    pub fn is_enabled(&self) -> bool {
        !self.clips.is_empty()
    }
}

#[derive(Clone, Copy, Debug, Default)]
pub enum TurnAroundState {
    #[default]
    None,
    Turning(Turn),
    /// The walk that followed the last turn still goes on.
    Ended {
        since_sec: f32,
    },
}

#[derive(Clone, Copy, Debug)]
pub struct Turn {
    pub clip: usize,
    pub clip_start_sec: f32,
    pub elapsed_sec: f32,
    pub start_yaw_rad: f32,
    pub turn_yaw_rad: f32,
}

impl TurnAroundState {
    pub fn turn(&self) -> Option<&Turn> {
        match self {
            Self::Turning(turn) => Some(turn),
            _ => None,
        }
    }
    pub fn is_turning(&self) -> bool {
        self.turn().is_some()
    }
    pub fn started_last_transition(&self) -> bool {
        !matches!(self, Self::None)
    }
}

/// Left and right.
#[derive(Clone, Copy, Debug, Default)]
pub struct FootPoseFeature {
    pub positions_m: [Vec3; 2],
    pub velocities_mps: [Vec3; 2],
}

impl FootPoseFeature {
    pub fn distance_m(&self, other: &Self) -> f32 {
        const VELOCITY_HORIZON_SEC: f32 = 0.1;
        let mut sum = 0.0;
        for foot in 0..2 {
            let position = self.positions_m[foot] - other.positions_m[foot];
            let velocity =
                (self.velocities_mps[foot] - other.velocities_mps[foot]) * VELOCITY_HORIZON_SEC;
            sum += position.dot(position) + velocity.dot(velocity);
        }
        sum.sqrt()
    }
}

/// How far a body has turned to the side of `turn_sign`, without a jump where the yaw wraps.
pub fn continuous_turn_rad(yaw_rad: f32, start_yaw_rad: f32, turn_sign: f32) -> f32 {
    let center = turn_sign * FRAC_PI_2;
    center + wrap_signed_rad(yaw_rad - start_yaw_rad - center)
}

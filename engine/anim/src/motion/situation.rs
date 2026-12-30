use plana_core::NamedEnum;
use plana_core::math::{Vec2, wrap_signed_rad, yaw_rad_of_xz};

use super::Goal;

/// What a character is about to do. The search takes only the clips that were made for it.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum Situation {
    #[default]
    Stand,
    Start,
    Go,
    Turn,
    TurnBack,
    Stop,
}

/// The situation and what decided it, in the size and the time of the clips.
#[derive(Clone, Copy, Debug, Default)]
pub struct SituationState {
    pub situation: Situation,
    pub speed_mps: f32,
    pub asked_speed_mps: f32,
    /// From the way that the character goes to the asked one.
    pub turn_rad: f32,
    /// How far it can still go before a wall that it stops at.
    pub wall_ahead_m: Option<f32>,
}

impl SituationState {
    pub fn next(&self, velocity_mps: Vec2, goal: &Goal, wall_ahead_m: Option<f32>) -> Self {
        const STANDING_MPS: f32 = 0.3;
        const STARTING_MPS: f32 = 0.9;
        const TURN_RAD: f32 = 0.7;
        const TURN_BACK_RAD: f32 = 2.7;
        let speed_mps = velocity_mps.length();
        let way_rad = goal.travel_rad.unwrap_or(goal.turn_rad);
        let turn_rad = wrap_signed_rad(way_rad - yaw_rad_of_xz(velocity_mps));
        let situation = if goal.speed_mps <= 0.0 {
            if speed_mps < STANDING_MPS {
                Situation::Stand
            } else {
                Situation::Stop
            }
        } else if speed_mps < STARTING_MPS {
            Situation::Start
        } else if turn_rad.abs() < TURN_RAD {
            Situation::Go
        } else if matches!(self.situation, Situation::Stop | Situation::Start) {
            // Out of the brake, a turn is a start.
            Situation::Start
        } else if turn_rad.abs() > TURN_BACK_RAD {
            Situation::TurnBack
        } else {
            Situation::Turn
        };
        Self {
            situation,
            speed_mps,
            asked_speed_mps: goal.speed_mps,
            turn_rad,
            wall_ahead_m,
        }
    }
}

/// A clip that the search may choose.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct MotionClip {
    pub path: String,
    /// The same move with left and right swapped, which the graph adds to the clip it names.
    pub is_mirror: bool,
    /// Makes the search choose it less often.
    pub cost: f32,
    /// Where it plays while the character faces its way.
    pub situations: Vec<Situation>,
    /// Where it plays while the character is asked to face a yaw.
    pub aim_situations: Vec<Situation>,
}

impl MotionClip {
    pub fn plays_in(&self, situation: Situation, aims: bool) -> bool {
        let situations = if aims {
            &self.aim_situations
        } else {
            &self.situations
        };
        situations.contains(&situation)
    }

    pub fn plays_only_while_aiming(&self) -> bool {
        self.situations.is_empty()
    }
}

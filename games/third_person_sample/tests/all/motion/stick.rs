use plana_core::math::{Vec2, WorldPosition};
use plana_platform::input::KeyCode;
use plana_playtest::Held;

use super::{LANE_START_Z_M, LANE_X_M};
use crate::session::Session;

pub const FORWARD: Vec2 = Vec2::new(0.0, 1.0);
pub const BACK: Vec2 = Vec2::new(0.0, -1.0);
pub const RIGHT: Vec2 = Vec2::new(1.0, 0.0);

#[derive(Clone, Copy, PartialEq, Eq)]
pub enum Gait {
    Walk,
    Sprint,
}

impl Gait {
    pub const ALL: [Self; 2] = [Self::Walk, Self::Sprint];
    pub fn name(self) -> &'static str {
        match self {
            Self::Walk => "walk",
            Self::Sprint => "sprint",
        }
    }
}

/// Where a player holds the stick for a while.
#[derive(Clone, Copy)]
pub struct Stick {
    pub ticks: u64,
    pub toward: Vec2,
    pub gait: Gait,
    pub jumps: bool,
}

impl Stick {
    pub fn toward(toward: Vec2, gait: Gait, ticks: u64) -> Self {
        Self {
            ticks,
            toward,
            gait,
            jumps: false,
        }
    }
    pub fn let_go(ticks: u64) -> Self {
        Self::toward(Vec2::ZERO, Gait::Walk, ticks)
    }

    pub fn hold_a_tick(&self, session: &mut Session, jumps: bool) {
        let keys: &[KeyCode] = match (self.gait, jumps) {
            (Gait::Walk, false) => &[],
            (Gait::Walk, true) => &[KeyCode::Space],
            (Gait::Sprint, false) => &[KeyCode::LeftShift],
            (Gait::Sprint, true) => &[KeyCode::LeftShift, KeyCode::Space],
        };
        let held = Held {
            stick: self.toward,
            keys,
            ..Held::default()
        };
        session.hold(1, held);
    }
}

pub fn turned_right(degrees: u16) -> Vec2 {
    let (sin, cos) = f32::from(degrees).to_radians().sin_cos();
    RIGHT * sin + FORWARD * cos
}

/// A player's stick: it changes at any moment of a step. It turns back before the player leaves the open floor.
pub struct WanderingStick {
    random: u64,
}

impl WanderingStick {
    pub const START_M: [f64; 3] = [LANE_X_M, 0.05, LANE_START_Z_M - 12.0];

    pub fn new(seed: u64) -> Self {
        Self { random: seed }
    }

    fn below(&mut self, count: u64) -> u64 {
        self.random = self.random * 48_271 % 2_147_483_647;
        self.random % count
    }

    pub fn next(&mut self, player: WorldPosition) -> Stick {
        const TURN_BACK_DISTANCE_M: f32 = 7.0;
        let [start_x, _, start_z] = Self::START_M;
        let to_start = Vec2::new((start_x - player.x) as f32, (player.z - start_z) as f32);
        let asked = turned_right(self.below(24) as u16 * 15);
        let toward = if to_start.length() > TURN_BACK_DISTANCE_M {
            to_start.normalize()
        } else if self.below(6) == 0 {
            Vec2::ZERO
        } else {
            asked
        };
        let ticks = 20 + self.below(80);
        let gait = Gait::ALL[self.below(2) as usize];
        Stick::toward(toward, gait, ticks)
    }
}

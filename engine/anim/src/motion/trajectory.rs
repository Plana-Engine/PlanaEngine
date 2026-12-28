use std::array;

use plana_core::angle::Radians;
use plana_core::ground_motion::{GroundMoveLimits, facing_turn_step_rad, step_ground_velocity};
use plana_core::math::{DVec2, Vec2, Vec3, wrap_signed_rad, yaw_forward_xz, yaw_rad_of_xz};

use super::root::MotionRoot;
use super::{Activity, ActivityRules, PAST_TIMES_SEC, TRAJECTORY_TIMES_SEC};
use crate::inertialization::half_life_to_damping;

/// Places on the ground and where the character faces there, seen from the character.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct TrajectoryPoints {
    pub positions_m: [Vec2; 3],
    pub directions: [Vec2; 3],
}

/// The way the character is about to go, and the way it came.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Trajectory {
    pub future: TrajectoryPoints,
    pub past: Option<TrajectoryPoints>,
}

impl Trajectory {
    /// The velocity springs to the desired one, and the turn slows down to none.
    pub fn from_velocity(
        velocity_mps: Vec2,
        desired_velocity_mps: Vec2,
        velocity_half_life_sec: f32,
        yaw_rate_rad_per_sec: f32,
        turn_half_life_sec: f32,
    ) -> Self {
        let turn_decay = half_life_to_damping(turn_half_life_sec) * 0.5;
        Self {
            future: TrajectoryPoints {
                directions: TRAJECTORY_TIMES_SEC.map(|time_sec| {
                    let [once, twice] = decay_integrals(turn_decay, time_sec);
                    yaw_forward_xz(yaw_rate_rad_per_sec * (once + turn_decay * twice))
                }),
                positions_m: TRAJECTORY_TIMES_SEC.map(|time_sec| {
                    let half_damping = half_life_to_damping(velocity_half_life_sec) * 0.5;
                    let excess = velocity_mps - desired_velocity_mps;
                    let [once, twice] = decay_integrals(half_damping, time_sec);
                    desired_velocity_mps * time_sec
                        + excess * once
                        + excess * (half_damping * twice)
                }),
            },
            past: None,
        }
    }

    /// Plays forward how the character moves when `intent` stays as it is.
    pub fn on_ground(
        mut velocity_mps: Vec2,
        intent: Vec2,
        facing_yaw_rad: Option<Radians>,
        goal_speed_mps: f32,
        limits: &GroundMoveLimits,
    ) -> Self {
        const STEP_SEC: f32 = 1.0 / 60.0;
        let intent_length = intent.length();
        let has_input = intent_length > 0.1;
        let (desired, move_yaw_rad) = if has_input {
            (
                intent / intent_length * goal_speed_mps,
                yaw_rad_of_xz(intent),
            )
        } else {
            (Vec2::ZERO, 0.0)
        };
        let target_yaw_rad = facing_yaw_rad.map_or(move_yaw_rad, |yaw| yaw.0);
        let turns = has_input || facing_yaw_rad.is_some();
        let mut future = TrajectoryPoints::default();
        let mut position_m = Vec2::ZERO;
        let (mut yaw_rad, mut time_sec) = (0.0, 0.0);
        for (point, end_sec) in TRAJECTORY_TIMES_SEC.into_iter().enumerate() {
            while time_sec < end_sec - 1e-4 {
                velocity_mps = step_ground_velocity(
                    velocity_mps,
                    desired,
                    yaw_forward_xz(yaw_rad),
                    has_input,
                    limits,
                    STEP_SEC,
                );
                if turns {
                    let (sin, cos) = (target_yaw_rad - yaw_rad).sin_cos();
                    yaw_rad += facing_turn_step_rad(
                        sin.atan2(cos),
                        limits.turn_rate_rad_per_sec,
                        STEP_SEC,
                    );
                }
                position_m += velocity_mps * STEP_SEC;
                time_sec += STEP_SEC;
            }
            future.positions_m[point] = position_m;
            future.directions[point] = yaw_forward_xz(yaw_rad);
        }
        Self { future, past: None }
    }

    /// What it asks for where a clip of that activity fits better than any other. A steady move asks for nothing.
    pub fn wanted_activity(&self, rules: &ActivityRules) -> Option<Activity> {
        let first_speed_mps = self.future.positions_m[0].length() / TRAJECTORY_TIMES_SEC[0];
        let last_speed_mps = self.end_speed_mps();
        if last_speed_mps < rules.standing_speed_mps {
            Some(if first_speed_mps < rules.standing_speed_mps {
                Activity::Idle
            } else {
                Activity::Stopping
            })
        } else if first_speed_mps < rules.starting_speed_ratio * last_speed_mps {
            Some(Activity::Starting)
        } else {
            None
        }
    }

    /// Stands, or goes on at its speed without turning by more than `max_turn_rad`.
    pub fn is_steady_gait(&self, max_turn_rad: f32, rules: &ActivityRules) -> bool {
        if let Some(activity) = self.wanted_activity(rules) {
            return activity == Activity::Idle;
        }
        let min_cos = max_turn_rad.cos();
        let forward = yaw_forward_xz(0.0);
        let faces_forward =
            |direction: &Vec2| direction.dot(forward) >= min_cos * direction.length();
        let [first, before_last, last] = self.future.positions_m;
        let last = last - before_last;
        self.future.directions.iter().all(faces_forward)
            && first.dot(last) >= min_cos * first.length() * last.length()
    }

    /// Whether its way or its facing turns by `min_turn_deg` or more somewhere.
    pub fn turns(&self, min_turn_deg: f32) -> bool {
        let min_cos = min_turn_deg.to_radians().cos();
        let forward = yaw_forward_xz(0.0);
        let turned = |direction: &Vec2| direction.dot(forward) <= min_cos * direction.length();
        let [_, before_last, last] = self.future.positions_m;
        let last = last - before_last;
        (last.length() > 0.0 && turned(&last)) || self.future.directions.iter().any(turned)
    }

    pub fn end_speed_mps(&self) -> f32 {
        let [_, before_last, last] = self.future.positions_m;
        (last - before_last).length() / (TRAJECTORY_TIMES_SEC[2] - TRAJECTORY_TIMES_SEC[1])
    }
}

/// The integrals over time of `exp(-decay * t)` and of `t * exp(-decay * t)`.
fn decay_integrals(decay: f32, time_sec: f32) -> [f32; 2] {
    let left = (-decay * time_sec).exp();
    [
        (1.0 - left) / decay,
        (1.0 - left * (1.0 + decay * time_sec)) / (decay * decay),
    ]
}

#[derive(Clone, Copy, Debug, Default)]
struct RootSample {
    position_m: DVec2,
    yaw_rad: f32,
    time_sec: f32,
}

const HISTORY_CAPACITY: usize = 64;

/// Where the character was during the last second.
#[derive(Clone, Debug)]
pub struct RootHistory {
    samples: [RootSample; HISTORY_CAPACITY],
    count: usize,
    newest: usize,
    now_sec: f32,
}

impl Default for RootHistory {
    fn default() -> Self {
        Self {
            samples: [RootSample::default(); HISTORY_CAPACITY],
            count: 0,
            newest: 0,
            now_sec: 0.0,
        }
    }
}

impl RootHistory {
    pub fn record(&mut self, position_m: DVec2, yaw_rad: f32, delta_sec: f32) {
        const SPACING_SEC: f32 = 1.0 / 60.0;
        self.now_sec += delta_sec.max(0.0);
        let replaces_newest =
            self.count > 1 && self.now_sec - self.at_age(1).time_sec < SPACING_SEC;
        if !replaces_newest {
            if self.count > 0 {
                self.newest = (self.newest + 1) % HISTORY_CAPACITY;
            }
            self.count = (self.count + 1).min(HISTORY_CAPACITY);
        }
        self.samples[self.newest] = RootSample {
            position_m,
            yaw_rad,
            time_sec: self.now_sec,
        };
    }

    fn at_age(&self, age: usize) -> &RootSample {
        &self.samples[(self.newest + HISTORY_CAPACITY - age) % HISTORY_CAPACITY]
    }

    /// The way it came, seen from where it is now, in meters of a clip that is shown `travel_scale` times as far.
    /// Nothing before the first record.
    pub fn past(&self, travel_scale: f32) -> Option<TrajectoryPoints> {
        let last_age = self.count.checked_sub(1)?;
        let newest = *self.at_age(0);
        let found = PAST_TIMES_SEC.map(|ago_sec| {
            let wanted_sec = newest.time_sec - ago_sec;
            (1..=last_age)
                .find(|age| self.at_age(*age).time_sec <= wanted_sec)
                .map_or(*self.at_age(last_age), |age| {
                    sample_between(self.at_age(age), self.at_age(age - 1), wanted_sec)
                })
        });
        let root = MotionRoot {
            yaw_rad: newest.yaw_rad,
            ..MotionRoot::default()
        };
        Some(TrajectoryPoints {
            positions_m: array::from_fn(|point| {
                let back = found[point].position_m - newest.position_m;
                let offset = root.to_root_frame(Vec3::new(back.x as f32, 0.0, back.y as f32));
                Vec2::new(offset.x, offset.z) / travel_scale
            }),
            directions: array::from_fn(|point| {
                yaw_forward_xz(found[point].yaw_rad - newest.yaw_rad)
            }),
        })
    }
}

fn sample_between(older: &RootSample, newer: &RootSample, time_sec: f32) -> RootSample {
    let span_sec = newer.time_sec - older.time_sec;
    let share = if span_sec > 1e-6 {
        ((time_sec - older.time_sec) / span_sec).clamp(0.0, 1.0)
    } else {
        0.0
    };
    RootSample {
        position_m: older.position_m * f64::from(1.0 - share) + newer.position_m * f64::from(share),
        yaw_rad: older.yaw_rad + wrap_signed_rad(newer.yaw_rad - older.yaw_rad) * share,
        time_sec,
    }
}

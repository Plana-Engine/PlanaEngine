use plana_core::math::{DVec2, FloatExt, Vec2};

use super::{
    CostBreakdown, Features, Goal, RootHistory, SearchExclusion, SituationState, Trajectory,
};

/// The way that the entity's own motion leads to.
#[derive(Clone, Copy, Debug, Default)]
pub struct TrajectoryState {
    pub predicted: bool,
    pub path: Trajectory,
    pub previous: Option<PreviousMotion>,
    pub yaw_rate_rad_per_sec: f32,
}

#[derive(Clone, Copy, Debug)]
pub struct PreviousMotion {
    pub velocity_mps: Vec2,
    pub yaw_rad: f32,
}

#[derive(Clone, Copy, Debug, Default)]
pub struct WorldGoal {
    pub yaw_rad: f32,
    pub travel_yaw_rad: Option<f32>,
    pub speed_mps: f32,
}

/// How the clips of a database are shown at the speed and the size of a character.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct GaitScale {
    /// Seconds of a clip in a second.
    pub playback: f32,
    /// How far the character goes for a meter of the clip.
    pub travel: f32,
}

impl Default for GaitScale {
    fn default() -> Self {
        Self::of_size(1.0)
    }
}

impl GaitScale {
    /// A character of another size, moving as recorded.
    pub fn of_size(size: f32) -> Self {
        Self {
            playback: 1.0,
            travel: size,
        }
    }

    /// Faster steps make up for most of another speed, longer ones for the rest. As recorded where no more than
    /// `max_change_ratio` is missing.
    pub fn for_speed(
        speed_mps: f32,
        size: f32,
        recorded_speeds_mps: &[f32],
        max_change_ratio: f32,
    ) -> Self {
        const MAX_PLAYBACK: f32 = 1.3;
        let ratios = recorded_speeds_mps
            .iter()
            .map(|recorded_mps| speed_mps / (recorded_mps * size).max(1e-3));
        let ratio = ratios.min_by(|a, b| a.ln().abs().total_cmp(&b.ln().abs()));
        let ratio = ratio
            .filter(|ratio| (ratio - 1.0).abs() > max_change_ratio)
            .unwrap_or(1.0);
        let playback = ratio.clamp(1.0 / MAX_PLAYBACK, MAX_PLAYBACK);
        Self {
            playback,
            travel: size * ratio / playback,
        }
    }

    pub fn speed(&self) -> f32 {
        self.playback * self.travel
    }

    pub fn lerp(&self, other: Self, share: f32) -> Self {
        Self {
            playback: self.playback.lerp(other.playback, share),
            travel: self.travel.lerp(other.travel, share),
        }
    }
}

/// The goal that the playing clip was chosen for.
#[derive(Clone, Copy, Debug)]
pub struct Commitment {
    pub arrive_at_clip_sec: f32,
    pub goal: WorldGoal,
}

#[derive(Clone, Copy, Debug)]
pub struct ClipMoment {
    pub clip: usize,
    pub time_sec: f32,
}

/// How far the shown character is from its capsule, which it follows softly.
#[derive(Clone, Copy, Debug, Default)]
pub struct RootFollow {
    pub offset_m: Vec2,
    pub yaw_offset_rad: f32,
}

/// What the last search looked for.
#[derive(Clone, Copy, Debug)]
pub struct LastSearch {
    pub trajectory: Trajectory,
    pub query: Features,
    pub goal: Goal,
    pub situation: SituationState,
    pub exclusion: Option<SearchExclusion>,
}

/// What motion matching carries to the next tick.
#[derive(Clone, Debug, Default)]
pub struct MotionMatchingState {
    /// None while no clip of the database is shown.
    pub playing: Option<ClipMoment>,
    /// It follows its goal softly.
    pub gait_scale: GaitScale,
    pub gait_scale_goal: GaitScale,
    /// Natural logarithm of how much faster the steps go because the entity is faster than the clip.
    pub step_rate_log: f32,
    pub since_search_sec: f32,
    pub current_frame: Option<usize>,
    pub jump_pending: bool,
    pub jump_from: Option<ClipMoment>,
    pub situation: SituationState,
    pub last_search: Option<LastSearch>,
    pub commitment: Option<Commitment>,
    pub last_searched_goal: Option<WorldGoal>,
    /// 0 is the left one.
    pub lower_foot: Option<usize>,
    pub root_follow: Option<RootFollow>,
    pub travel_mps: Vec2,
    pub leftover_mps: Vec2,
    /// From the way of the clip to the way the character goes.
    pub way_off_rad: f32,
    pub previous_entity_position_m: DVec2,
    pub previous_entity_yaw_rad: f32,
    pub predicted_path_world_m: [DVec2; 3],
    pub playing_path_world_m: [DVec2; 3],
    pub history: RootHistory,
    pub last_cost: f32,
    pub jump_count: u32,
    pub plays_blend_space: bool,
    pub steady_gait_sec: f32,
    pub source_switch_count: u32,
    /// Nothing while there is no such frame.
    pub current_breakdown: Option<CostBreakdown>,
    pub best_breakdown: Option<CostBreakdown>,
}

impl MotionMatchingState {
    /// Seconds of the playing clip in a second.
    pub fn playback(&self) -> f32 {
        self.gait_scale.playback * self.step_rate_log.exp()
    }
}

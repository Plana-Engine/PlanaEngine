//! Motion matching: every tick the character plays the recorded frame that fits its pose and its way best.

mod clip_move;
mod database;
mod root;
mod search;
mod situation;
mod state;
mod trajectory;

pub use clip_move::{ClipGait, ClipMove};
pub use database::{
    Activity, ActivityRules, ClipSampler, DatabaseFrame, FeatureJoints, FeatureWeights,
    MotionDatabase, SourceClip, label_activities,
};
pub use root::MotionRoot;
pub use search::{
    Arrival, ArrivalRules, CostBreakdown, GaitQuery, Goal, SearchExclusion, SearchResult, ShownPose,
};
pub use situation::{MotionClip, Situation, SituationState};
pub use state::{
    ClipMoment, Commitment, GaitScale, LastSearch, MotionMatchingState, PreviousMotion, RootFollow,
    TrajectoryState, WorldGoal,
};
pub use trajectory::{RootHistory, Trajectory, TrajectoryPoints};

pub const TRAJECTORY_TIMES_SEC: [f32; 3] = [0.333_333, 0.666_667, 1.0];
// Past trajectory sampling from O3DE motion_matching Gem (Apache-2.0 OR MIT).
pub const PAST_TIMES_SEC: [f32; 3] = [0.233_333, 0.466_667, 0.7];

pub const FEATURE_COUNT: usize = 39;
pub type Features = [f32; FEATURE_COUNT];

/// Where each group of features begins; it ends where the next one begins.
pub mod feature {
    pub const FOOT_POSITION: usize = 0;
    pub const FOOT_VELOCITY: usize = 6;
    pub const HIPS_VELOCITY: usize = 12;
    pub const TRAJECTORY_POSITION: usize = 15;
    pub const TRAJECTORY_DIRECTION: usize = 21;
    pub const PAST_POSITION: usize = 27;
    pub const PAST_DIRECTION: usize = 33;
}

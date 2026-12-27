use crate::evaluation::{RootMotionSpan, WorkItem};
use crate::scratch::WorkerScratch;

pub fn predict_trajectory(_: &mut WorkItem, _: &mut WorkerScratch) {}
pub fn advance_motion_matching(_: &mut WorkItem, _: &mut WorkerScratch) {}
pub fn begin_motion_jump_inertialization(_: &mut WorkItem, _: &mut WorkerScratch) {}
pub fn blend_land_pose(_: &mut WorkItem, _: &mut WorkerScratch) {}
pub fn match_phase_to_shown_pose(_: &mut WorkItem, _: &mut WorkerScratch) {}
pub fn update_steady_gait_blend(_: &mut WorkItem, _: &mut WorkerScratch) {}
pub fn update_turn_around(_: &mut WorkItem, _: &mut WorkerScratch) {}
pub fn sample_graph_pose(_: &mut WorkItem, _: &mut WorkerScratch) -> Option<RootMotionSpan> {
    None
}
pub fn choose_moving_state_clip(_: &WorkItem, _: f32, _: &mut WorkerScratch) -> Option<usize> {
    None
}
pub fn state_start_sec(_: &WorkItem) -> f32 {
    0.0
}
pub fn jumps_between_motions(_: &WorkItem) -> bool {
    false
}
pub fn land_clip_starts_to_fade(_: &WorkItem) -> bool {
    false
}
pub fn plays_state_clip(_: &WorkItem) -> bool {
    false
}

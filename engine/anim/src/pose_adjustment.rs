use crate::evaluation::{RootMotionSpan, WorkItem};
use crate::scratch::WorkerScratch;

pub fn extract_root_motion(_: &mut WorkItem, _: &RootMotionSpan, _: &mut WorkerScratch) {}
pub fn apply_upper_body_layer(_: &mut WorkItem, _: &mut WorkerScratch) {}
pub fn apply_locomotion_adjustments(_: &mut WorkItem, _: &mut WorkerScratch) {}
pub fn apply_look_at_and_hand_ik(_: &mut WorkItem, _: &mut WorkerScratch) {}

use std::array;
use std::ops::Range;

use plana_asset::skeleton::Skeleton;
use plana_core::math::{Quat, Vec2, Vec3, wrap_signed_rad, yaw_forward_xz, yaw_rad_of};
use plana_core::reflect::Reflect;
use rayon::prelude::*;

use super::root::MotionRoot;
use super::{FEATURE_COUNT, Features, PAST_TIMES_SEC, TRAJECTORY_TIMES_SEC, feature};
use crate::pose::{JointTransform, bind_model_rotation, compute_model_matrices};
use crate::scratch::WorkerScratch;

const SAMPLE_RATE_HZ: f32 = 30.0;

#[derive(Clone, Copy, Debug, Reflect)]
pub struct FeatureWeights {
    #[field(default = 0.75, at_least = 0.0)]
    pub foot_position_weight: f32,
    #[field(default = 1.0, at_least = 0.0)]
    pub foot_velocity_weight: f32,
    #[field(default = 1.0, at_least = 0.0)]
    pub hips_velocity_weight: f32,
    #[field(default = 1.0, at_least = 0.0)]
    pub trajectory_position_weight: f32,
    #[field(default = 1.5, at_least = 0.0)]
    pub trajectory_direction_weight: f32,
    #[field(at_least = 0.0)]
    pub past_trajectory_weight: f32,
}

#[derive(Clone, Copy, Debug, Default)]
pub struct FeatureJoints {
    pub hips: u32,
    pub left_foot: u32,
    pub right_foot: u32,
    /// Left and right. Aim clips need them.
    pub upper_arms: Option<[u32; 2]>,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Activity {
    #[default]
    Moving,
    Idle,
    Starting,
    Stopping,
}

#[derive(Clone, Copy, Debug, Reflect)]
pub struct ActivityRules {
    #[field(default = 0.2, at_least = 0.0)]
    pub standing_speed_mps: f32,
    #[field(default = 0.8, at_least = 0.0)]
    pub activity_window_sec: f32,
    #[field(default = 0.6, at_least = 0.0)]
    pub starting_speed_ratio: f32,
}

#[derive(Clone, Copy, Debug, Default)]
pub struct DatabaseFrame {
    pub clip: usize,
    pub time_sec: f32,
    /// Near a moment with both feet off the ground.
    pub running: bool,
    /// Left, right.
    pub foot_stands: [bool; 2],
    /// At the end of the trajectory that the features of this frame describe.
    pub end_speed_mps: f32,
    /// Clip time left after this frame, up to the last frame in the database.
    pub remaining_sec: f32,
    /// How far the clip still goes.
    pub way_left_m: f32,
    pub activity: Activity,
}

/// The frames of all clips, with what the search compares.
#[derive(Clone, Debug)]
pub struct MotionDatabase {
    pub sample_rate_hz: f32,
    pub frames: Vec<DatabaseFrame>,
    /// One row for each frame.
    pub features: Vec<Features>,
    pub offset: Features,
    pub scale: Features,
    /// Of every clip.
    pub roots: Vec<Vec<MotionRoot>>,
    /// How fast the clips walk and run while they go straight on.
    pub steady_speeds_mps: Vec<f32>,
    pub hips_bind_rotation: Quat,
}

/// The pose of a source clip at a time.
pub trait ClipSampler: Fn(usize, f32, &mut Vec<JointTransform>, &mut WorkerScratch) + Sync {}
impl<F: Fn(usize, f32, &mut Vec<JointTransform>, &mut WorkerScratch) + Sync> ClipSampler for F {}

#[derive(Clone, Copy, Debug, Default)]
pub struct SourceClip {
    pub duration_sec: f32,
    /// The root of an aim clip faces where the shoulders do, and aim clips do not change how the features of the others
    /// are scaled.
    pub aims: bool,
}

impl MotionDatabase {
    pub fn build(
        skeleton: &Skeleton,
        joints: &FeatureJoints,
        sources: &[SourceClip],
        sampler: &impl ClipSampler,
        weights: &FeatureWeights,
        rules: &ActivityRules,
    ) -> Self {
        let mut database = Self {
            sample_rate_hz: SAMPLE_RATE_HZ,
            frames: Vec::new(),
            features: Vec::new(),
            offset: [0.0; FEATURE_COUNT],
            scale: [0.0; FEATURE_COUNT],
            roots: Vec::new(),
            steady_speeds_mps: Vec::new(),
            hips_bind_rotation: bind_model_rotation(skeleton, joints.hips),
        };
        let tracks: Vec<Track> = sources
            .par_iter()
            .enumerate()
            .map(|(source, clip)| {
                let shoulders = joints.upper_arms.filter(|_| clip.aims);
                let bind = database.hips_bind_rotation;
                Track::sample(
                    skeleton,
                    joints,
                    shoulders,
                    bind,
                    clip.duration_sec,
                    |time, pose, scratch| {
                        sampler(source, time, pose, scratch);
                    },
                )
            })
            .collect();
        for (clip, track) in tracks.into_iter().enumerate() {
            database.add_frames(clip, &track, rules);
            database.roots.push(track.roots);
        }
        for index in (1..database.frames.len()).rev() {
            let next = database.frames[index];
            let frame = &mut database.frames[index - 1];
            if next.clip == frame.clip {
                frame.remaining_sec = next.remaining_sec + (next.time_sec - frame.time_sec);
            }
        }
        database.steady_speeds_mps = [false, true]
            .into_iter()
            .filter_map(|runs| database.steady_speed_mps(runs, sources))
            .collect();
        database.normalize(weights, sources);
        database
    }

    pub fn is_empty(&self) -> bool {
        self.frames.is_empty()
    }

    pub fn duration_sec(&self, clip: usize) -> f32 {
        (self.roots[clip].len() - 1) as f32 / self.sample_rate_hz
    }

    /// Adds a frame for every sample whose whole future trajectory lies inside the clip.
    fn add_frames(&mut self, clip: usize, track: &Track, rules: &ActivityRules) {
        let horizon = samples_in(TRAJECTORY_TIMES_SEC[2]);
        let last_stretch_start = samples_in(TRAJECTORY_TIMES_SEC[1]);
        let last_stretch_sec = (horizon - last_stretch_start) as f32 / SAMPLE_RATE_HZ;
        if track.hips.len() <= horizon + 1 {
            return;
        }
        let running = label_running(track);
        let stands = track.feet.each_ref().map(|foot| label_standing(foot));
        let activities = label_activities(&track.roots, SAMPLE_RATE_HZ, rules);
        let end_m = track.roots[track.roots.len() - 1].position_m;
        for sample in 0..track.hips.len() - horizon {
            let last_stretch_m = track.roots[sample + horizon].position_m
                - track.roots[sample + last_stretch_start].position_m;
            self.frames.push(DatabaseFrame {
                clip,
                time_sec: sample as f32 / SAMPLE_RATE_HZ,
                running: running[sample],
                foot_stands: [stands[0][sample], stands[1][sample]],
                end_speed_mps: Vec2::new(last_stretch_m.x, last_stretch_m.z).length()
                    / last_stretch_sec.max(1e-3),
                remaining_sec: 0.0,
                way_left_m: end_m.distance(track.roots[sample].position_m),
                activity: activities[sample],
            });
            self.features.push(track.features(sample, SAMPLE_RATE_HZ));
        }
    }

    /// The middle one of all frames that go straight on. Before the features are normalized.
    fn steady_speed_mps(&self, runs: bool, sources: &[SourceClip]) -> Option<f32> {
        const STRAIGHT_COS: f32 = 0.985;
        const SPEED_CHANGE_RATIO: f32 = 0.1;
        let forward = yaw_forward_xz(0.0);
        let goes_on = |features: &Features| {
            let point = |at: usize| Vec2::new(features[at], features[at + 1]);
            let near_m = point(feature::TRAJECTORY_POSITION);
            let far_m = point(feature::TRAJECTORY_POSITION + 4);
            let faces = point(feature::TRAJECTORY_DIRECTION + 4);
            let change_m = (far_m - near_m * 3.0).length();
            faces.dot(forward) > STRAIGHT_COS
                && far_m.dot(forward) > STRAIGHT_COS * far_m.length()
                && change_m < SPEED_CHANGE_RATIO * far_m.length()
        };
        let mut speeds_mps: Vec<f32> = (self.frames.iter().zip(&self.features))
            .filter(|(frame, features)| {
                frame.activity != Activity::Idle
                    && frame.running == runs
                    && !sources[frame.clip].aims
                    && goes_on(features)
            })
            .map(|(frame, _)| frame.end_speed_mps)
            .collect();
        speeds_mps.sort_by(f32::total_cmp);
        speeds_mps.get(speeds_mps.len() / 2).copied()
    }

    /// Brings the features to one scale, so that a weight means the same for all of them.
    fn normalize(&mut self, weights: &FeatureWeights, sources: &[SourceClip]) {
        let is_measured = |frame: &DatabaseFrame| !sources[frame.clip].aims;
        let measured: Vec<&Features> = self
            .frames
            .iter()
            .zip(&self.features)
            .filter(|(frame, _)| is_measured(frame))
            .map(|(_, features)| features)
            .collect();
        let count = measured.len().max(1) as f64;
        let mean: [f64; FEATURE_COUNT] = array::from_fn(|column| {
            measured
                .iter()
                .map(|row| f64::from(row[column]))
                .sum::<f64>()
                / count
        });
        let deviation: [f64; FEATURE_COUNT] = array::from_fn(|column| {
            let squares = measured.iter().map(|row| {
                let delta = f64::from(row[column]) - mean[column];
                delta * delta
            });
            (squares.sum::<f64>() / count).sqrt()
        });
        for (columns, weight) in feature_groups(weights) {
            let width = columns.len() as f64;
            let group_deviation = deviation[columns.clone()].iter().sum::<f64>() / width;
            let scale = group_deviation.max(1e-4) as f32 / weight.max(1e-4);
            self.scale[columns].fill(scale);
        }
        self.offset = mean.map(|value| value as f32);
        for row in &mut self.features {
            *row = normalized(row, &self.offset, &self.scale);
        }
    }

    fn recorded_feature(&self, frame: usize, column: usize) -> f32 {
        self.features[frame][column] * self.scale[column] + self.offset[column]
    }

    /// Over the ground, as the clip was recorded.
    pub fn hips_speed_mps(&self, frame: usize) -> f32 {
        let velocity = |axis: usize| self.recorded_feature(frame, feature::HIPS_VELOCITY + axis);
        velocity(0).hypot(velocity(2))
    }

    /// Of the left and the right ankle over the floor.
    pub fn foot_heights_m(&self, frame: usize) -> [f32; 2] {
        [0, 1].map(|side| self.recorded_feature(frame, feature::FOOT_POSITION + side * 3 + 1))
    }

    /// Where a clip has brought the character at a time.
    pub fn root_at(&self, clip: usize, time_sec: f32) -> MotionRoot {
        let Some(roots) = self.roots.get(clip).filter(|roots| !roots.is_empty()) else {
            return MotionRoot::default();
        };
        let last = roots.len() - 1;
        let at = (time_sec * self.sample_rate_hz).clamp(0.0, last as f32);
        let low = (at as usize).min(last);
        let (from, to) = (roots[low], roots[(low + 1).min(last)]);
        let share = at - low as f32;
        MotionRoot {
            position_m: from.position_m.lerp(to.position_m, share),
            yaw_rad: from.yaw_rad + wrap_signed_rad(to.yaw_rad - from.yaw_rad) * share,
        }
    }

    /// The frame of a clip that is nearest to a time.
    pub fn frame_at(&self, clip: usize, time_sec: f32) -> Option<usize> {
        let distance = |frame: usize| (self.frames[frame].time_sec - time_sec).abs();
        let start = self.frames.partition_point(|frame| frame.clip < clip);
        let end = self.frames.partition_point(|frame| frame.clip <= clip);
        (start..end).min_by(|a, b| distance(*a).total_cmp(&distance(*b)))
    }
}

pub(super) fn normalized(row: &Features, offset: &Features, scale: &Features) -> Features {
    array::from_fn(|column| (row[column] - offset[column]) / scale[column])
}

fn feature_groups(weights: &FeatureWeights) -> [(Range<usize>, f32); 7] {
    [
        (
            feature::FOOT_POSITION..feature::FOOT_VELOCITY,
            weights.foot_position_weight,
        ),
        (
            feature::FOOT_VELOCITY..feature::HIPS_VELOCITY,
            weights.foot_velocity_weight,
        ),
        (
            feature::HIPS_VELOCITY..feature::TRAJECTORY_POSITION,
            weights.hips_velocity_weight,
        ),
        (
            feature::TRAJECTORY_POSITION..feature::TRAJECTORY_DIRECTION,
            weights.trajectory_position_weight,
        ),
        (
            feature::TRAJECTORY_DIRECTION..feature::PAST_POSITION,
            weights.trajectory_direction_weight,
        ),
        (
            feature::PAST_POSITION..feature::PAST_DIRECTION,
            weights.past_trajectory_weight,
        ),
        (
            feature::PAST_DIRECTION..FEATURE_COUNT,
            weights.past_trajectory_weight,
        ),
    ]
}

fn samples_in(time_sec: f32) -> usize {
    (time_sec * SAMPLE_RATE_HZ).round() as usize
}

/// How the parts of the body that the search looks at move through a clip.
#[derive(Clone, Debug, Default)]
pub(super) struct Track {
    pub hips: Vec<Vec3>,
    /// Left, right.
    pub feet: [Vec<Vec3>; 2],
    pub roots: Vec<MotionRoot>,
}

impl Track {
    fn sample(
        skeleton: &Skeleton,
        joints: &FeatureJoints,
        shoulders: Option<[u32; 2]>,
        hips_bind_rotation: Quat,
        duration_sec: f32,
        sampler: impl Fn(f32, &mut Vec<JointTransform>, &mut WorkerScratch),
    ) -> Self {
        let mut track = Self::default();
        let mut scratch = WorkerScratch::default();
        let (mut pose, mut model) = (Vec::new(), Vec::new());
        for sample in 0..=(duration_sec * SAMPLE_RATE_HZ).floor() as usize {
            sampler(
                duration_sec.min(sample as f32 / SAMPLE_RATE_HZ),
                &mut pose,
                &mut scratch,
            );
            compute_model_matrices(skeleton, &pose, &mut model);
            let position = |joint: u32| model[joint as usize].w_axis.truncate();
            track.hips.push(position(joints.hips));
            track.feet[0].push(position(joints.left_foot));
            track.feet[1].push(position(joints.right_foot));
            let mut root = MotionRoot::of_hips(&model[joints.hips as usize], hips_bind_rotation);
            if let Some([left, right]) = shoulders {
                // Square to the line between the shoulders: it leans less toward the move than the chest bone does.
                root.yaw_rad = yaw_rad_of(Vec3::Y.cross(position(right) - position(left)));
            }
            track.roots.push(root);
        }
        track.roots = smooth_roots(&track.roots);
        track
    }

    /// What the search compares of one sample, not normalized yet.
    pub fn features(&self, sample: usize, sample_rate_hz: f32) -> Features {
        let root = self.roots[sample];
        let last = self.hips.len() - 1;
        let next = (sample + 1).min(last);
        let previous = if next == sample {
            sample.saturating_sub(1)
        } else {
            sample
        };
        let per_sec = sample_rate_hz / (next - previous).max(1) as f32;
        let velocity = |positions: &[Vec3]| {
            root.to_root_frame((positions[next] - positions[previous]) * per_sec)
        };
        let mut features = [0.0; FEATURE_COUNT];
        let mut write_vec3 = |at: usize, value: Vec3| {
            features[at..at + 3].copy_from_slice(&[value.x, value.y, value.z]);
        };
        for (side, foot) in self.feet.iter().enumerate() {
            let position = root.to_root_frame(foot[sample] - root.position_m);
            write_vec3(feature::FOOT_POSITION + side * 3, position);
            write_vec3(feature::FOOT_VELOCITY + side * 3, velocity(foot));
        }
        write_vec3(feature::HIPS_VELOCITY, velocity(&self.hips));

        let mut write_place = |position_at: usize, direction_at: usize, there: MotionRoot| {
            let offset = root.to_root_frame(there.position_m - root.position_m);
            features[position_at] = offset.x;
            features[position_at + 1] = offset.z;
            let direction = yaw_forward_xz(there.yaw_rad - root.yaw_rad);
            features[direction_at] = direction.x;
            features[direction_at + 1] = direction.y;
        };
        let samples = |time_sec: f32| (time_sec * sample_rate_hz).round() as usize;
        for point in 0..TRAJECTORY_TIMES_SEC.len() {
            let ahead = (sample + samples(TRAJECTORY_TIMES_SEC[point])).min(last);
            write_place(
                feature::TRAJECTORY_POSITION + point * 2,
                feature::TRAJECTORY_DIRECTION + point * 2,
                self.roots[ahead],
            );
            let back = sample.saturating_sub(samples(PAST_TIMES_SEC[point]));
            write_place(
                feature::PAST_POSITION + point * 2,
                feature::PAST_DIRECTION + point * 2,
                self.roots[back],
            );
        }
        features
    }
}

/// Takes the sway of the hips out of the way the character goes.
fn smooth_roots(roots: &[MotionRoot]) -> Vec<MotionRoot> {
    if roots.len() < 3 {
        return roots.to_vec();
    }
    let mut yaws = vec![roots[0].yaw_rad];
    for pair in roots.windows(2) {
        let turn_rad = wrap_signed_rad(pair[1].yaw_rad - pair[0].yaw_rad);
        yaws.push(yaws[yaws.len() - 1] + turn_rad);
    }
    let positions: Vec<Vec3> = roots.iter().map(|root| root.position_m).collect();
    let positions = smooth(&positions, &gauss_kernel(0.2));
    let yaws = smooth(&yaws, &gauss_kernel(0.25));
    positions
        .into_iter()
        .zip(yaws)
        .map(|(position, yaw_rad)| MotionRoot {
            position_m: Vec3::new(position.x, 0.0, position.z),
            yaw_rad,
        })
        .collect()
}

fn gauss_kernel(sigma_sec: f32) -> Vec<f32> {
    let sigma = (sigma_sec * SAMPLE_RATE_HZ).max(0.5);
    let radius = (sigma * 3.0).ceil() as i32;
    let weights: Vec<f32> = (-radius..=radius)
        .map(|offset| {
            let ratio = offset as f32 / sigma;
            (-0.5 * ratio * ratio).exp()
        })
        .collect();
    let sum: f32 = weights.iter().sum();
    weights.into_iter().map(|weight| weight / sum).collect()
}

/// Past an end the movement goes on as it was, so that a cut clip keeps its speed there.
fn smooth<T>(values: &[T], kernel: &[f32]) -> Vec<T>
where
    T: Copy + Default + std::ops::Add<Output = T> + std::ops::Sub<Output = T>,
    T: std::ops::Mul<f32, Output = T>,
{
    let last = values.len() as i64 - 1;
    let radius = (kernel.len() / 2) as i64;
    let at = |index: i64| {
        let inside = index.clamp(0, last);
        let mirrored = (2 * inside - index).clamp(0, last);
        values[inside as usize] * 2.0 - values[mirrored as usize]
    };
    (0..=last)
        .map(|center| {
            (center - radius..)
                .zip(kernel)
                .fold(T::default(), |sum, (index, weight)| {
                    sum + at(index) * *weight
                })
        })
        .collect()
}

fn lowest(positions: &[Vec3]) -> f32 {
    positions
        .iter()
        .map(|position| position.y)
        .fold(f32::INFINITY, f32::min)
}

const PLANTED_CLEARANCE_M: f32 = 0.05;

fn label_standing(foot: &[Vec3]) -> Vec<bool> {
    const MAX_SPEED_MPS: f32 = 0.6;
    let planted_m = lowest(foot) + PLANTED_CLEARANCE_M;
    (0..foot.len())
        .map(|sample| {
            let before = sample.saturating_sub(1);
            let after = (sample + 1).min(foot.len() - 1);
            let moved = foot[after] - foot[before];
            let elapsed_sec = (after - before).max(1) as f32 / SAMPLE_RATE_HZ;
            foot[sample].y <= planted_m && moved.x.hypot(moved.z) / elapsed_sec <= MAX_SPEED_MPS
        })
        .collect()
}

fn label_running(track: &Track) -> Vec<bool> {
    let [left, right] = &track.feet;
    let planted_m = [left, right].map(|foot| lowest(foot) + PLANTED_CLEARANCE_M);
    let flies: Vec<bool> = left
        .iter()
        .zip(right)
        .map(|(left, right)| left.y > planted_m[0] && right.y > planted_m[1])
        .collect();
    let window = samples_in(0.25);
    (0..flies.len())
        .map(|sample| {
            let end = (sample + window + 1).min(flies.len());
            flies[sample.saturating_sub(window)..end].contains(&true)
        })
        .collect()
}

pub fn label_activities(
    roots: &[MotionRoot],
    sample_rate_hz: f32,
    rules: &ActivityRules,
) -> Vec<Activity> {
    if roots.len() < 2 {
        return vec![Activity::Moving; roots.len()];
    }
    let standing: Vec<bool> = (0..roots.len())
        .map(|sample| {
            let before = sample.saturating_sub(1);
            let after = (sample + 1).min(roots.len() - 1);
            let travel = roots[after].position_m - roots[before].position_m;
            let speed_mps = travel.x.hypot(travel.z) * sample_rate_hz / (after - before) as f32;
            speed_mps < rules.standing_speed_mps
        })
        .collect();
    let since_standing = samples_since(standing.iter().copied());
    let mut until_standing = samples_since(standing.iter().rev().copied());
    until_standing.reverse();
    let window = (rules.activity_window_sec * sample_rate_hz).round() as usize;
    since_standing
        .into_iter()
        .zip(until_standing)
        .map(|(since, until)| match (since, until) {
            (Some(0), _) => Activity::Idle,
            (since, Some(until)) if until <= window && since.is_none_or(|since| until <= since) => {
                Activity::Stopping
            }
            (Some(since), _) if since <= window => Activity::Starting,
            _ => Activity::Moving,
        })
        .collect()
}

/// For each sample, how many samples ago one was true.
fn samples_since(flags: impl Iterator<Item = bool>) -> Vec<Option<usize>> {
    flags
        .scan(None, |since: &mut Option<usize>, flag| {
            *since = if flag {
                Some(0)
            } else {
                since.map(|samples| samples + 1)
            };
            Some(*since)
        })
        .collect()
}

//! Animation graph files: which clips a character plays while it moves, in its states and with its upper body.

use std::collections::BTreeMap;

use plana_asset::humanoid::{Avatar, BoneId};
use plana_asset::skeleton::Skeleton;
use plana_core::angle::Degrees;
use plana_core::asset_path::AnimationClipPath;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::math::Vec2;
use plana_core::reader::JsonObjectReader;
use plana_core::string_id::StringId;
use plana_platform::json_library::{JsonDocument, JsonLibrary};

use crate::components::Posture;
use crate::motion::{ActivityRules, ArrivalRules, FeatureWeights, PlaybackVariant};
use crate::runtime::AnimatorRuntime;
use crate::turn_around::TurnAroundDescription;

pub type AnimationGraphs = JsonLibrary<AnimationGraph>;

/// A clip for one velocity of the character: x right, y = local z (forward is -y).
#[derive(Clone, Debug, PartialEq)]
pub struct BlendSample {
    pub clip_path: AnimationClipPath,
    pub velocity: Vec2,
    pub playback_scale: f32,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Foot {
    Left,
    Right,
}

#[derive(Clone, Debug)]
pub struct NotifyTrigger {
    pub event_name: StringId,
    pub normalized_phase: f32,
    pub min_speed_mps: f32,
    pub foot: Option<Foot>,
}

#[derive(Clone, Debug)]
pub struct StateClip {
    pub clip_path: AnimationClipPath,
    pub looping: bool,
    pub extract_root_motion: bool,
    pub on_finish_state: StringId,
    pub enter_half_life_sec: f32,
    pub moving_clips: Vec<AnimationClipPath>,
    pub moving_speed_mps: f32,
    pub fall_start_sec: f32,
    pub air_clip_path: AnimationClipPath,
    pub moving_air_clips: Vec<AnimationClipPath>,
    pub air_start_sec: f32,
    pub air_blend_sec: f32,
    pub air_rise_speed_mps: f32,
    pub air_fall_speed_mps: f32,
    pub land_clip_path: AnimationClipPath,
    pub moving_land_clips: Vec<AnimationClipPath>,
    pub land_contact_sec: f32,
    pub land_blend_out_sec: f32,
}

impl StateClip {
    pub const DEFAULT: Self = Self {
        clip_path: AnimationClipPath::new(""),
        looping: false,
        extract_root_motion: false,
        on_finish_state: StringId::EMPTY,
        enter_half_life_sec: 0.0,
        moving_clips: Vec::new(),
        moving_speed_mps: 1.0,
        fall_start_sec: 0.0,
        air_clip_path: AnimationClipPath::new(""),
        moving_air_clips: Vec::new(),
        air_start_sec: 0.0,
        air_blend_sec: 0.1,
        air_rise_speed_mps: 5.0,
        air_fall_speed_mps: 6.0,
        land_clip_path: AnimationClipPath::new(""),
        moving_land_clips: Vec::new(),
        land_contact_sec: 0.0,
        land_blend_out_sec: 0.2,
    };
}

#[derive(Clone, Debug)]
pub struct UpperBodyLayer {
    pub clip_path: AnimationClipPath,
    pub additive: bool,
    pub looping: bool,
    pub spine_feather_weight: f32,
    pub chest_feather_weight: f32,
}

impl UpperBodyLayer {
    pub const DEFAULT: Self = Self {
        clip_path: AnimationClipPath::new(""),
        additive: false,
        looping: true,
        spine_feather_weight: 0.45,
        chest_feather_weight: 0.85,
    };
}

#[derive(Clone, Debug)]
pub struct MotionMatchingDescription {
    pub clips: Vec<String>,
    pub variants: Vec<PlaybackVariant>,
    pub search_interval_sec: f32,
    pub min_cost_improvement: f32,
    pub upper_body_pose_jump_half_life_sec: f32,
    pub velocity_half_life_sec: f32,
    pub turn_half_life_sec: f32,
    pub acceleration_lookahead_sec: f32,
    pub predict_from_intent: bool,
    pub root_follow_half_life_sec: f32,
    pub root_yaw_follow_half_life_sec: f32,
    pub max_root_offset_m: f32,
    pub max_root_yaw_offset_deg: f32,
    pub torso_lead_ratio: f32,
    pub max_torso_lead_deg: f32,
    pub root_pull_ratio: f32,
    pub idle_pull_speed_mps: f32,
    pub idle_yaw_pull_deg_per_sec: f32,
    pub run_speed_mps: f32,
    pub gait_mismatch_cost: f32,
    pub gait_from_speed: bool,
    pub gait_flight_also_runs: bool,
    pub min_remaining_sec: f32,
    pub activity_mismatch_cost: f32,
    /// One cost for each of `clips`, or empty.
    pub clip_costs: Vec<f32>,
    pub arrival: ArrivalRules,
    pub clip_moves_capsule: bool,
    pub steer_deg_per_sec: f32,
    pub min_steer_sec: f32,
    pub max_speed_change_ratio: f32,
    /// Holds the share of its own turn that a standing turn clip may add to reach the asked facing.
    pub standing_steer_ratio: f32,
    /// One flag for each of `clips`, or empty. An aim clip plays only while the character is asked to face a yaw.
    pub aim_clips: Vec<bool>,
    /// One flag for each of `clips`, or empty. A turn clip plays only while the way ahead turns.
    pub turn_clips: Vec<bool>,
    pub turn_clip_min_deg: f32,
    pub steady_gait_blend: bool,
    pub steady_gait_hold_sec: f32,
    pub steady_gait_max_turn_deg: f32,
    pub steady_gait_max_root_offset_m: f32,
    pub weights: FeatureWeights,
    pub activities: ActivityRules,
    pub resting_travel_m: f32,
    pub footstep_margin_m: f32,
}

impl Default for MotionMatchingDescription {
    fn default() -> Self {
        Self {
            clips: Vec::new(),
            variants: Vec::new(),
            search_interval_sec: 0.1,
            min_cost_improvement: 0.25,
            upper_body_pose_jump_half_life_sec: 0.0,
            velocity_half_life_sec: 0.25,
            turn_half_life_sec: 0.3,
            acceleration_lookahead_sec: 0.3,
            predict_from_intent: false,
            root_follow_half_life_sec: 0.0,
            root_yaw_follow_half_life_sec: 0.0,
            max_root_offset_m: 0.3,
            max_root_yaw_offset_deg: 45.0,
            torso_lead_ratio: 0.0,
            max_torso_lead_deg: 45.0,
            root_pull_ratio: 0.0,
            idle_pull_speed_mps: 0.1,
            idle_yaw_pull_deg_per_sec: 20.0,
            run_speed_mps: 2.2,
            gait_mismatch_cost: 0.0,
            gait_from_speed: false,
            gait_flight_also_runs: false,
            min_remaining_sec: 0.0,
            activity_mismatch_cost: 0.0,
            clip_costs: Vec::new(),
            arrival: ArrivalRules::default(),
            clip_moves_capsule: false,
            steer_deg_per_sec: 90.0,
            min_steer_sec: 0.6,
            max_speed_change_ratio: 0.12,
            standing_steer_ratio: 0.5,
            aim_clips: Vec::new(),
            turn_clips: Vec::new(),
            turn_clip_min_deg: 90.0,
            steady_gait_blend: false,
            steady_gait_hold_sec: 0.3,
            steady_gait_max_turn_deg: 20.0,
            steady_gait_max_root_offset_m: 0.15,
            weights: FeatureWeights::default(),
            activities: ActivityRules::default(),
            resting_travel_m: 0.5,
            footstep_margin_m: 0.01,
        }
    }
}

impl MotionMatchingDescription {
    pub fn is_enabled(&self) -> bool {
        !self.clips.is_empty()
    }
}

#[derive(Clone, Debug)]
pub struct AnimationGraph {
    pub locomotion_samples: Vec<BlendSample>,
    pub blend_weight_half_life_sec: f32,
    pub first_step_turn_deg: Degrees,
    pub locomotion_notifies: Vec<NotifyTrigger>,
    pub states: BTreeMap<StringId, StateClip>,
    pub upper_body_layers: BTreeMap<StringId, UpperBodyLayer>,
    pub motion_matching: MotionMatchingDescription,
    pub turn_around: TurnAroundDescription,
}

impl Default for AnimationGraph {
    fn default() -> Self {
        Self {
            locomotion_samples: Vec::new(),
            blend_weight_half_life_sec: 0.06,
            first_step_turn_deg: Degrees(20.0),
            locomotion_notifies: Vec::new(),
            states: BTreeMap::new(),
            upper_body_layers: BTreeMap::new(),
            motion_matching: MotionMatchingDescription::default(),
            turn_around: TurnAroundDescription::default(),
        }
    }
}

impl AnimationGraph {
    /// The state that a character is to play; none for one that walks on the ground.
    pub fn find_target_state(&self, run: &AnimatorRuntime) -> Option<(StringId, &StateClip)> {
        if run.target_state == Posture::Grounded {
            return None;
        }
        let name = run.target_state_key();
        Some((name, self.states.get(&name)?))
    }
}

impl JsonDocument for AnimationGraph {
    const NAME: &str = "Animation graph";

    fn parse(root: &Json, path: &str) -> Result<Self> {
        let mut reader = JsonObjectReader::new(root, "");
        let mut graph = Self::default();
        read_graph(&mut reader, &mut graph);
        reader.finish().map_err(|error| error.context(path))?;
        Ok(graph)
    }

    fn inspect(&self, out: &mut Json) {
        fn sorted_names<T>(named: &BTreeMap<StringId, T>) -> Json {
            let mut names: Vec<&str> = named.keys().map(|name| name.text()).collect();
            names.sort_unstable();
            let mut array = Json::array();
            for name in names {
                array.push(name);
            }
            array
        }
        let locomotion = if self.motion_matching.is_enabled() {
            "motion_matching"
        } else {
            "blend_space"
        };
        out.set("Locomotion", locomotion);
        out.set("States", sorted_names(&self.states));
        out.set("UpperBodyLayers", sorted_names(&self.upper_body_layers));
    }
}

fn check(reader: &mut JsonObjectReader, key: &str, is_right: bool, message: &str) {
    if !is_right {
        reader.fail(key, message);
    }
}

fn read_not_negative(reader: &mut JsonObjectReader, key: &str, value: &mut f32) {
    reader.read(key, value);
    check(reader, key, *value >= 0.0, "must be >= 0");
}

fn read_positive(reader: &mut JsonObjectReader, key: &str, value: &mut f32) {
    reader.read(key, value);
    check(reader, key, *value > 0.0, "must be > 0");
}

fn read_fraction(reader: &mut JsonObjectReader, key: &str, value: &mut f32) {
    reader.read(key, value);
    check(
        reader,
        key,
        (0.0..=1.0).contains(value),
        "must be from 0 to 1",
    );
}

fn read_name(reader: &mut JsonObjectReader, key: &str, name: &mut StringId) {
    let mut text = String::new();
    reader.read(key, &mut text);
    *name = StringId::new(&text);
}

fn read_graph(reader: &mut JsonObjectReader, graph: &mut AnimationGraph) {
    let mut schema_version = 1_i64;
    reader.read("SchemaVersion", &mut schema_version);
    check(reader, "SchemaVersion", schema_version == 1, "must be 1");
    read_not_negative(
        reader,
        "BlendWeightHalfLifeSec",
        &mut graph.blend_weight_half_life_sec,
    );
    read_not_negative(reader, "FirstStepTurnDeg", &mut graph.first_step_turn_deg.0);
    reader.read_array("LocomotionBlendSpace2d", |reader| {
        graph.locomotion_samples.push(read_blend_sample(reader));
    });
    reader.read_array("LocomotionNotifies", |reader| {
        graph.locomotion_notifies.push(read_notify(reader));
    });
    reader.read_object("States", |states| {
        for name in states.keys() {
            let state = graph
                .states
                .entry(StringId::new(name))
                .or_insert(StateClip::DEFAULT);
            let mut has_next = true;
            let names: Vec<&String> = states.keys().collect();
            states.read_object(name, |reader| {
                read_state(reader, state);
                if !state.on_finish_state.is_empty() {
                    has_next = names
                        .iter()
                        .any(|name| *name == state.on_finish_state.text());
                }
                check(
                    reader,
                    "OnFinish",
                    has_next,
                    "must be a state of this graph (leave it out to end the action)",
                );
            });
        }
    });
    reader.read_object("UpperBodyLayers", |layers| {
        for name in layers.keys() {
            let layer = graph
                .upper_body_layers
                .entry(StringId::new(name))
                .or_insert(UpperBodyLayer::DEFAULT);
            layers.read_object(name, |reader| read_upper_body_layer(reader, layer));
        }
    });
    reader.read_object("MotionMatching", |reader| {
        read_motion_matching(reader, &mut graph.motion_matching);
    });
    reader.read_object("TurnAround", |reader| {
        read_turn_around(reader, &mut graph.turn_around);
    });
}

fn read_blend_sample(reader: &mut JsonObjectReader) -> BlendSample {
    let mut sample = BlendSample {
        clip_path: AnimationClipPath::default(),
        velocity: Vec2::ZERO,
        playback_scale: 1.0,
    };
    reader.read_required("Clip", &mut sample.clip_path);
    reader.read("Velocity", &mut sample.velocity);
    reader.read("PlaybackScale", &mut sample.playback_scale);
    sample
}

fn read_notify(reader: &mut JsonObjectReader) -> NotifyTrigger {
    let mut notify = NotifyTrigger {
        event_name: StringId::EMPTY,
        normalized_phase: 0.0,
        min_speed_mps: 0.25,
        foot: None,
    };
    let mut event = String::new();
    reader.read_required("Event", &mut event);
    notify.event_name = StringId::new(&event);
    read_fraction(reader, "Phase", &mut notify.normalized_phase);
    read_not_negative(reader, "MinSpeedMps", &mut notify.min_speed_mps);
    let mut foot = String::new();
    reader.read("Foot", &mut foot);
    notify.foot = match foot.as_str() {
        "left" => Some(Foot::Left),
        "right" => Some(Foot::Right),
        other => {
            check(reader, "Foot", other.is_empty(), "must be left or right");
            None
        }
    };
    notify
}

fn read_state(reader: &mut JsonObjectReader, state: &mut StateClip) {
    reader.read_required("Clip", &mut state.clip_path);
    reader.read("Looping", &mut state.looping);
    reader.read("ExtractRootMotion", &mut state.extract_root_motion);
    read_name(reader, "OnFinish", &mut state.on_finish_state);
    read_not_negative(reader, "EnterHalfLifeSec", &mut state.enter_half_life_sec);
    reader.read("MovingClips", &mut state.moving_clips);
    reader.read("MovingSpeedMps", &mut state.moving_speed_mps);
    read_not_negative(reader, "FallStartSec", &mut state.fall_start_sec);

    reader.read("AirClip", &mut state.air_clip_path);
    reader.read("MovingAirClips", &mut state.moving_air_clips);
    read_not_negative(reader, "AirStartSec", &mut state.air_start_sec);
    read_positive(reader, "AirBlendSec", &mut state.air_blend_sec);
    reader.read("AirRiseSpeedMps", &mut state.air_rise_speed_mps);
    reader.read("AirFallSpeedMps", &mut state.air_fall_speed_mps);
    check(
        reader,
        "AirRiseSpeedMps",
        state.air_rise_speed_mps > 0.0 && state.air_fall_speed_mps > 0.0,
        "AirRiseSpeedMps and AirFallSpeedMps must be > 0",
    );
    let fits = |main: &AnimationClipPath, moving: &[AnimationClipPath]| {
        moving.is_empty() || (main.is_set() && moving.len() == state.moving_clips.len())
    };
    check(
        reader,
        "MovingAirClips",
        fits(&state.air_clip_path, &state.moving_air_clips),
        "needs AirClip and one entry for each of MovingClips",
    );

    reader.read("LandClip", &mut state.land_clip_path);
    reader.read("MovingLandClips", &mut state.moving_land_clips);
    read_not_negative(reader, "LandContactSec", &mut state.land_contact_sec);
    read_positive(reader, "LandBlendOutSec", &mut state.land_blend_out_sec);
    let fits = |main: &AnimationClipPath, moving: &[AnimationClipPath]| {
        moving.is_empty() || (main.is_set() && moving.len() == state.moving_clips.len())
    };
    check(
        reader,
        "MovingLandClips",
        fits(&state.land_clip_path, &state.moving_land_clips),
        "needs LandClip and one entry for each of MovingClips",
    );
}

fn read_upper_body_layer(reader: &mut JsonObjectReader, layer: &mut UpperBodyLayer) {
    reader.read_required("Clip", &mut layer.clip_path);
    reader.read("Additive", &mut layer.additive);
    reader.read("Looping", &mut layer.looping);
    read_fraction(reader, "SpineFeather", &mut layer.spine_feather_weight);
    read_fraction(reader, "ChestFeather", &mut layer.chest_feather_weight);
}

/// A flag for each of `clips` that says whether the list at `key` names it, or nothing without a list.
fn read_clip_flags(reader: &mut JsonObjectReader, key: &str, clips: &[String]) -> Vec<bool> {
    let mut named = Vec::<String>::new();
    reader.read(key, &mut named);
    check(
        reader,
        key,
        named.iter().all(|clip| clips.contains(clip)),
        "every clip must also be in clips",
    );
    if named.is_empty() {
        return Vec::new();
    }
    clips.iter().map(|clip| named.contains(clip)).collect()
}

fn read_motion_matching(reader: &mut JsonObjectReader, out: &mut MotionMatchingDescription) {
    reader.read("Clips", &mut out.clips);
    out.turn_clips = read_clip_flags(reader, "TurnClips", &out.clips);
    reader.read_object("ClipCosts", |costs| {
        out.clip_costs = vec![0.0; out.clips.len()];
        for clip in costs.keys() {
            let mut cost = 0.0;
            read_not_negative(costs, clip, &mut cost);
            match out.clips.iter().position(|known| known == clip) {
                Some(index) => out.clip_costs[index] = cost,
                None => costs.fail(clip, "must also be in clips"),
            }
        }
    });
    out.aim_clips = read_clip_flags(reader, "AimClips", &out.clips);
    check(
        reader,
        "AimClips",
        out.aim_clips.is_empty() || out.aim_clips.contains(&false),
        "clips needs one that is not an aim clip",
    );
    reader.read("ClipMovesCapsule", &mut out.clip_moves_capsule);
    read_positive(reader, "MinSteerSec", &mut out.min_steer_sec);
    read_fraction(
        reader,
        "MaxSpeedChangeRatio",
        &mut out.max_speed_change_ratio,
    );
    reader.read_array("Variants", |reader| {
        let mut variant = PlaybackVariant::default();
        read_positive(reader, "PlaybackScale", &mut variant.playback_scale);
        read_positive(reader, "TravelSpeedScale", &mut variant.travel_speed_scale);
        out.variants.push(variant);
    });
    reader.read("PredictFromIntent", &mut out.predict_from_intent);
    reader.read("SteadyGaitBlend", &mut out.steady_gait_blend);
    reader.read("GaitFromSpeed", &mut out.gait_from_speed);
    reader.read("GaitFlightAlsoRuns", &mut out.gait_flight_also_runs);
    let (weights, activities, arrival) = (&mut out.weights, &mut out.activities, &mut out.arrival);
    for (key, value) in [
        ("SearchIntervalSec", &mut out.search_interval_sec),
        ("MinCostImprovement", &mut out.min_cost_improvement),
        (
            "UpperBodyPoseJumpHalfLifeSec",
            &mut out.upper_body_pose_jump_half_life_sec,
        ),
        ("VelocityHalfLifeSec", &mut out.velocity_half_life_sec),
        ("TurnHalfLifeSec", &mut out.turn_half_life_sec),
        (
            "AccelerationLookaheadSec",
            &mut out.acceleration_lookahead_sec,
        ),
        ("RootFollowHalfLifeSec", &mut out.root_follow_half_life_sec),
        (
            "RootYawFollowHalfLifeSec",
            &mut out.root_yaw_follow_half_life_sec,
        ),
        ("MaxRootOffsetM", &mut out.max_root_offset_m),
        ("MaxRootYawOffsetDeg", &mut out.max_root_yaw_offset_deg),
        ("TorsoLeadRatio", &mut out.torso_lead_ratio),
        ("MaxTorsoLeadDeg", &mut out.max_torso_lead_deg),
        ("RootPullRatio", &mut out.root_pull_ratio),
        ("IdlePullSpeedMps", &mut out.idle_pull_speed_mps),
        ("IdleYawPullDegPerSec", &mut out.idle_yaw_pull_deg_per_sec),
        ("RunSpeedMps", &mut out.run_speed_mps),
        ("GaitMismatchCost", &mut out.gait_mismatch_cost),
        ("ActivityMismatchCost", &mut out.activity_mismatch_cost),
        ("MinRemainingSec", &mut out.min_remaining_sec),
        ("TurnClipMinDeg", &mut out.turn_clip_min_deg),
        ("SteadyGaitHoldSec", &mut out.steady_gait_hold_sec),
        ("SteadyGaitMaxTurnDeg", &mut out.steady_gait_max_turn_deg),
        (
            "SteadyGaitMaxRootOffsetM",
            &mut out.steady_gait_max_root_offset_m,
        ),
        ("FootPositionWeight", &mut weights.foot_position),
        ("FootVelocityWeight", &mut weights.foot_velocity),
        ("HipsVelocityWeight", &mut weights.hips_velocity),
        ("TrajectoryPositionWeight", &mut weights.trajectory_position),
        (
            "TrajectoryDirectionWeight",
            &mut weights.trajectory_direction,
        ),
        ("PastTrajectoryWeight", &mut weights.past_trajectory),
        ("StandingSpeedMps", &mut activities.standing_speed_mps),
        ("ActivityWindowSec", &mut activities.window_sec),
        ("StartingSpeedRatio", &mut activities.starting_speed_ratio),
        ("RestingTravelM", &mut out.resting_travel_m),
        ("FootstepMarginM", &mut out.footstep_margin_m),
        ("SteerDegPerSec", &mut out.steer_deg_per_sec),
        ("StandingSteerRatio", &mut out.standing_steer_ratio),
        ("MissGoalCost", &mut arrival.miss_cost),
        ("SteerCostPerDeg", &mut arrival.steer_cost_per_deg),
        ("LeaveArrivingClipCost", &mut arrival.leave_cost),
        ("MaxGoalTurnErrorDeg", &mut arrival.max_turn_error_deg),
        ("MinGoalSpeedRatio", &mut arrival.min_speed_ratio),
        ("MaxGoalSpeedRatio", &mut arrival.max_speed_ratio),
    ] {
        read_not_negative(reader, key, value);
    }
}

fn read_turn_around(reader: &mut JsonObjectReader, out: &mut TurnAroundDescription) {
    reader.read("Clips", &mut out.clips);
    reader.read("RunClips", &mut out.run_clips);
    reader.read("RunSpeedMps", &mut out.run_speed_mps);
    reader.read("DurationSec", &mut out.duration_sec);
    check(
        reader,
        "DurationSec",
        out.duration_sec >= 0.05,
        "must be >= 0.05",
    );
    read_not_negative(reader, "MinSpeedMps", &mut out.min_speed_mps);
    read_positive(reader, "MinAngleDeg", &mut out.min_angle_deg.0);
    read_not_negative(reader, "BlendHalfLifeSec", &mut out.blend_half_life_sec);
    read_positive(reader, "EntryWindowSec", &mut out.entry_window_sec);
    read_positive(reader, "CancelAngleDeg", &mut out.cancel_angle_deg.0);
    read_positive(reader, "ContactSpeedMps", &mut out.contact_speed_mps);
    read_positive(reader, "ContactHeightM", &mut out.contact_height_m);
    read_positive(reader, "StrideReturnSec", &mut out.stride_return_sec);
}

/// How much of each sample to show at a velocity; they add up to 1. Gradient bands: each sample loses its weight on the
/// way to every other one.
pub fn blend_space_weights(samples: &[Vec2], velocity: Vec2, weights: &mut Vec<f32>) {
    weights.clear();
    weights.extend(samples.iter().enumerate().map(|(index, &own)| {
        let from_own = velocity - own;
        let others = samples
            .iter()
            .enumerate()
            .filter(|(other, _)| *other != index);
        others.fold(1.0_f32, |weight, (_, &other)| {
            let edge = other - own;
            let length_squared = edge.dot(edge);
            if length_squared <= 1e-6 {
                weight
            } else {
                weight
                    .min(1.0 - from_own.dot(edge) / length_squared)
                    .max(0.0)
            }
        })
    }));
    let sum: f32 = weights.iter().sum();
    if sum > 1e-6 {
        let per_sum = 1.0 / sum;
        weights.iter_mut().for_each(|weight| *weight *= per_sum);
        return;
    }
    let distance = |sample: &Vec2| (velocity - *sample).length();
    let nearest =
        (0..samples.len()).min_by(|a, b| distance(&samples[*a]).total_cmp(&distance(&samples[*b])));
    weights.fill(0.0);
    if let Some(nearest) = nearest {
        weights[nearest] = 1.0;
    }
}

/// How far each joint belongs to the upper body: 0 below the spine, 1 above the chest.
pub fn upper_body_mask(
    skeleton: &Skeleton,
    avatar: Option<&Avatar>,
    spine_feather: f32,
    chest_feather: f32,
    mask: &mut Vec<f32>,
) {
    let weight_of = |bone: BoneId| match bone {
        BoneId::Spine => spine_feather.clamp(0.0, 1.0),
        BoneId::Chest => chest_feather.clamp(0.0, 1.0),
        other => f32::from(u8::from(other.is_upper_body())),
    };
    let spine_by_name = skeleton
        .find_joint("Spine")
        .or_else(|| skeleton.find_joint("spine"));
    mask.clear();
    for (index, joint) in skeleton.joints.iter().enumerate() {
        let index = index as u32;
        // A joint that is no humanoid bone itself takes the weight of the nearest one above it.
        let inherited = joint.parent.map_or(0.0, |parent| {
            if spine_by_name == Some(parent)
                && avatar.is_none_or(|avatar| avatar.bone_of_joint(parent).is_none())
            {
                1.0
            } else {
                mask[parent as usize]
            }
        });
        mask.push(
            match avatar.and_then(|avatar| avatar.bone_of_joint(index)) {
                Some(bone) => weight_of(bone),
                None if spine_by_name == Some(index) => spine_feather.clamp(0.0, 1.0),
                None => inherited,
            },
        );
    }
}

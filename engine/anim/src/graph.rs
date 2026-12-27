//! Animation graph files: which clips a character plays while it moves, in its states and with its upper body.

use std::collections::BTreeMap;

use plana_asset::humanoid::{Avatar, BoneId};
use plana_asset::skeleton::Skeleton;
use plana_core::angle::Degrees;
use plana_core::asset_path::AnimationClipPath;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::math::Vec2;
use plana_core::reader::{JsonObjectReader, read_object};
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
    /// A character asked to go slower than this leaves the landing clip of a running jump early.
    pub moving_land_min_speed_mps: f32,
    pub moving_land_leave_sec: f32,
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
        moving_land_min_speed_mps: 0.0,
        moving_land_leave_sec: 0.0,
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
        read_object(root, "", read_graph).map_err(|error| error.context(path))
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

type Reader<'a> = JsonObjectReader<'a>;

fn read_checked(
    reader: &Reader,
    key: &str,
    default: f32,
    is_right: impl Fn(f32) -> bool,
    message: &str,
) -> Result<f32> {
    let value = reader.get_or(key, default)?;
    check(reader, key, is_right(value), message)?;
    Ok(value)
}
fn check(reader: &Reader, key: &str, is_right: bool, message: &str) -> Result<()> {
    if is_right {
        Ok(())
    } else {
        Err(reader.error(key, message))
    }
}
fn not_negative(reader: &Reader, key: &str, default: f32) -> Result<f32> {
    read_checked(reader, key, default, |value| value >= 0.0, "must be >= 0")
}
fn positive(reader: &Reader, key: &str, default: f32) -> Result<f32> {
    read_checked(reader, key, default, |value| value > 0.0, "must be > 0")
}
fn fraction(reader: &Reader, key: &str, default: f32) -> Result<f32> {
    let is_right = |value| (0.0..=1.0).contains(&value);
    read_checked(reader, key, default, is_right, "must be from 0 to 1")
}

fn read_graph(reader: &Reader) -> Result<AnimationGraph> {
    let schema_version = reader.get_or("SchemaVersion", 1_i64)?;
    check(reader, "SchemaVersion", schema_version == 1, "must be 1")?;
    let default = AnimationGraph::default();
    let states = read_named(reader, "States", read_state)?;
    for (name, state) in &states {
        let next = &state.on_finish_state;
        check(
            reader,
            &format!("States.{}.OnFinish", name.text()),
            next.is_empty() || states.contains_key(next),
            "must be a state of this graph (leave it out to end the action)",
        )?;
    }
    Ok(AnimationGraph {
        blend_weight_half_life_sec: not_negative(
            reader,
            "BlendWeightHalfLifeSec",
            default.blend_weight_half_life_sec,
        )?,
        first_step_turn_deg: Degrees(not_negative(
            reader,
            "FirstStepTurnDeg",
            default.first_step_turn_deg.0,
        )?),
        locomotion_samples: reader.array("LocomotionBlendSpace2d", read_blend_sample)?,
        locomotion_notifies: reader.array("LocomotionNotifies", read_notify)?,
        states,
        upper_body_layers: read_named(reader, "UpperBodyLayers", read_upper_body_layer)?,
        motion_matching: reader
            .object("MotionMatching", read_motion_matching)?
            .unwrap_or_default(),
        turn_around: reader
            .object("TurnAround", read_turn_around)?
            .unwrap_or_default(),
    })
}

/// The objects of an object, by their names.
fn read_named<T>(
    reader: &Reader,
    key: &str,
    read: impl Fn(&Reader) -> Result<T>,
) -> Result<BTreeMap<StringId, T>> {
    let named = reader.object(key, |named| {
        let entries = named.keys().map(|name| {
            let entry = named.object(name, &read)?;
            Ok(entry.map(|entry| (StringId::new(name), entry)))
        });
        entries.filter_map(Result::transpose).collect()
    })?;
    Ok(named.unwrap_or_default())
}

fn read_blend_sample(reader: &Reader) -> Result<BlendSample> {
    Ok(BlendSample {
        clip_path: reader.required("Clip")?,
        velocity: reader.get_or("Velocity", Vec2::ZERO)?,
        playback_scale: reader.get_or("PlaybackScale", 1.0)?,
    })
}

fn read_notify(reader: &Reader) -> Result<NotifyTrigger> {
    let foot: Option<String> = reader.get("Foot")?;
    Ok(NotifyTrigger {
        event_name: reader.required("Event")?,
        normalized_phase: fraction(reader, "Phase", 0.0)?,
        min_speed_mps: not_negative(reader, "MinSpeedMps", 0.25)?,
        foot: match foot.as_deref() {
            None | Some("") => None,
            Some("left") => Some(Foot::Left),
            Some("right") => Some(Foot::Right),
            Some(_) => return Err(reader.error("Foot", "must be left or right")),
        },
    })
}

fn read_state(reader: &Reader) -> Result<StateClip> {
    const DEFAULT: StateClip = StateClip::DEFAULT;
    let state = StateClip {
        clip_path: reader.required("Clip")?,
        looping: reader.get_or("Looping", DEFAULT.looping)?,
        extract_root_motion: reader.get_or("ExtractRootMotion", DEFAULT.extract_root_motion)?,
        on_finish_state: reader.get_or_default("OnFinish")?,
        enter_half_life_sec: not_negative(reader, "EnterHalfLifeSec", DEFAULT.enter_half_life_sec)?,
        moving_clips: reader.get_or_default("MovingClips")?,
        moving_speed_mps: reader.get_or("MovingSpeedMps", DEFAULT.moving_speed_mps)?,
        fall_start_sec: not_negative(reader, "FallStartSec", DEFAULT.fall_start_sec)?,

        air_clip_path: reader.get_or_default("AirClip")?,
        moving_air_clips: reader.get_or_default("MovingAirClips")?,
        air_start_sec: not_negative(reader, "AirStartSec", DEFAULT.air_start_sec)?,
        air_blend_sec: positive(reader, "AirBlendSec", DEFAULT.air_blend_sec)?,
        air_rise_speed_mps: positive(reader, "AirRiseSpeedMps", DEFAULT.air_rise_speed_mps)?,
        air_fall_speed_mps: positive(reader, "AirFallSpeedMps", DEFAULT.air_fall_speed_mps)?,

        land_clip_path: reader.get_or_default("LandClip")?,
        moving_land_clips: reader.get_or_default("MovingLandClips")?,
        moving_land_min_speed_mps: not_negative(
            reader,
            "MovingLandMinSpeedMps",
            DEFAULT.moving_land_min_speed_mps,
        )?,
        moving_land_leave_sec: not_negative(
            reader,
            "MovingLandLeaveSec",
            DEFAULT.moving_land_leave_sec,
        )?,
        land_contact_sec: not_negative(reader, "LandContactSec", DEFAULT.land_contact_sec)?,
        land_blend_out_sec: positive(reader, "LandBlendOutSec", DEFAULT.land_blend_out_sec)?,
    };
    let fits = |main: &AnimationClipPath, moving: &[AnimationClipPath]| {
        moving.is_empty() || (main.is_set() && moving.len() == state.moving_clips.len())
    };
    check(
        reader,
        "MovingAirClips",
        fits(&state.air_clip_path, &state.moving_air_clips),
        "needs AirClip and one entry for each of MovingClips",
    )?;
    check(
        reader,
        "MovingLandClips",
        fits(&state.land_clip_path, &state.moving_land_clips),
        "needs LandClip and one entry for each of MovingClips",
    )?;
    Ok(state)
}

fn read_upper_body_layer(reader: &Reader) -> Result<UpperBodyLayer> {
    const DEFAULT: UpperBodyLayer = UpperBodyLayer::DEFAULT;
    Ok(UpperBodyLayer {
        clip_path: reader.required("Clip")?,
        additive: reader.get_or("Additive", DEFAULT.additive)?,
        looping: reader.get_or("Looping", DEFAULT.looping)?,
        spine_feather_weight: fraction(reader, "SpineFeather", DEFAULT.spine_feather_weight)?,
        chest_feather_weight: fraction(reader, "ChestFeather", DEFAULT.chest_feather_weight)?,
    })
}

/// A flag for each of `clips` that says whether the list at `key` names it, or nothing without a list.
fn read_clip_flags(reader: &Reader, key: &str, clips: &[String]) -> Result<Vec<bool>> {
    let named: Vec<String> = reader.get_or_default(key)?;
    let are_known = named.iter().all(|clip| clips.contains(clip));
    check(reader, key, are_known, "every clip must also be in Clips")?;
    if named.is_empty() {
        return Ok(Vec::new());
    }
    Ok(clips.iter().map(|clip| named.contains(clip)).collect())
}

fn read_clip_costs(costs: &Reader, clips: &[String]) -> Result<Vec<f32>> {
    for clip in costs.keys() {
        check(costs, clip, clips.contains(clip), "must also be in Clips")?;
    }
    let cost = |clip: &String| not_negative(costs, clip, 0.0);
    clips.iter().map(cost).collect()
}

fn read_motion_matching(reader: &Reader) -> Result<MotionMatchingDescription> {
    let default = MotionMatchingDescription::default();
    let number = |key, default| not_negative(reader, key, default);
    let clips: Vec<String> = reader.get_or_default("Clips")?;
    let aim_clips = read_clip_flags(reader, "AimClips", &clips)?;
    check(
        reader,
        "AimClips",
        aim_clips.is_empty() || aim_clips.contains(&false),
        "Clips needs one that is not an aim clip",
    )?;
    let (weights, activities, arrival) = (&default.weights, &default.activities, &default.arrival);
    Ok(MotionMatchingDescription {
        turn_clips: read_clip_flags(reader, "TurnClips", &clips)?,
        aim_clips,
        clip_costs: reader
            .object("ClipCosts", |costs| read_clip_costs(costs, &clips))?
            .unwrap_or_default(),
        clips,
        clip_moves_capsule: reader.get_or("ClipMovesCapsule", default.clip_moves_capsule)?,
        min_steer_sec: positive(reader, "MinSteerSec", default.min_steer_sec)?,
        max_speed_change_ratio: fraction(
            reader,
            "MaxSpeedChangeRatio",
            default.max_speed_change_ratio,
        )?,
        variants: reader.array("Variants", |reader| {
            let default = PlaybackVariant::default();
            Ok(PlaybackVariant {
                playback_scale: positive(reader, "PlaybackScale", default.playback_scale)?,
                travel_speed_scale: positive(
                    reader,
                    "TravelSpeedScale",
                    default.travel_speed_scale,
                )?,
            })
        })?,
        predict_from_intent: reader.get_or("PredictFromIntent", default.predict_from_intent)?,
        steady_gait_blend: reader.get_or("SteadyGaitBlend", default.steady_gait_blend)?,
        gait_from_speed: reader.get_or("GaitFromSpeed", default.gait_from_speed)?,
        gait_flight_also_runs: reader
            .get_or("GaitFlightAlsoRuns", default.gait_flight_also_runs)?,
        search_interval_sec: number("SearchIntervalSec", default.search_interval_sec)?,
        min_cost_improvement: number("MinCostImprovement", default.min_cost_improvement)?,
        upper_body_pose_jump_half_life_sec: number(
            "UpperBodyPoseJumpHalfLifeSec",
            default.upper_body_pose_jump_half_life_sec,
        )?,
        velocity_half_life_sec: number("VelocityHalfLifeSec", default.velocity_half_life_sec)?,
        turn_half_life_sec: number("TurnHalfLifeSec", default.turn_half_life_sec)?,
        acceleration_lookahead_sec: number(
            "AccelerationLookaheadSec",
            default.acceleration_lookahead_sec,
        )?,
        root_follow_half_life_sec: number(
            "RootFollowHalfLifeSec",
            default.root_follow_half_life_sec,
        )?,
        root_yaw_follow_half_life_sec: number(
            "RootYawFollowHalfLifeSec",
            default.root_yaw_follow_half_life_sec,
        )?,
        max_root_offset_m: number("MaxRootOffsetM", default.max_root_offset_m)?,
        max_root_yaw_offset_deg: number("MaxRootYawOffsetDeg", default.max_root_yaw_offset_deg)?,
        torso_lead_ratio: number("TorsoLeadRatio", default.torso_lead_ratio)?,
        max_torso_lead_deg: number("MaxTorsoLeadDeg", default.max_torso_lead_deg)?,
        root_pull_ratio: number("RootPullRatio", default.root_pull_ratio)?,
        idle_pull_speed_mps: number("IdlePullSpeedMps", default.idle_pull_speed_mps)?,
        idle_yaw_pull_deg_per_sec: number(
            "IdleYawPullDegPerSec",
            default.idle_yaw_pull_deg_per_sec,
        )?,
        run_speed_mps: number("RunSpeedMps", default.run_speed_mps)?,
        gait_mismatch_cost: number("GaitMismatchCost", default.gait_mismatch_cost)?,
        activity_mismatch_cost: number("ActivityMismatchCost", default.activity_mismatch_cost)?,
        min_remaining_sec: number("MinRemainingSec", default.min_remaining_sec)?,
        turn_clip_min_deg: number("TurnClipMinDeg", default.turn_clip_min_deg)?,
        steady_gait_hold_sec: number("SteadyGaitHoldSec", default.steady_gait_hold_sec)?,
        steady_gait_max_turn_deg: number("SteadyGaitMaxTurnDeg", default.steady_gait_max_turn_deg)?,
        steady_gait_max_root_offset_m: number(
            "SteadyGaitMaxRootOffsetM",
            default.steady_gait_max_root_offset_m,
        )?,
        resting_travel_m: number("RestingTravelM", default.resting_travel_m)?,
        footstep_margin_m: number("FootstepMarginM", default.footstep_margin_m)?,
        steer_deg_per_sec: number("SteerDegPerSec", default.steer_deg_per_sec)?,
        standing_steer_ratio: number("StandingSteerRatio", default.standing_steer_ratio)?,
        weights: FeatureWeights {
            foot_position: number("FootPositionWeight", weights.foot_position)?,
            foot_velocity: number("FootVelocityWeight", weights.foot_velocity)?,
            hips_velocity: number("HipsVelocityWeight", weights.hips_velocity)?,
            trajectory_position: number("TrajectoryPositionWeight", weights.trajectory_position)?,
            trajectory_direction: number(
                "TrajectoryDirectionWeight",
                weights.trajectory_direction,
            )?,
            past_trajectory: number("PastTrajectoryWeight", weights.past_trajectory)?,
        },
        activities: ActivityRules {
            standing_speed_mps: number("StandingSpeedMps", activities.standing_speed_mps)?,
            window_sec: number("ActivityWindowSec", activities.window_sec)?,
            starting_speed_ratio: number("StartingSpeedRatio", activities.starting_speed_ratio)?,
        },
        arrival: ArrivalRules {
            miss_cost: number("MissGoalCost", arrival.miss_cost)?,
            steer_cost_per_deg: number("SteerCostPerDeg", arrival.steer_cost_per_deg)?,
            leave_cost: number("LeaveArrivingClipCost", arrival.leave_cost)?,
            max_turn_error_deg: number("MaxGoalTurnErrorDeg", arrival.max_turn_error_deg)?,
            min_speed_ratio: number("MinGoalSpeedRatio", arrival.min_speed_ratio)?,
            max_speed_ratio: number("MaxGoalSpeedRatio", arrival.max_speed_ratio)?,
        },
    })
}

fn read_turn_around(reader: &Reader) -> Result<TurnAroundDescription> {
    let default = TurnAroundDescription::default();
    let positive = |key, default| positive(reader, key, default);
    Ok(TurnAroundDescription {
        clips: reader.get_or_default("Clips")?,
        run_clips: reader.get_or_default("RunClips")?,
        run_speed_mps: reader.get_or("RunSpeedMps", default.run_speed_mps)?,
        duration_sec: read_checked(
            reader,
            "DurationSec",
            default.duration_sec,
            |value| value >= 0.05,
            "must be >= 0.05",
        )?,
        min_speed_mps: not_negative(reader, "MinSpeedMps", default.min_speed_mps)?,
        min_angle_deg: Degrees(positive("MinAngleDeg", default.min_angle_deg.0)?),
        blend_half_life_sec: not_negative(reader, "BlendHalfLifeSec", default.blend_half_life_sec)?,
        entry_window_sec: positive("EntryWindowSec", default.entry_window_sec)?,
        cancel_angle_deg: Degrees(positive("CancelAngleDeg", default.cancel_angle_deg.0)?),
        contact_speed_mps: positive("ContactSpeedMps", default.contact_speed_mps)?,
        contact_height_m: positive("ContactHeightM", default.contact_height_m)?,
        stride_return_sec: positive("StrideReturnSec", default.stride_return_sec)?,
    })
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

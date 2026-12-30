//! Animation graph files: which clips a character plays while it moves, in its states and with its upper body.

use std::collections::BTreeMap;

use plana_asset::humanoid::{Avatar, BoneId};
use plana_asset::skeleton::Skeleton;
use plana_core::angle::Degrees;
use plana_core::asset_path::AnimationClipPath;
use plana_core::error::{Error, Result};
use plana_core::json::Json;
use plana_core::json_library::{JsonDocument, JsonLibrary};
use plana_core::math::Vec2;
use plana_core::reader::{JsonObjectReader, read_object};
use plana_core::reflect::{NamedEnum, Reflect};
use plana_core::string_id::StringId;

use crate::components::Posture;
use crate::motion::{ActivityRules, ArrivalRules, FeatureWeights, MotionClip, Situation};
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
    pub on_finish_state: Option<StringId>,
    pub enter_half_life_sec: f32,
    /// The one whose feet fit best takes the place of the clip for a character that moves.
    pub moving_clips: Vec<MovingStateClip>,
    pub moving_speed_mps: f32,
    pub fall_start_sec: f32,
    pub air: Option<AirPhase>,
    pub landing: Option<LandingPhase>,
}

#[derive(Clone, Debug)]
pub struct MovingStateClip {
    pub clip_path: AnimationClipPath,
    /// None plays the clip of the [`AirPhase`].
    pub air_clip_path: Option<AnimationClipPath>,
    /// None plays the clip of the [`LandingPhase`].
    pub land_clip_path: Option<AnimationClipPath>,
}

/// The clip that a state blends in while the character is in the air. It shows the rise at its start and the fall at
/// its end.
#[derive(Clone, Debug)]
pub struct AirPhase {
    pub clip_path: AnimationClipPath,
    pub start_sec: f32,
    pub blend_sec: f32,
    pub rise_speed_mps: f32,
    pub fall_speed_mps: f32,
}

/// The clip that plays over the walk once a state ended on the ground.
#[derive(Clone, Debug)]
pub struct LandingPhase {
    pub clip_path: AnimationClipPath,
    /// A character asked to go slower than this leaves the landing clip of a running jump early.
    pub moving_min_speed_mps: f32,
    pub moving_leave_sec: f32,
    pub contact_sec: f32,
    pub blend_out_sec: f32,
    pub hard_landings: Vec<HardLanding>,
}

/// A graph state that plays as a montage in place of the landing clip after a fast fall. The last that fits wins.
#[derive(Clone, Debug)]
pub struct HardLanding {
    pub state: StringId,
    pub min_fall_speed_mps: f32,
    pub min_speed_mps: f32,
}

impl LandingPhase {
    pub fn hard_landing(&self, fall_speed_mps: f32, speed_mps: f32) -> Option<StringId> {
        let fits = |hard: &&HardLanding| {
            fall_speed_mps >= hard.min_fall_speed_mps && speed_mps >= hard.min_speed_mps
        };
        self.hard_landings.iter().rfind(fits).map(|hard| hard.state)
    }
}

impl StateClip {
    pub const DEFAULT: Self = Self {
        clip_path: AnimationClipPath::new(""),
        looping: false,
        extract_root_motion: false,
        on_finish_state: None,
        enter_half_life_sec: 0.0,
        moving_clips: Vec::new(),
        moving_speed_mps: 1.0,
        fall_start_sec: 0.0,
        air: None,
        landing: None,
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

#[derive(Clone, Debug, Reflect)]
pub struct MotionMatchingDescription {
    #[field(skip)]
    pub clips: Vec<MotionClip>,
    #[field(default = 0.1, at_least = 0.0)]
    pub search_interval_sec: f32,
    #[field(default = 0.25, at_least = 0.0)]
    pub min_cost_improvement: f32,
    #[field(at_least = 0.0)]
    pub upper_body_pose_jump_half_life_sec: f32,
    #[field(default = 0.25, at_least = 0.0)]
    pub velocity_half_life_sec: f32,
    #[field(default = 0.3, at_least = 0.0)]
    pub turn_half_life_sec: f32,
    #[field(default = 0.3, at_least = 0.0)]
    pub acceleration_lookahead_sec: f32,
    pub predict_from_intent: bool,
    #[field(at_least = 0.0)]
    pub root_follow_half_life_sec: f32,
    #[field(at_least = 0.0)]
    pub root_yaw_follow_half_life_sec: f32,
    #[field(default = 0.3, at_least = 0.0)]
    pub max_root_offset_m: f32,
    #[field(default = 45.0, at_least = 0.0)]
    pub max_root_yaw_offset_deg: f32,
    #[field(at_least = 0.0)]
    pub torso_lead_ratio: f32,
    #[field(default = 45.0, at_least = 0.0)]
    pub max_torso_lead_deg: f32,
    #[field(at_least = 0.0)]
    pub root_pull_ratio: f32,
    #[field(default = 0.1, at_least = 0.0)]
    pub idle_pull_speed_mps: f32,
    #[field(default = 20.0, at_least = 0.0)]
    pub idle_yaw_pull_deg_per_sec: f32,
    #[field(default = 2.2, at_least = 0.0)]
    pub run_speed_mps: f32,
    #[field(at_least = 0.0)]
    pub gait_mismatch_cost: f32,
    pub gait_from_speed: bool,
    pub gait_flight_also_runs: bool,
    #[field(at_least = 0.0)]
    pub min_remaining_sec: f32,
    #[field(at_least = 0.0)]
    pub activity_mismatch_cost: f32,
    #[field(skip)]
    pub arrival: ArrivalRules,
    pub clip_moves_capsule: bool,
    #[field(default = 90.0, at_least = 0.0)]
    pub steer_deg_per_sec: f32,
    #[field(default = 0.6, at_least = 0.01)]
    pub min_steer_sec: f32,
    /// A character that moves while it looks at something keeps its face on it, however fast that goes round it.
    #[field(default = 0.15, at_least = 0.01)]
    pub aim_steer_sec: f32,
    #[field(default = 300.0, at_least = 0.0)]
    pub aim_steer_deg_per_sec: f32,
    #[field(default = 0.12, range(0.0, 1.0))]
    pub max_speed_change_ratio: f32,
    /// Holds the share of its own turn that a standing turn clip may add to reach the asked facing.
    #[field(default = 0.5, at_least = 0.0)]
    pub standing_steer_ratio: f32,
    pub steady_gait_blend: bool,
    #[field(default = 0.3, at_least = 0.0)]
    pub steady_gait_hold_sec: f32,
    #[field(default = 20.0, at_least = 0.0)]
    pub steady_gait_max_turn_deg: f32,
    #[field(default = 0.15, at_least = 0.0)]
    pub steady_gait_max_root_offset_m: f32,
    #[field(skip)]
    pub weights: FeatureWeights,
    #[field(skip)]
    pub activities: ActivityRules,
    #[field(default = 0.5, at_least = 0.0)]
    pub resting_travel_m: f32,
    #[field(default = 0.01, at_least = 0.0)]
    pub footstep_margin_m: f32,
}

impl MotionMatchingDescription {
    pub fn is_enabled(&self) -> bool {
        !self.clips.is_empty()
    }

    /// Without clips for it, a character that aims plays the others.
    pub fn has_aim_clips(&self) -> bool {
        self.clips
            .iter()
            .any(|clip| !clip.aim_situations.is_empty())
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
        out.set("locomotion", locomotion);
        out.set("states", sorted_names(&self.states));
        out.set("upper_body_layers", sorted_names(&self.upper_body_layers));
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
    let schema_version = reader.get_or("schema_version", 1_i64)?;
    check(reader, "schema_version", schema_version == 1, "must be 1")?;
    let default = AnimationGraph::default();
    let states = read_named(reader, "states", read_state)?;
    for (name, state) in &states {
        let next = state.on_finish_state;
        check(
            reader,
            &format!("states.{}.on_finish", name.text()),
            next.is_none_or(|next| next != *name && states.contains_key(&next)),
            "must be another state of this graph (leave it out to end the montage; Looping repeats the clip)",
        )?;
        let hard_landings = state.landing.iter().flat_map(|land| &land.hard_landings);
        check(
            reader,
            &format!("states.{}.hard_landings", name.text()),
            hard_landings
                .into_iter()
                .all(|hard| states.contains_key(&hard.state)),
            "State must be a state of this graph",
        )?;
    }
    Ok(AnimationGraph {
        blend_weight_half_life_sec: not_negative(
            reader,
            "blend_weight_half_life_sec",
            default.blend_weight_half_life_sec,
        )?,
        first_step_turn_deg: Degrees(not_negative(
            reader,
            "first_step_turn_deg",
            default.first_step_turn_deg.0,
        )?),
        locomotion_samples: reader.array("locomotion_blend_space_2d", read_blend_sample)?,
        locomotion_notifies: reader.array("locomotion_notifies", read_notify)?,
        states,
        upper_body_layers: read_named(reader, "upper_body_layers", read_upper_body_layer)?,
        motion_matching: reader
            .object("motion_matching", read_motion_matching)?
            .unwrap_or_default(),
        turn_around: reader
            .object("turn_around", Reader::fields)?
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
        clip_path: reader.required("clip")?,
        velocity: reader.get_or("velocity", Vec2::ZERO)?,
        playback_scale: reader.get_or("playback_scale", 1.0)?,
    })
}

fn read_notify(reader: &Reader) -> Result<NotifyTrigger> {
    let foot: Option<String> = reader.get("foot")?;
    Ok(NotifyTrigger {
        event_name: reader.required("event")?,
        normalized_phase: fraction(reader, "phase", 0.0)?,
        min_speed_mps: not_negative(reader, "min_speed_mps", 0.25)?,
        foot: match foot.as_deref() {
            None | Some("") => None,
            Some("left") => Some(Foot::Left),
            Some("right") => Some(Foot::Right),
            Some(_) => return Err(reader.error("foot", "must be left or right")),
        },
    })
}

fn read_state(reader: &Reader) -> Result<StateClip> {
    const DEFAULT: StateClip = StateClip::DEFAULT;
    let mut state = StateClip {
        clip_path: reader.required("clip")?,
        looping: reader.get_or("looping", DEFAULT.looping)?,
        extract_root_motion: reader.get_or("extract_root_motion", DEFAULT.extract_root_motion)?,
        on_finish_state: reader.get("on_finish")?,
        enter_half_life_sec: not_negative(
            reader,
            "enter_half_life_sec",
            DEFAULT.enter_half_life_sec,
        )?,
        moving_clips: Vec::new(),
        moving_speed_mps: reader.get_or("moving_speed_mps", DEFAULT.moving_speed_mps)?,
        fall_start_sec: not_negative(reader, "fall_start_sec", DEFAULT.fall_start_sec)?,
        air: read_air_phase(reader)?,
        landing: read_landing_phase(reader)?,
    };
    let moving: Vec<AnimationClipPath> = reader.get_or_default("moving_clips")?;
    let count = moving.len();
    let has_air = state.air.is_some();
    let mut air = read_moving_phase(reader, "moving_air_clips", "air_clip", has_air, count)?;
    let has_landing = state.landing.is_some();
    let mut land = read_moving_phase(reader, "moving_land_clips", "land_clip", has_landing, count)?;
    state.moving_clips = moving
        .into_iter()
        .map(|clip_path| MovingStateClip {
            clip_path,
            air_clip_path: air.next(),
            land_clip_path: land.next(),
        })
        .collect();
    Ok(state)
}

fn read_air_phase(reader: &Reader) -> Result<Option<AirPhase>> {
    let clip_path = reader.get("air_clip")?;
    let start_sec = not_negative(reader, "air_start_sec", 0.0)?;
    let blend_sec = positive(reader, "air_blend_sec", 0.1)?;
    let rise_speed_mps = positive(reader, "air_rise_speed_mps", 5.0)?;
    let fall_speed_mps = positive(reader, "air_fall_speed_mps", 6.0)?;
    Ok(clip_path.map(|clip_path| AirPhase {
        clip_path,
        start_sec,
        blend_sec,
        rise_speed_mps,
        fall_speed_mps,
    }))
}

fn read_landing_phase(reader: &Reader) -> Result<Option<LandingPhase>> {
    let clip_path = reader.get("land_clip")?;
    let moving_min_speed_mps = not_negative(reader, "moving_land_min_speed_mps", 0.0)?;
    let moving_leave_sec = not_negative(reader, "moving_land_leave_sec", 0.0)?;
    let contact_sec = not_negative(reader, "land_contact_sec", 0.0)?;
    let blend_out_sec = positive(reader, "land_blend_out_sec", 0.2)?;
    let hard_landings = reader.array("hard_landings", read_hard_landing)?;
    Ok(clip_path.map(|clip_path| LandingPhase {
        clip_path,
        moving_min_speed_mps,
        moving_leave_sec,
        contact_sec,
        blend_out_sec,
        hard_landings,
    }))
}

fn read_hard_landing(reader: &Reader) -> Result<HardLanding> {
    Ok(HardLanding {
        state: reader.required("state")?,
        min_fall_speed_mps: positive(reader, "min_fall_speed_mps", 8.0)?,
        min_speed_mps: not_negative(reader, "min_speed_mps", 0.0)?,
    })
}

/// The clips of a phase for each of `MovingClips`, or none.
fn read_moving_phase(
    reader: &Reader,
    key: &str,
    phase_key: &str,
    has_phase: bool,
    count: usize,
) -> Result<impl Iterator<Item = AnimationClipPath> + use<>> {
    let paths: Vec<AnimationClipPath> = reader.get_or_default(key)?;
    if !paths.is_empty() && !(has_phase && paths.len() == count) {
        let reason = format!("needs {phase_key} and one entry for each of MovingClips");
        return Err(reader.error(key, reason));
    }
    Ok(paths.into_iter())
}

fn read_upper_body_layer(reader: &Reader) -> Result<UpperBodyLayer> {
    const DEFAULT: UpperBodyLayer = UpperBodyLayer::DEFAULT;
    Ok(UpperBodyLayer {
        clip_path: reader.required("clip")?,
        additive: reader.get_or("additive", DEFAULT.additive)?,
        looping: reader.get_or("looping", DEFAULT.looping)?,
        spine_feather_weight: fraction(reader, "spine_feather", DEFAULT.spine_feather_weight)?,
        chest_feather_weight: fraction(reader, "chest_feather", DEFAULT.chest_feather_weight)?,
    })
}

/// `path: {"situations": [..], "aim_situations": [..], "cost": 0, "mirrored": true}`; one that names no situation plays
/// in all of them. The clip of the same name with `Mirror` behind it plays wherever the named one does.
fn read_motion_clips(clips: &Reader) -> Result<Vec<MotionClip>> {
    const MIRROR: &str = "Mirror";
    let read_clip = |path: &String| {
        let original = path.strip_suffix(MIRROR);
        if let Some(original) = original.filter(|original| clips.has(original)) {
            return Err(clips.error(
                path,
                format!(
                    "{original} brings its mirror along, so remove this entry; for graphs from before that, run \
                     scripts/content/migrate_scenes.py"
                ),
            ));
        }
        let read = clips.object(path, |clip| {
            let (situations, aim_situations) =
                (clip.get("situations")?, clip.get("aim_situations")?);
            let default = if situations.is_none() && aim_situations.is_none() {
                Situation::ALL
                    .iter()
                    .map(|(_, situation)| *situation)
                    .collect()
            } else {
                Vec::new()
            };
            let named = MotionClip {
                path: path.clone(),
                is_mirror: false,
                cost: not_negative(clip, "cost", 0.0)?,
                situations: situations.unwrap_or_else(|| default.clone()),
                aim_situations: aim_situations.unwrap_or(default),
            };
            let mirror = clip.get_or("mirrored", true)?.then(|| MotionClip {
                path: format!("{path}{MIRROR}"),
                is_mirror: true,
                ..named.clone()
            });
            Ok([Some(named), mirror])
        })?;
        Ok(read.into_iter().flatten().flatten())
    };
    let read: Vec<_> = clips.keys().map(read_clip).collect::<Result<_>>()?;
    let read: Vec<MotionClip> = read.into_iter().flatten().collect();
    for (key, aims) in [("situations", false), ("aim_situations", true)] {
        let is_used = !aims || read.iter().any(|clip| !clip.aim_situations.is_empty());
        for (name, situation) in Situation::ALL {
            let has_clip = read.iter().any(|clip| clip.plays_in(*situation, aims));
            if is_used && !has_clip {
                return Err(Error::invalid(format!(
                    "Clips: none has {name} in its {key}"
                )));
            }
        }
    }
    Ok(read)
}

fn read_motion_matching(reader: &Reader) -> Result<MotionMatchingDescription> {
    let is_old = |key: &&&str| {
        reader.has(key) && (**key != "clips" || reader.find(key).is_some_and(Json::is_array))
    };
    let old_keys = [
        "clips",
        "clip_costs",
        "aim_clips",
        "turn_clips",
        "turn_clip_min_deg",
    ];
    if let Some(key) = old_keys.iter().find(is_old) {
        return Err(reader.error(
            key,
            "each clip now has its Situations and Cost in Clips; run \
             scripts/content/migrate_scenes.py on the graph",
        ));
    }
    Ok(MotionMatchingDescription {
        clips: reader
            .object("clips", read_motion_clips)?
            .unwrap_or_default(),
        weights: reader.fields()?,
        activities: reader.fields()?,
        arrival: reader.fields()?,
        ..reader.fields()?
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

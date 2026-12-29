//! One character on its way through the animation of a tick.

use std::sync::Arc;

use plana_asset::skeleton::Skeleton;
use plana_core::math::{Quat, Vec3, WorldPosition, yaw_rad_of};
use plana_core::string_id::StringId;
use plana_world::entity::EntityId;

use crate::clips::{ClipRef, GraphClips, LocomotionSample, MovingClips, StateClips};
use crate::components::{
    AnimationNotifyMessage, Animator, Expression, FootPlacementRuntime, HandIk,
    LocomotionInputRuntime, LookAtIk, SpringBone,
};
use crate::graph::{
    AnimationGraph, LandingPhase, MotionMatchingDescription, StateClip, UpperBodyLayer,
};
use crate::motion::{MotionDatabase, RootFollow};
use crate::pose::JointTransform;
use crate::runtime::{
    AnimationCacheRuntime, AnimatorRuntime, BoundSkeleton, SkinnedMeshRuntime, SpringBoneRuntime,
};
use crate::spring_bone::SpringBoneTuning;

/// What a character plays that has a clip player.
#[derive(Clone, Debug)]
pub struct PlayedClip {
    pub clip: ClipRef,
    pub looping: bool,
    pub extract_root_motion: bool,
}

/// What a character plays that has a graph player. The clips are those of the graph on its skeleton.
pub struct PlayedGraph<'a> {
    pub graph: &'a AnimationGraph,
    pub clips: &'a GraphClips,

    /// An entry of the graph, or the defaults when no entry applies.
    pub state: &'a StateClip,
    pub state_clip: ClipRef,
    pub air_clip: ClipRef,
    pub moving_clips: &'a [MovingClips],
    /// None when the last state has no landing clip.
    pub landing: Option<PlayedLanding<'a>>,
}

pub struct PlayedLanding<'a> {
    pub settings: &'a LandingPhase,
    clips: &'a StateClips,
}

impl<'a> PlayedLanding<'a> {
    pub fn clip(&self, moving_clip: Option<usize>) -> &'a ClipRef {
        moving_clip
            .and_then(|index| self.clips.moving_clips.get(index)?.land_clip.as_ref())
            .unwrap_or(&self.clips.land_clip)
    }
}

static NO_STATE: StateClip = StateClip::DEFAULT;

impl<'a> PlayedGraph<'a> {
    pub fn new(graph: &'a AnimationGraph, clips: &'a GraphClips, run: &AnimatorRuntime) -> Self {
        let mut played = Self {
            graph,
            clips,
            state: &NO_STATE,
            state_clip: ClipRef::default(),
            air_clip: ClipRef::default(),
            moving_clips: &[],
            landing: None,
        };
        let find = |name: StringId| Some((graph.states.get(&name)?, clips.states.get(&name)?));
        let target = graph
            .find_target_state(run)
            .and_then(|(name, _)| find(name));
        if let Some((state, clips)) = target {
            played.state = state;
            played.state_clip = clips.clip.clone();
            played.air_clip = clips.air_clip.clone();
            played.moving_clips = &clips.moving_clips;
        }
        let landing = run
            .landing
            .map_or_else(|| run.active_state_key(), |landing| landing.state);
        played.landing = find(landing).and_then(|(state, clips)| {
            Some(PlayedLanding {
                settings: state.landing.as_ref()?,
                clips,
            })
        });
        played
    }
    pub fn samples(&self) -> &'a [LocomotionSample] {
        &self.clips.locomotion
    }
    /// None for a graph without motion matching.
    pub fn motion_settings(&self) -> Option<&'a MotionMatchingDescription> {
        Some(&self.graph.motion_matching).filter(|settings| settings.is_enabled())
    }
    pub fn motion_database(&self) -> Option<&'a MotionDatabase> {
        self.clips.motion_database.as_ref()
    }
}

pub enum Player<'a> {
    /// The character shows its bind pose.
    None,
    Clip(PlayedClip),
    Graph(PlayedGraph<'a>),
}

pub struct UpperLayer<'a> {
    pub settings: &'a UpperBodyLayer,
    pub clip: ClipRef,
}

/// Where the entity stands.
#[derive(Clone, Copy, Debug)]
pub struct EntityPlace {
    pub position: WorldPosition,
    /// `position` less the way that moving ground carried the entity. The entity's own motion is a difference of this
    /// one: its speed, its steps and where its feet stand.
    pub position_on_ground: WorldPosition,
    pub rotation: Quat,
    pub scale: Vec3,
    pub teleport_serial: u32,
}
impl EntityPlace {
    pub fn yaw_rad(&self) -> f32 {
        yaw_rad_of(self.rotation * Vec3::NEG_Z)
    }
}

impl Default for EntityPlace {
    fn default() -> Self {
        Self {
            position: WorldPosition::default(),
            position_on_ground: WorldPosition::default(),
            rotation: Quat::IDENTITY,
            scale: Vec3::splat(1.0),
            teleport_serial: 0,
        }
    }
}

pub struct SwingingBones<'a> {
    pub component: &'a SpringBone,
    pub run: &'a mut SpringBoneRuntime,
    pub tuning: &'a SpringBoneTuning,
    pub tick_sec: f32,
    pub sim_time_sec: f64,
}

/// What a tick does with the pose of a character.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Posing {
    Now,
    /// So small that nobody sees a pose held for one tick.
    NextTick,
    /// Nobody sees it.
    Hidden,
}

/// A character with an [`Animator`].
pub struct Animated<'a> {
    /// Stands still while something outside drives the time of the clip.
    pub animator: Animator,
    pub player: Player<'a>,
    /// Shown where no upper body layer plays: its feather weights.
    pub upper_layer: UpperLayer<'a>,
}

pub struct WorkItem<'a> {
    pub entity: EntityId,
    pub delta_sec: f32,
    pub posing: Posing,
    /// More than one tick where the pose of a small character waited.
    pub since_last_pose_sec: f32,
    pub held_by_tools: bool,

    pub bound: Arc<BoundSkeleton>,
    pub cache: &'a mut AnimationCacheRuntime,
    pub run: &'a mut AnimatorRuntime,
    pub mesh_run: &'a mut SkinnedMeshRuntime,

    pub animated: Option<Animated<'a>>,
    /// A graph moves the character, so its feet, lean and landing are corrected.
    pub corrects_pose: bool,
    /// Something outside set the clip and its time.
    pub external_drive: bool,
    pub foot_run: Option<&'a FootPlacementRuntime>,
    pub input: &'a LocomotionInputRuntime,
    pub look_at: Option<&'a LookAtIk>,
    pub hand_ik: Option<&'a HandIk>,
    pub expression: Option<&'a Expression>,
    pub place: EntityPlace,
    pub spring: Option<SwingingBones<'a>>,

    /// How far the shown character is from the entity, in model space.
    pub root_offset: Option<RootFollow>,

    /// Set when the clip that plays moves the entity.
    pub root_motion: Option<RootMotionSpan>,
    /// The time of the upper body clip to show.
    pub upper_body_pose_sec: Option<f32>,

    /// What the clips say this tick; the entity is filled in when they are sent.
    pub notifies: Vec<AnimationNotifyMessage>,

    pub hold_ragdoll_pose: bool,
    pub animated_pose: bool,
    pub matrices_current: bool,
    pub playback_delta_sec: f32,
    pub pose_playback_delta_sec: f32,
    pub previous_time_sec: f32,
}

impl<'a> WorkItem<'a> {
    pub fn skeleton(&self) -> &Skeleton {
        &self.bound.skeleton
    }
    pub fn graph(&self) -> Option<&PlayedGraph<'a>> {
        match &self.animated.as_ref()?.player {
            Player::Graph(graph) => Some(graph),
            _ => None,
        }
    }
    pub fn graph_mut(&mut self) -> Option<&mut PlayedGraph<'a>> {
        match &mut self.animated.as_mut()?.player {
            Player::Graph(graph) => Some(graph),
            _ => None,
        }
    }
    pub fn played_clip(&self) -> Option<&PlayedClip> {
        match &self.animated.as_ref()?.player {
            Player::Clip(clip) => Some(clip),
            _ => None,
        }
    }
    pub fn motion_settings(&self) -> Option<&'a MotionMatchingDescription> {
        self.graph()?.motion_settings()
    }

    /// The pose of the clips alone at the last evaluation.
    pub fn last_base_pose(&self) -> &[JointTransform] {
        if self.run.base_poses.is_empty() {
            &self.mesh_run.local_poses
        } else {
            &self.run.base_poses
        }
    }
}

/// The clip span one tick played, for a clip whose hips motion moves the entity.
#[derive(Clone, Debug)]
pub struct RootMotionSpan {
    pub clip: ClipRef,
    pub previous_time_sec: f32,
    pub time_sec: f32,
    pub looping: bool,
}

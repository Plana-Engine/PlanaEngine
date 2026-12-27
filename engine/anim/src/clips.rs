//! The loaded clips that characters play, each ready for the skeleton it plays on.

use std::collections::BTreeMap;
use std::sync::{Arc, Mutex, MutexGuard, PoisonError};

use plana_asset::animation::AnimationClip;
use plana_asset::asset_manager::{AssetManager, LoadedAsset};
use plana_asset::humanoid::Avatar;
use plana_asset::lease::{Lease, LoadState};
use plana_asset::skeleton::Skeleton;
use plana_core::asset_path::AnimationClipPath;
use plana_core::math::Vec2;
use plana_core::string_id::StringId;
use plana_core::uuid::Uuid;

use crate::graph::{AnimationGraph, StateClip, UpperBodyLayer};
use crate::motion::{FeatureJoints, MotionClips, MotionDatabase};
use crate::pose::JointTransform;
use crate::retarget::RetargetRig;
use crate::runtime::BoundSkeleton;
use crate::sampling::{sample_clip, write_bind_pose};
use crate::scratch::{SamplingScratch, WorkerScratch};

/// A clip on the skeleton of a character.
#[derive(Clone, Debug, Default)]
pub struct ClipRef {
    /// None while it or the skeleton it was made for is loading, and when one of them failed to load.
    pub clip: Option<Arc<AnimationClip>>,
    /// None for a clip of the character's own skeleton.
    pub retarget: Option<Arc<RetargetRig>>,
    pub load_failed: bool,
}

impl ClipRef {
    const FAILED: Self = Self {
        clip: None,
        retarget: None,
        load_failed: true,
    };

    pub fn is_retargeted(&self) -> bool {
        self.retarget.is_some()
    }
    pub fn duration_sec(&self) -> f32 {
        self.clip.as_ref().map_or(0.0, |clip| clip.duration_sec)
    }

    /// The bind pose while there is no clip.
    pub fn sample(
        &self,
        skeleton: &Skeleton,
        time_sec: f32,
        looping: bool,
        pose: &mut Vec<JointTransform>,
        scratch: &mut SamplingScratch,
    ) {
        match (&self.clip, &self.retarget) {
            (None, _) => write_bind_pose(skeleton, pose),
            (Some(clip), None) => sample_clip(skeleton, clip, time_sec, looping, pose),
            (Some(clip), Some(rig)) => rig.sample(skeleton, clip, time_sec, looping, pose, scratch),
        }
    }
}

/// An asset that a changing path names.
#[derive(Clone, Debug)]
pub struct FollowedAsset<T: LoadedAsset> {
    path: String,
    lease: Option<Lease<T>>,
}

impl<T: LoadedAsset> Default for FollowedAsset<T> {
    fn default() -> Self {
        Self {
            path: String::new(),
            lease: None,
        }
    }
}

impl<T: LoadedAsset> FollowedAsset<T> {
    pub fn path(&self) -> &str {
        &self.path
    }

    /// None until the asset is loaded.
    pub fn follow(&mut self, assets: &AssetManager, path: &str, wait: bool) -> Option<&Arc<T>> {
        let is_current =
            |lease: &Lease<T>| self.path == path && lease.state() != LoadState::Unloaded;
        if !self.lease.as_ref().is_some_and(is_current) {
            path.clone_into(&mut self.path);
            self.lease = Some(assets.load(path));
        }
        let lease = self.lease.as_ref()?;
        if wait {
            lease.wait();
        }
        lease.get()
    }

    pub fn loaded(&self) -> Option<&Arc<T>> {
        self.lease.as_ref()?.get()
    }

    pub fn has_failed(&self) -> bool {
        self.lease
            .as_ref()
            .is_some_and(|lease| lease.state() == LoadState::Failed)
    }
}

/// The skeletons and avatars that a retarget rig joins.
#[derive(Clone, Debug)]
struct RigKey {
    source_skeleton: Uuid,
    target_skeleton: Uuid,
    source_avatar: Arc<Avatar>,
    target_avatar: Arc<Avatar>,
}

impl PartialEq for RigKey {
    fn eq(&self, other: &Self) -> bool {
        self.source_skeleton == other.source_skeleton
            && self.target_skeleton == other.target_skeleton
            && Arc::ptr_eq(&self.source_avatar, &other.source_avatar)
            && Arc::ptr_eq(&self.target_avatar, &other.target_avatar)
    }
}

/// Every retarget rig, made once.
#[derive(Default)]
pub struct RetargetRigs(Mutex<Vec<(RigKey, Arc<RetargetRig>)>>);

impl RetargetRigs {
    fn made(&self) -> MutexGuard<'_, Vec<(RigKey, Arc<RetargetRig>)>> {
        self.0.lock().unwrap_or_else(PoisonError::into_inner)
    }
    pub fn count(&self) -> usize {
        self.made().len()
    }
    pub fn clear(&self) {
        self.made().clear();
    }

    fn find_or_make(
        &self,
        key: &RigKey,
        source: &Arc<Skeleton>,
        target: &Skeleton,
    ) -> Arc<RetargetRig> {
        let mut made = self.made();
        if let Some((_, rig)) = made.iter().find(|(known, _)| known == key) {
            return rig.clone();
        }
        let rig = Arc::new(RetargetRig::new(
            source.clone(),
            &key.source_avatar,
            target,
            &key.target_avatar,
        ));
        made.push((key.clone(), rig.clone()));
        rig
    }
}

/// A clip that is kept loaded, with what it needs to play on another skeleton.
#[derive(Clone, Debug, Default)]
pub struct ClipSlot {
    clip: FollowedAsset<AnimationClip>,
    source_avatar: Option<Arc<Avatar>>,
    source_avatar_path: String,
    source_skeleton: FollowedAsset<Skeleton>,
    rig: Option<(RigKey, Arc<RetargetRig>)>,
    has_reported_failure: bool,
}

impl ClipSlot {
    pub fn rig(&self) -> Option<&Arc<RetargetRig>> {
        self.rig.as_ref().map(|(_, rig)| rig)
    }

    pub fn resolve(
        &mut self,
        path: &str,
        target: &BoundSkeleton,
        assets: &AssetManager,
        rigs: &RetargetRigs,
        wait: bool,
    ) -> ClipRef {
        if self.clip.path() != path {
            *self = Self::default();
        }
        if path.is_empty() {
            return ClipRef::default();
        }
        let Some(clip) = self.clip.follow(assets, path, wait).cloned() else {
            return ClipRef {
                load_failed: self.clip.has_failed(),
                ..ClipRef::default()
            };
        };
        let avatar_path = clip.source_avatar_path.clone();
        let plays_as_it_is = ClipRef {
            clip: Some(clip),
            ..ClipRef::default()
        };
        let Some(avatar_path) = avatar_path else {
            return plays_as_it_is;
        };
        let source_skeleton_path = self
            .follow_source_avatar(assets, &avatar_path)
            .map(|avatar| avatar.skeleton_path.clone());
        if source_skeleton_path.as_ref() == Some(&target.skeleton.logical_path) {
            return plays_as_it_is;
        }
        let source_skeleton_path = source_skeleton_path.filter(|path| !path.is_empty());
        let (Some(source_path), Some(target_avatar)) = (source_skeleton_path, &target.avatar)
        else {
            // Its joint numbers mean other joints here, so it cannot play as it is.
            if !std::mem::replace(&mut self.has_reported_failure, true) {
                log::error!(
                    "Clip '{path}' does not play on skeleton '{}': it was made for avatar \
                     '{avatar_path}', and {}",
                    target.skeleton.logical_path,
                    if target.avatar.is_none() {
                        "this skeleton has no avatar"
                    } else {
                        "that avatar names no skeleton that loads"
                    }
                );
            }
            return ClipRef::FAILED;
        };
        let source = self.source_skeleton.follow(assets, &source_path, wait);
        let Some(source) = source.cloned() else {
            return ClipRef {
                load_failed: self.source_skeleton.has_failed(),
                ..ClipRef::default()
            };
        };
        if source.content_hash.is_valid() && source.content_hash == target.skeleton.content_hash {
            return plays_as_it_is;
        }
        // The avatar finds its joints once its skeleton is loaded.
        let Some(source_avatar) = self.follow_source_avatar(assets, &avatar_path).cloned() else {
            return ClipRef::FAILED;
        };
        let key = RigKey {
            source_skeleton: source.content_hash,
            target_skeleton: target.skeleton.content_hash,
            source_avatar,
            target_avatar: target_avatar.clone(),
        };
        let rig = match self.rig.take() {
            Some((known, rig)) if known == key => rig,
            _ => rigs.find_or_make(&key, &source, &target.skeleton),
        };
        self.rig = Some((key, rig.clone()));
        ClipRef {
            retarget: Some(rig),
            ..plays_as_it_is
        }
    }

    fn follow_source_avatar(&mut self, assets: &AssetManager, path: &str) -> Option<&Arc<Avatar>> {
        let is_current = |avatar: &Arc<Avatar>| {
            self.source_avatar_path == path && !avatar.has_unresolved_joint()
        };
        if !self.source_avatar.as_ref().is_some_and(is_current) {
            path.clone_into(&mut self.source_avatar_path);
            self.source_avatar = assets.find_or_load_avatar(path);
        }
        self.source_avatar.as_ref()
    }
}

/// A clip of the blend space, for one velocity.
#[derive(Clone, Debug)]
pub struct LocomotionSample {
    pub clip: ClipRef,
    pub velocity: Vec2,
    pub playback_scale: f32,
}

impl LocomotionSample {
    pub fn is_standing(&self) -> bool {
        self.velocity.length() <= 0.1
    }
}

#[derive(Clone, Debug, Default)]
pub struct StateClips {
    pub clip: ClipRef,
    pub air_clip: ClipRef,
    pub land_clip: ClipRef,
    pub moving_clips: Vec<ClipRef>,
    pub moving_air_clips: Vec<ClipRef>,
    pub moving_land_clips: Vec<ClipRef>,
}

/// The clips of one graph on one skeleton. All entities that play the graph on that skeleton share them.
#[derive(Default)]
pub struct GraphClips {
    slots: BTreeMap<String, ClipSlot>,
    pub locomotion: Vec<LocomotionSample>,
    pub states: BTreeMap<StringId, StateClips>,
    pub upper_body: BTreeMap<StringId, ClipRef>,
    /// Empty until all are loaded.
    pub turn_around: Vec<ClipRef>,
    pub motion: Vec<ClipRef>,
    /// None until all motion clips are loaded.
    pub motion_database: Option<MotionDatabase>,
}

impl GraphClips {
    pub fn slots(&self) -> impl Iterator<Item = (&str, &ClipSlot)> {
        self.slots.iter().map(|(path, slot)| (path.as_str(), slot))
    }

    /// Follows the clips of every state, not only those in use, so that they are loaded before the state is first
    /// entered.
    pub fn follow(
        &mut self,
        graph: &AnimationGraph,
        target: &BoundSkeleton,
        assets: &AssetManager,
        rigs: &RetargetRigs,
        wait: bool,
    ) {
        let slots = &mut self.slots;
        let mut resolve = |path: &str| {
            if path.is_empty() {
                return ClipRef::default();
            }
            let slot = slots.entry(path.to_owned()).or_default();
            slot.resolve(path, target, assets, rigs, wait)
        };
        let mut resolve_all = |paths: &[AnimationClipPath]| -> Vec<ClipRef> {
            paths.iter().map(|path| resolve(path.as_str())).collect()
        };
        self.states.clear();
        for (&name, state) in &graph.states {
            let StateClip {
                clip_path,
                air_clip_path,
                land_clip_path,
                ..
            } = state;
            let mut resolve_one = |path: &AnimationClipPath| {
                resolve_all(std::slice::from_ref(path))
                    .pop()
                    .unwrap_or_default()
            };
            let (clip, air_clip, land_clip) = (
                resolve_one(clip_path),
                resolve_one(air_clip_path),
                resolve_one(land_clip_path),
            );
            let clips = StateClips {
                clip,
                air_clip,
                land_clip,
                moving_clips: resolve_all(&state.moving_clips),
                moving_air_clips: resolve_all(&state.moving_air_clips),
                moving_land_clips: resolve_all(&state.moving_land_clips),
            };
            self.states.insert(name, clips);
        }
        self.locomotion.clear();
        self.locomotion.extend(
            graph
                .locomotion_samples
                .iter()
                .map(|sample| LocomotionSample {
                    clip: resolve(sample.clip_path.as_str()),
                    velocity: sample.velocity,
                    playback_scale: sample.playback_scale,
                }),
        );
        self.upper_body.clear();
        for (&name, UpperBodyLayer { clip_path, .. }) in &graph.upper_body_layers {
            self.upper_body.insert(name, resolve(clip_path.as_str()));
        }
        let turns = graph
            .turn_around
            .clips
            .iter()
            .chain(&graph.turn_around.run_clips);
        self.turn_around = turns.map(|path| resolve(path)).collect();
        if self.turn_around.iter().any(|clip| clip.clip.is_none()) {
            self.turn_around.clear();
        }
        let motions = &graph.motion_matching.clips;
        self.motion = motions.iter().map(|path| resolve(path)).collect();
        if self.motion_database.is_none() {
            self.motion_database = self.build_motion_database(graph, target);
        }
    }

    fn build_motion_database(
        &self,
        graph: &AnimationGraph,
        target: &BoundSkeleton,
    ) -> Option<MotionDatabase> {
        let settings = &graph.motion_matching;
        let is_loaded = self.motion.iter().all(|clip| clip.clip.is_some());
        if !settings.is_enabled() || !is_loaded {
            return None;
        }
        let [left, right] = &target.joints.legs;
        let [left_arm, right_arm] = &target.joints.arms;
        let joints = FeatureJoints {
            hips: target.joints.hips?,
            left_foot: left.foot?,
            right_foot: right.foot?,
            upper_arms: left_arm
                .upper_arm
                .zip(right_arm.upper_arm)
                .map(|(left, right)| [left, right]),
        };
        let durations_sec: Vec<f32> = self.motion.iter().map(ClipRef::duration_sec).collect();
        let sampler = |clip: usize,
                       time_sec: f32,
                       pose: &mut Vec<JointTransform>,
                       scratch: &mut WorkerScratch| {
            let clip = &self.motion[clip];
            clip.sample(
                &target.skeleton,
                time_sec,
                false,
                pose,
                &mut scratch.sampling,
            );
        };
        let database = MotionDatabase::build(
            &target.skeleton,
            &joints,
            &MotionClips {
                durations_sec: &durations_sec,
                variants: &settings.variants,
                aims: &settings.aim_clips,
            },
            &sampler,
            &settings.weights,
            &settings.activities,
        );
        log::info!(
            "Motion matching database for skeleton '{}': {} frames from {} clips x {} variants",
            target.skeleton.logical_path,
            database.frames.len(),
            settings.clips.len(),
            settings.variants.len().max(1)
        );
        Some(database)
    }
}

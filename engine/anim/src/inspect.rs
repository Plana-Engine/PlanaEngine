//! What tools see of the animation.

use plana_asset::humanoid::{Avatar, BoneId};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Mat4, Vec2, Vec3};
use plana_core::reflect::NamedEnum;
use plana_core::string_id::StringId;
use plana_world::entity::EntityId;
use plana_world::world::World;

use crate::clips::GraphClips;
use crate::components::{Animator, FootPlacementRuntime, HandIk, LookAtIk, SpringBone};
use crate::engine::AnimationEngine;
use crate::graph::{AnimationGraph, MotionMatchingDescription};
use crate::locomotion_adjustment::FootPhase;
use crate::motion::{
    CostBreakdown, LastSearch, MotionDatabase, SearchResult, Situation, SituationState, Trajectory,
};
use crate::motion_matching_pose::wanted_gait;
use crate::runtime::{
    AnimationCacheRuntime, AnimationWorldState, AnimatorRuntime, SpringBoneRuntime,
};
use crate::shown_pose::ShownPoses;
use crate::spring_bone::SpringBoneTuning;

fn array<T: Into<Json>>(values: impl IntoIterator<Item = T>) -> Json {
    let mut array = Json::array();
    for value in values {
        array.push(value);
    }
    array
}
fn vec2(value: Vec2) -> Json {
    array(value.to_array())
}
fn vec3(value: Vec3) -> Json {
    array(value.to_array())
}

impl AnimationEngine {
    pub fn inspect(&self, world: &World) -> Json {
        let default = AnimationWorldState::default();
        let state = world.resource().unwrap_or(&default);
        let step = &self.last_step;
        let is_enabled = world
            .resource::<SpringBoneTuning>()
            .is_some_and(|tuning| tuning.enabled);
        json_object! {
            "StepsExecuted": state.steps_executed,
            "TrackedEntities": world.query::<&AnimationCacheRuntime>().iter().count(),
            "CachedRetargetPairs": self.shared.rigs.count(),
            "LastEvaluatedEntities": step.evaluated_entities,
            "LastThrottledEntities": step.throttled_entities,
            "LastEvaluatedJoints": step.evaluated_joints,
            "LastStepMs": step.duration_ms,
            "AnimationGraphs": self.graphs.inspect(),
            "SpringBones": json_object! {
                "Enabled": is_enabled,
                "TuningRevision": world.tuning_revision::<SpringBoneTuning>(),
                "LastSimulatedEntities": step.spring_entities,
                "LastSimulatedJoints": step.spring_joints,
                "LastJointsOverBudget": step.spring_joints_over_budget,
                "SimTimeSec": state.sim_time_sec,
            },
        }
    }

    pub fn inspect_entity(&self, world: &World, entity: EntityId) -> Json {
        let Some(uuid) = world.entities().uuid(entity) else {
            return json_object! {
                "Alive": false,
            };
        };
        let own_cache = world.get::<AnimationCacheRuntime>(entity);
        let mut out = json_object! {
            "Uuid": uuid.to_string(),
            "Name": world.name_of(entity),
            "HasRuntimeState": own_cache.is_some(),
        };
        if let Some(leader) = own_cache.and_then(|cache| cache.leader.as_ref()) {
            out.set("LeaderUuid", leader.id.to_string());
            let name = world
                .entities()
                .resolve(leader)
                .map_or("", |leader| world.name_of(leader));
            out.set("LeaderName", name);
        }
        let owner = ShownPoses::of(world).owner(entity);
        let run = world.get::<AnimatorRuntime>(owner);
        if let (Some(cache), Some(run)) = (world.get::<AnimationCacheRuntime>(owner), run) {
            self.inspect_character(world, entity, owner, cache, run, &mut out);
        }
        if let (true, Some(run)) = (world.has::<Animator>(entity), run) {
            let layer = json_object! {
                "Action": run.target_upper_body_action.map_or("", StringId::text),
                "Weight": run.target_upper_body_weight,
                "OneShot": run.upper_body_action_name.is_some(),
                "TimeSec": run.upper_body_time_sec,
            };
            out.set("UpperBodyLayer", layer);
        }
        let foot = world.get::<FootPlacementRuntime>(entity);
        let active_foot = foot.filter(|foot| foot.active);
        let look_at = world.get::<LookAtIk>(entity);
        let hand_ik = world.get::<HandIk>(entity);
        let ik = json_object! {
            "FootPlacementActive": active_foot.is_some(),
            "FootIkWeight": active_foot.map_or(0.0, |foot| foot.weight),
            "PelvisHeightOffsetM": foot.map_or(0.0, |foot| foot.pelvis_height_offset_m),
            "LookAtWeight": look_at.map_or(0.0, |look_at| look_at.weight),
            "HandIkWeight": hand_ik.map_or(0.0, |hand_ik| hand_ik.weight),
        };
        out.set("IkState", ik);
        out
    }

    fn inspect_character(
        &self,
        world: &World,
        entity: EntityId,
        owner: EntityId,
        cache: &AnimationCacheRuntime,
        run: &AnimatorRuntime,
        out: &mut Json,
    ) {
        let poses = ShownPoses::of(world);
        let bound = cache.bound.as_ref();
        out.set("ActiveState", run.active_state.name());
        out.set(
            "ActiveCustomState",
            run.active_custom_state_name.map_or("", StringId::text),
        );
        out.set("ActiveClip", cache.last_active_clip_path.as_str());
        out.set("LandingClip", cache.last_landing_clip_path.as_str());
        out.set("RagdollDriven", run.ragdoll_driven);
        out.set("StateLocalTimeSec", run.state_local_time_sec);
        out.set("SkeletonPath", cache.skeleton.path());
        out.set("AvatarPath", bound.map_or("", |bound| &bound.avatar_path));
        out.set("EvaluatedJointCount", poses.skinning_matrices(owner).len());
        out.set("InertializationActive", run.inertialization.active);
        out.set("Locomotion", locomotion_to_json(run));
        out.set("PoseOutput", pose_output_to_json(run));

        let graph_use = cache.graph_use.as_ref();
        let clips = graph_use.and_then(|graph_use| self.shared.clips_of(graph_use));
        let database = clips.and_then(|clips| clips.motion_database.as_ref());
        let graph = graph_use.map(|graph_use| &*graph_use.graph);
        let settings = graph.map(|graph| &graph.motion_matching);
        out.set(
            "MotionMatching",
            motion_matching_to_json(run, settings.zip(database)),
        );
        let rig = json_object! {
            "IkChainsSolved": cache.mmd_stats.ik_chains_solved,
            "IkChainsDisabled": cache.mmd_stats.ik_chains_disabled,
            "AppendsApplied": cache.mmd_stats.appends_applied,
            "MaxIkErrorM": cache.mmd_stats.max_ik_error_m,
        };
        out.set("MmdRig", rig);
        out.set(
            "BlendSpace2d",
            blend_space_to_json(graph, &cache.last_blend_weights),
        );
        if let Some(avatar) = bound.and_then(|bound| bound.avatar.as_deref()) {
            out.set(
                "Avatar",
                avatar_to_json(avatar, poses.model_matrices(entity)),
            );
        }
        out.set("RetargetBindings", retarget_bindings_to_json(clips));
        let morphs = poses.morph_weights(owner).iter().map(|morph| {
            json_object! {
                "Mesh": morph.mesh_path.as_str(),
                "Name": morph.name.as_str(),
                "Index": morph.index.map_or(-1, i64::from),
                "Weight": morph.weight,
            }
        });
        out.set("ActiveMorphs", array(morphs));
        out.set(
            "SpringBones",
            spring_bones_to_json(world, entity, owner, cache),
        );
    }
}

fn locomotion_to_json(run: &AnimatorRuntime) -> Json {
    let locomotion = &run.locomotion;
    let [left, right] = &locomotion.feet;
    json_object! {
        "LeftFootLocked": left.phase == FootPhase::Locked,
        "RightFootLocked": right.phase == FootPhase::Locked,
        "LeanRad": vec2(locomotion.lean_rad),
        "StrideRatio": locomotion.stride_ratio,
        "VelocityMps": vec3(locomotion.last_velocity_mps.unwrap_or_default()),
    }
}

fn pose_output_to_json(run: &AnimatorRuntime) -> Json {
    let output = &run.pose_output;
    json_object! {
        "ClipSpeedMps": output.clip_speed_mps,
        "ClipDirection": vec2(output.clip_direction),
        "UsesClipContacts": output.uses_clip_contacts,
        "ClipContacts": array(output.clip_contacts),
        "PoseJumpCount": output.pose_jump_count,
        "RecordedStrideScale": output.recorded_stride_scale,
    }
}

fn trajectory_to_json(trajectory: &Trajectory) -> Json {
    let points = |values: &[Vec2]| array(values.iter().map(|&value| vec2(value)));
    let mut out = json_object! {
        "PositionsM": points(&trajectory.future.positions_m),
        "Directions": points(&trajectory.future.directions),
    };
    if let Some(past) = &trajectory.past {
        out.set("PastPositionsM", points(&past.positions_m));
        out.set("PastDirections", points(&past.directions));
    }
    out
}

fn cost_to_json(cost: Option<&CostBreakdown>) -> Json {
    let Some(cost) = cost.filter(|cost| cost.total().is_finite()) else {
        return Json::Null;
    };
    json_object! {
        "Total": cost.total(),
        "FootPosition": cost.foot_position,
        "FootVelocity": cost.foot_velocity,
        "HipsVelocity": cost.hips_velocity,
        "TrajectoryPosition": cost.trajectory_position,
        "TrajectoryDirection": cost.trajectory_direction,
        "PastTrajectoryPosition": cost.past_trajectory_position,
        "PastTrajectoryDirection": cost.past_trajectory_direction,
        "GaitMismatch": cost.gait_mismatch,
        "ClipChoice": cost.clip_choice,
    }
}

fn situation_to_json(state: &SituationState) -> Json {
    json_object! {
        "Name": state.situation.name(),
        "SpeedMps": state.speed_mps,
        "AskedSpeedMps": state.asked_speed_mps,
        "TurnDeg": state.turn_rad.to_degrees(),
    }
}

/// The clips that came closest, and those that would have, were they made for the situation.
fn candidates_to_json(
    search: &LastSearch,
    settings: &MotionMatchingDescription,
    database: &MotionDatabase,
) -> [Json; 2] {
    const SHOWN: usize = 5;
    let situation = search.situation.situation;
    let gait = wanted_gait(settings, &search.trajectory, &search.goal, situation);
    let found = database.best_of_each_clip(&search.query, search.exclusion, &gait);
    let to_json = |result: &SearchResult| {
        let frame = &database.frames[result.frame];
        let clip = &settings.clips[frame.clip];
        let names = |situations: &[Situation]| array(situations.iter().map(|one| one.name()));
        let cost = database.cost_breakdown(&search.query, result.frame, &gait);
        json_object! {
            "Clip": clip.path.as_str(),
            "TimeSec": frame.time_sec,
            "Situations": names(&clip.situations),
            "AimSituations": names(&clip.aim_situations),
            "Cost": cost_to_json(cost.as_ref()),
        }
    };
    let (played, left_out): (Vec<_>, Vec<_>) =
        (found.iter()).partition(|result| gait.plays(database.frames[result.frame].clip));
    [played, left_out].map(|results| array(results.into_iter().take(SHOWN).map(to_json)))
}

fn motion_matching_to_json(
    run: &AnimatorRuntime,
    matching: Option<(&MotionMatchingDescription, &MotionDatabase)>,
) -> Json {
    let motion = &run.motion_matching;
    let mut last_search = json_object! {
        "Current": cost_to_json(motion.current_breakdown.as_ref()),
        "Best": cost_to_json(motion.best_breakdown.as_ref()),
    };
    if let Some(search) = &motion.last_search {
        last_search.set("Situation", situation_to_json(&search.situation));
        last_search.set("Trajectory", trajectory_to_json(&search.trajectory));
        if let Some((settings, database)) = matching {
            let [candidates, left_out] = candidates_to_json(search, settings, database);
            last_search.set("Candidates", candidates);
            last_search.set("NotForTheSituation", left_out);
        }
    }
    json_object! {
        "DatabaseFrames": matching.map_or(0, |(_, database)| database.frames.len()),
        "Active": motion.playing.is_some(),
        "ClipIndex": motion.playing.map_or(-1, |at| at.clip as i64),
        "ClipTimeSec": motion.playing.map_or(0.0, |at| at.time_sec),
        "LastCost": motion.last_cost,
        "JumpCount": motion.jump_count,
        "PlaysBlendSpace": motion.plays_blend_space,
        "SteadyGaitSec": motion.steady_gait_sec,
        "SourceSwitchCount": motion.source_switch_count,
        "YawRateRadPerSec": run.trajectory.yaw_rate_rad_per_sec,
        "Trajectory": trajectory_to_json(&run.trajectory.path),
        "SinceSearchSec": motion.since_search_sec,
        "Situation": situation_to_json(&motion.situation),
        "LastSearch": last_search,
    }
}

fn blend_space_to_json(graph: Option<&AnimationGraph>, weights: &[f32]) -> Json {
    let samples = graph.map_or(&[][..], |graph| &graph.locomotion_samples);
    array(samples.iter().zip(weights).map(|(sample, &weight)| {
        json_object! {
            "Clip": sample.clip_path.as_str(),
            "Weight": weight,
        }
    }))
}

fn avatar_to_json(avatar: &Avatar, model_matrices: &[Mat4]) -> Json {
    let mut bones = Json::object();
    for &(_, bone) in BoneId::ALL {
        let mapping = avatar.bone(bone);
        let Some(joint) = mapping.joint_index else {
            continue;
        };
        let mut mapped = json_object! {
            "JointIndex": joint,
            "JointName": mapping.joint_name.as_str(),
        };
        if let Some(model) = model_matrices.get(joint as usize) {
            mapped.set("ModelPositionM", vec3(model.w_axis.truncate()));
        }
        bones.set(bone.vrm_name(), mapped);
    }
    json_object! {
        "MappedBoneCount": avatar.mapped_bone_count(),
        "ReferenceHipsHeightM": avatar.reference_hips_height_m,
        "TotalHeightM": avatar.total_height_m,
        "Bones": bones,
    }
}

fn retarget_bindings_to_json(clips: Option<&GraphClips>) -> Json {
    let slots = clips.into_iter().flat_map(GraphClips::slots);
    array(slots.filter_map(|(path, slot)| {
        let rig = slot.rig()?;
        Some(json_object! {
            "Clip": path,
            "SourceSkeleton": rig.source.logical_path.as_str(),
            "LegLengthScale": rig.leg_length_scale,
        })
    }))
}

fn spring_bones_to_json(
    world: &World,
    entity: EntityId,
    owner: EntityId,
    cache: &AnimationCacheRuntime,
) -> Json {
    let component = world.get::<SpringBone>(entity);
    let avatar = cache.bound.as_ref().and_then(|bound| bound.avatar.as_ref());
    let springs = avatar.map_or(&[][..], |avatar| &avatar.spring_bones.springs);
    let joint_count: usize = springs.iter().map(|spring| spring.joints.len()).sum();
    let is_enabled = component.is_some_and(|spring| spring.enabled)
        && world
            .resource::<SpringBoneTuning>()
            .is_some_and(|tuning| tuning.enabled)
        && !springs.is_empty();
    let rig = cache.spring_rig.as_ref().map(|bound| &bound.rig);
    let default = SpringBoneRuntime::default();
    let simulation = &world.get(owner).unwrap_or(&default).simulation;
    json_object! {
        "HasComponent": component.is_some(),
        "Enabled": is_enabled,
        "AvatarSpringCount": springs.len(),
        "AvatarJointCount": joint_count,
        "ChainCount": rig.map_or(0, |rig| rig.chain_count),
        "JointCount": rig.map_or(0, |rig| rig.sim_joints.len()),
        "ColliderCount": rig.map_or(0, |rig| rig.colliders.len()),
        "Simulating": simulation.initialized,
        "LastSubsteps": simulation.last_substeps,
        "ResetCount": simulation.reset_count,
        "LastPenetrations": simulation.last_penetrations,
        "LastAngleClamps": simulation.last_angle_clamps,
        "LastMaxAngularSpeedRadPerS": simulation.last_max_angular_speed_rad_per_sec,
        "TuningRevision": world.tuning_revision::<SpringBoneTuning>(),
    }
}

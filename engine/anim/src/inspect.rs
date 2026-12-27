//! What tools see of the animation.

use plana_asset::humanoid::{Avatar, BoneId};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Mat4, Vec2, Vec3};
use plana_core::reflect::NamedEnum;
use plana_world::entity::EntityId;
use plana_world::world::World;

use crate::clips::GraphClips;
use crate::components::{Animator, FootPlacementRuntime, HandIk, LookAtIk, SpringBone};
use crate::engine::AnimationEngine;
use crate::graph::AnimationGraph;
use crate::locomotion_adjustment::FootPhase;
use crate::motion::{CostBreakdown, MotionDatabase, Trajectory};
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
            "Subsystem": "plana::anim::AnimationEngine",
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
                "Subsystem": "plana::anim::AnimationEngine",
                "Alive": false,
            };
        };
        let own_cache = world.get::<AnimationCacheRuntime>(entity);
        let mut out = json_object! {
            "Subsystem": "plana::anim::AnimationEngine",
            "Uuid": uuid.to_string(),
            "Name": world.name_of(entity),
            "HasRuntimeState": own_cache.is_some(),
        };
        if let Some(leader) = own_cache
            .map(|cache| &cache.leader)
            .filter(|leader| leader.is_set())
        {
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
                "Action": run.target_upper_body_action.text(),
                "Weight": run.target_upper_body_weight,
                "OneShot": !run.upper_body_action_name.is_empty(),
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
        out.set("ActiveCustomState", run.active_custom_state_name.text());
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
        out.set("MotionMatching", motion_matching_to_json(run, database));
        let rig = json_object! {
            "IkChainsSolved": cache.mmd_stats.ik_chains_solved,
            "IkChainsDisabled": cache.mmd_stats.ik_chains_disabled,
            "AppendsApplied": cache.mmd_stats.appends_applied,
            "MaxIkErrorM": cache.mmd_stats.max_ik_error_m,
        };
        out.set("MmdRig", rig);
        let graph = graph_use.map(|graph_use| &*graph_use.graph);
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
        "PlaysRecordedGait": output.plays_recorded_gait,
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

fn motion_matching_to_json(run: &AnimatorRuntime, database: Option<&MotionDatabase>) -> Json {
    let motion = &run.motion_matching;
    json_object! {
        "DatabaseFrames": database.map_or(0, |database| database.frames.len()),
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
        "LastQuery": trajectory_to_json(&motion.last_query),
        "LastSearch": json_object! {
            "Current": cost_to_json(motion.current_breakdown.as_ref()),
            "Best": cost_to_json(motion.best_breakdown.as_ref()),
        },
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
            mapped.set("ModelPositionM", vec3(model.0[3].xyz()));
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

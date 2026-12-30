//! What tools see of the animation.

use plana_asset::humanoid::{Avatar, BoneId};
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Mat4, Vec2, Vec3};
use plana_core::names::describe_unknown_name;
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
    ClipGait, ClipMove, CostBreakdown, LastSearch, MotionClip, MotionDatabase, SearchResult,
    Situation, SituationState, Trajectory,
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
            "steps_executed": state.steps_executed,
            "tracked_entities": world.query::<&AnimationCacheRuntime>().iter().count(),
            "cached_retarget_pairs": self.shared.rigs.count(),
            "last_evaluated_entities": step.evaluated_entities,
            "last_throttled_entities": step.throttled_entities,
            "last_evaluated_joints": step.evaluated_joints,
            "last_step_ms": step.duration_ms,
            "animation_graphs": self.graphs.inspect(),
            "spring_bones": json_object! {
                "enabled": is_enabled,
                "tuning_revision": world.tuning_revision::<SpringBoneTuning>(),
                "last_simulated_entities": step.spring_entities,
                "last_simulated_joints": step.spring_joints,
                "last_joints_over_budget": step.spring_joints_over_budget,
                "sim_time_sec": state.sim_time_sec,
            },
        }
    }

    pub fn inspect_entity(&self, world: &World, entity: EntityId) -> Json {
        let Some(uuid) = world.entities().uuid(entity) else {
            return json_object! {
                "alive": false,
            };
        };
        let own_cache = world.get::<AnimationCacheRuntime>(entity);
        let mut out = json_object! {
            "uuid": uuid.to_string(),
            "name": world.name_of(entity),
            "has_runtime_state": own_cache.is_some(),
        };
        if let Some(leader) = own_cache.and_then(|cache| cache.leader.as_ref()) {
            out.set("leader_uuid", leader.id.to_string());
            let name = world
                .entities()
                .resolve(leader)
                .map_or("", |leader| world.name_of(leader));
            out.set("leader_name", name);
        }
        let owner = ShownPoses::of(world).owner(entity);
        let run = world.get::<AnimatorRuntime>(owner);
        if let (Some(cache), Some(run)) = (world.get::<AnimationCacheRuntime>(owner), run) {
            self.inspect_character(world, entity, owner, cache, run, &mut out);
        }
        if let (true, Some(run)) = (world.has::<Animator>(entity), run) {
            let layer = json_object! {
                "layer": run.target_upper_body_layer.map_or("", StringId::text),
                "weight": run.target_upper_body_weight,
                "is_montage": run.upper_body_montage.is_some(),
                "time_sec": run.upper_body_time_sec,
            };
            out.set("upper_body_layer", layer);
        }
        let foot = world.get::<FootPlacementRuntime>(entity);
        let active_foot = foot.filter(|foot| foot.active);
        let look_at = world.get::<LookAtIk>(entity);
        let hand_ik = world.get::<HandIk>(entity);
        let ik = json_object! {
            "foot_placement_active": active_foot.is_some(),
            "foot_ik_weight": active_foot.map_or(0.0, |foot| foot.weight),
            "pelvis_height_offset_m": foot.map_or(0.0, |foot| foot.pelvis_height_offset_m),
            "look_at_weight": look_at.map_or(0.0, |look_at| look_at.weight),
            "hand_ik_weight": hand_ik.map_or(0.0, |hand_ik| hand_ik.weight),
        };
        out.set("ik_state", ik);
        out
    }

    /// The clips of the motion matching that a character plays, and how each moves it. An empty situation lists all.
    pub fn inspect_motion_clips(
        &self,
        world: &World,
        entity: EntityId,
        situation: &str,
    ) -> Result<Json> {
        let situation = if situation.is_empty() {
            None
        } else {
            let known: Vec<_> = Situation::ALL.iter().map(|(name, _)| *name).collect();
            let found = Situation::from_name(situation);
            Some(found.ok_or_else(|| {
                Error::invalid(describe_unknown_name("situation", situation, &known))
            })?)
        };
        let cache = world.get::<AnimationCacheRuntime>(ShownPoses::of(world).owner(entity));
        let graph_use = cache.and_then(|cache| cache.graph_use.as_ref());
        let clips = graph_use.and_then(|graph_use| self.shared.clips_of(graph_use));
        let database = clips.and_then(|clips| clips.motion_database.as_ref());
        let Some((graph_use, database)) = graph_use.zip(database) else {
            return Err(Error::new(
                ErrorCode::NotFound,
                format!(
                    "'{}' plays no graph with motion_matching, or its clips are not loaded yet",
                    world.name_of(entity)
                ),
            ));
        };
        let listed =
            (graph_use.graph.motion_matching.clips.iter().enumerate()).filter(|(_, clip)| {
                !clip.is_mirror
                    && situation
                        .is_none_or(|one| clip.plays_in(one, false) || clip.plays_in(one, true))
            });
        Ok(array(listed.map(|(index, clip)| {
            motion_clip_to_json(clip, &database.clip_move(index))
        })))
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
        out.set("active_state", run.active_state.name());
        out.set(
            "active_custom_state",
            run.active_custom_state_name.map_or("", StringId::text),
        );
        out.set("active_clip", cache.last_active_clip_path.as_str());
        out.set("landing_clip", cache.last_landing_clip_path.as_str());
        out.set("ragdoll_driven", run.ragdoll_driven);
        out.set("state_local_time_sec", run.state_local_time_sec);
        out.set("skeleton_path", cache.skeleton.path());
        out.set("avatar_path", bound.map_or("", |bound| &bound.avatar_path));
        out.set(
            "evaluated_joint_count",
            poses.skinning_matrices(owner).len(),
        );
        out.set("inertialization_active", run.inertialization.active);
        out.set("locomotion", locomotion_to_json(run));
        out.set("pose_output", pose_output_to_json(run));

        let graph_use = cache.graph_use.as_ref();
        let clips = graph_use.and_then(|graph_use| self.shared.clips_of(graph_use));
        let database = clips.and_then(|clips| clips.motion_database.as_ref());
        let graph = graph_use.map(|graph_use| &*graph_use.graph);
        let settings = graph.map(|graph| &graph.motion_matching);
        out.set(
            "motion_matching",
            motion_matching_to_json(run, settings.zip(database)),
        );
        let rig = json_object! {
            "ik_chains_solved": cache.mmd_stats.ik_chains_solved,
            "ik_chains_disabled": cache.mmd_stats.ik_chains_disabled,
            "appends_applied": cache.mmd_stats.appends_applied,
            "max_ik_error_m": cache.mmd_stats.max_ik_error_m,
        };
        out.set("mmd_rig", rig);
        out.set(
            "blend_space_2d",
            blend_space_to_json(graph, &cache.last_blend_weights),
        );
        if let Some(avatar) = bound.and_then(|bound| bound.avatar.as_deref()) {
            out.set(
                "avatar",
                avatar_to_json(avatar, poses.model_matrices(entity)),
            );
        }
        out.set("retarget_bindings", retarget_bindings_to_json(clips));
        let morphs = poses.morph_weights(owner).iter().map(|morph| {
            json_object! {
                "mesh": morph.mesh_path.as_str(),
                "name": morph.name.as_str(),
                "index": morph.index.map_or(-1, i64::from),
                "weight": morph.weight,
            }
        });
        out.set("active_morphs", array(morphs));
        out.set(
            "spring_bones",
            spring_bones_to_json(world, entity, owner, cache),
        );
    }
}

fn locomotion_to_json(run: &AnimatorRuntime) -> Json {
    let locomotion = &run.locomotion;
    let [left, right] = &locomotion.feet;
    json_object! {
        "left_foot_locked": left.phase == FootPhase::Locked,
        "right_foot_locked": right.phase == FootPhase::Locked,
        "lean_rad": vec2(locomotion.lean_rad),
        "stride_ratio": locomotion.stride_ratio,
        "stride_turn_rad": locomotion.stride_turn_rad,
        "velocity_mps": vec3(locomotion.last_velocity_mps.unwrap_or_default()),
    }
}

fn pose_output_to_json(run: &AnimatorRuntime) -> Json {
    let output = &run.pose_output;
    json_object! {
        "clip_speed_mps": output.clip_speed_mps,
        "clip_direction": vec2(output.clip_direction),
        "uses_clip_contacts": output.uses_clip_contacts,
        "clip_contacts": array(output.clip_contacts),
        "pose_jump_count": output.pose_jump_count,
        "recorded_stride_scale": output.recorded_stride_scale,
    }
}

fn trajectory_to_json(trajectory: &Trajectory) -> Json {
    let points = |values: &[Vec2]| array(values.iter().map(|&value| vec2(value)));
    let mut out = json_object! {
        "positions_m": points(&trajectory.future.positions_m),
        "directions": points(&trajectory.future.directions),
    };
    if let Some(past) = &trajectory.past {
        out.set("past_positions_m", points(&past.positions_m));
        out.set("past_directions", points(&past.directions));
    }
    out
}

fn cost_to_json(cost: Option<&CostBreakdown>) -> Json {
    let Some(cost) = cost.filter(|cost| cost.total().is_finite()) else {
        return Json::Null;
    };
    json_object! {
        "total": cost.total(),
        "foot_position": cost.foot_position,
        "foot_velocity": cost.foot_velocity,
        "hips_velocity": cost.hips_velocity,
        "trajectory_position": cost.trajectory_position,
        "trajectory_direction": cost.trajectory_direction,
        "past_trajectory_position": cost.past_trajectory_position,
        "past_trajectory_direction": cost.past_trajectory_direction,
        "gait_mismatch": cost.gait_mismatch,
        "clip_choice": cost.clip_choice,
    }
}

fn names_of(situations: &[Situation]) -> Json {
    array(situations.iter().map(|one| one.name()))
}

fn motion_clip_to_json(clip: &MotionClip, moves: &ClipMove) -> Json {
    let rounded = |value: f32| (value * 100.0).round() / 100.0;
    let gait_to_json = |gait: &ClipGait| {
        json_object! {
            "speed_mps": rounded(gait.speed_mps),
            "way_deg": gait.way_rad.map(|way_rad| way_rad.to_degrees().round()),
        }
    };
    json_object! {
        "clip": clip.path.as_str(),
        "situations": names_of(&clip.situations),
        "aim_situations": names_of(&clip.aim_situations),
        "cost": clip.cost,
        "length_sec": rounded(moves.duration_sec),
        "turn_deg": moves.turn_rad.to_degrees().round(),
        "top_speed_mps": rounded(moves.top_speed_mps),
        "start": gait_to_json(&moves.start),
        "end": gait_to_json(&moves.end),
    }
}

fn situation_to_json(state: &SituationState) -> Json {
    json_object! {
        "name": state.situation.name(),
        "speed_mps": state.speed_mps,
        "asked_speed_mps": state.asked_speed_mps,
        "turn_deg": state.turn_rad.to_degrees(),
        "wall_ahead_m": state.wall_ahead_m,
    }
}

/// The clips that came closest, and those that would have, were they made for the situation.
fn candidates_to_json(
    search: &LastSearch,
    settings: &MotionMatchingDescription,
    database: &MotionDatabase,
) -> [Json; 2] {
    const SHOWN: usize = 5;
    let gait = wanted_gait(
        settings,
        &search.trajectory,
        &search.goal,
        &search.situation,
    );
    let found = database.best_of_each_clip(&search.query, search.exclusion, &gait);
    let to_json = |result: &SearchResult| {
        let frame = &database.frames[result.frame];
        let clip = &settings.clips[frame.clip];
        let cost = database.cost_breakdown(&search.query, result.frame, &gait);
        json_object! {
            "clip": clip.path.as_str(),
            "time_sec": frame.time_sec,
            "situations": names_of(&clip.situations),
            "aim_situations": names_of(&clip.aim_situations),
            "cost": cost_to_json(cost.as_ref()),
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
        "current": cost_to_json(motion.current_breakdown.as_ref()),
        "best": cost_to_json(motion.best_breakdown.as_ref()),
    };
    if let Some(search) = &motion.last_search {
        last_search.set("situation", situation_to_json(&search.situation));
        last_search.set("trajectory", trajectory_to_json(&search.trajectory));
        if let Some((settings, database)) = matching {
            let [candidates, left_out] = candidates_to_json(search, settings, database);
            last_search.set("candidates", candidates);
            last_search.set("not_for_the_situation", left_out);
        }
    }
    json_object! {
        "database_frames": matching.map_or(0, |(_, database)| database.frames.len()),
        "active": motion.playing.is_some(),
        "clip_index": motion.playing.map_or(-1, |at| at.clip as i64),
        "clip_time_sec": motion.playing.map_or(0.0, |at| at.time_sec),
        "last_cost": motion.last_cost,
        "jump_count": motion.jump_count,
        "plays_blend_space": motion.plays_blend_space,
        "steady_gait_sec": motion.steady_gait_sec,
        "source_switch_count": motion.source_switch_count,
        "yaw_rate_rad_per_sec": run.trajectory.yaw_rate_rad_per_sec,
        "trajectory": trajectory_to_json(&run.trajectory.path),
        "since_search_sec": motion.since_search_sec,
        "situation": situation_to_json(&motion.situation),
        "last_search": last_search,
    }
}

fn blend_space_to_json(graph: Option<&AnimationGraph>, weights: &[f32]) -> Json {
    let samples = graph.map_or(&[][..], |graph| &graph.locomotion_samples);
    array(samples.iter().zip(weights).map(|(sample, &weight)| {
        json_object! {
            "clip": sample.clip_path.as_str(),
            "weight": weight,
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
            "joint_index": joint,
            "joint_name": mapping.joint_name.as_str(),
        };
        if let Some(model) = model_matrices.get(joint as usize) {
            mapped.set("model_position_m", vec3(model.w_axis.truncate()));
        }
        bones.set(bone.vrm_name(), mapped);
    }
    json_object! {
        "mapped_bone_count": avatar.mapped_bone_count(),
        "reference_hips_height_m": avatar.reference_hips_height_m,
        "total_height_m": avatar.total_height_m,
        "bones": bones,
    }
}

fn retarget_bindings_to_json(clips: Option<&GraphClips>) -> Json {
    let slots = clips.into_iter().flat_map(GraphClips::slots);
    array(slots.filter_map(|(path, slot)| {
        let rig = slot.rig()?;
        Some(json_object! {
            "clip": path,
            "source_skeleton": rig.source.logical_path.as_str(),
            "leg_length_scale": rig.leg_length_scale,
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
        "has_component": component.is_some(),
        "enabled": is_enabled,
        "avatar_spring_count": springs.len(),
        "avatar_joint_count": joint_count,
        "chain_count": rig.map_or(0, |rig| rig.chain_count),
        "joint_count": rig.map_or(0, |rig| rig.sim_joints.len()),
        "collider_count": rig.map_or(0, |rig| rig.colliders.len()),
        "simulating": simulation.initialized,
        "last_substeps": simulation.last_substeps,
        "reset_count": simulation.reset_count,
        "last_penetrations": simulation.last_penetrations,
        "last_angle_clamps": simulation.last_angle_clamps,
        "last_max_angular_speed_rad_per_s": simulation.last_max_angular_speed_rad_per_sec,
        "tuning_revision": world.tuning_revision::<SpringBoneTuning>(),
    }
}

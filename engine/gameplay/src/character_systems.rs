//! Connects the bodies of characters with their animation: root motion moves the body, and the posture, the ground
//! under the feet and the limbs of a ragdoll go to the pose.

use std::collections::BTreeMap;

use log::warn;
use plana_anim::apply_ragdoll_poses;
use plana_anim::components::{
    AnimationGraphPlayer, AnimationRagdollPoseRequest, Animator, FootPlacementRuntime,
    LocomotionInputRuntime, Posture, RagdollLimbPose,
};
use plana_anim::foot_placement::{
    FootPlacementSettings, GroundHit, ShownCharacter, update_foot_placement,
};
use plana_anim::runtime::AnimatorRuntime;
use plana_anim::shown_pose::ShownPoses;
use plana_asset::humanoid::BoneId;
use plana_core::angle::Radians;
use plana_core::math::{Quat, Vec2, Vec3, Vec4, WorldPosition, yaw_forward, yaw_rad_of};
use plana_physics::character::{
    CharacterExternalControl, CharacterMoveInput, CharacterMovement, CharacterMovementRuntime,
    CharacterMovementState, ground_move_limits_of,
};
use plana_physics::components::PHYSICS_WRITE;
use plana_physics::physics_world::PhysicsWorld;
use plana_physics::queries::{Physics, PhysicsQueryFilter, Raycast};
use plana_physics::ragdoll::{Ragdoll, RagdollRuntime, RagdollStart, RagdollState};
use plana_physics::requests::{
    CharacterAnimationTurnRequest, CharacterRootMotionRequest, RagdollActivateRequest,
};
use plana_world::Reflect;
use plana_world::components::{GAMEPLAY_WRITE, Transform};
use plana_world::debug_draw::{DebugDraw, DebugDrawParams, LineStyle};
use plana_world::entity::{EntityId, EntityRef};
use plana_world::query::Query;
use plana_world::scheduler::Scheduler;
use plana_world::system::{ScopeOrder, SystemStage};
use plana_world::time::FixedTime;
use plana_world::world::params::{MessageWriter, Res, ResMut, Sender, SrvMut, Steering, Taker};
use plana_world::world::{Entities, Message, SharedBy, World};

use crate::kinematic_mover::step_kinematic_movers;
use crate::player_character_input::forget_last_move_input;

pub fn register_character_types(world: &mut World) {
    world.register_message::<RagdollPushMessage>();
}

pub fn add_character_systems(systems: &mut Scheduler) {
    systems
        .add_with(&GAMEPLAY_WRITE, SystemStage::Input, forget_last_move_input)
        .before_writers_of::<CharacterMoveInput>();
    systems
        .add(SystemStage::PrePhysics, move_by_root_motion)
        .named("gameplay.root_motion_handoff")
        .writes_only_with::<Animator>(ScopeOrder::AfterOthers);
    systems
        .add_with(&PHYSICS_WRITE, SystemStage::PrePhysics, start_ragdolls)
        .named("gameplay.ragdoll_activation")
        .before(step_kinematic_movers);
    systems
        .add_with(
            &GAMEPLAY_WRITE,
            SystemStage::Physics,
            write_locomotion_input,
        )
        .named("gameplay.locomotion_input")
        .before(apply_ragdoll_poses);
    systems
        .add(SystemStage::Physics, send_ragdoll_poses)
        .named("gameplay.ragdoll_poses")
        .before(apply_ragdoll_poses);
    systems
        .add_with(&GAMEPLAY_WRITE, SystemStage::Physics, place_feet)
        .named("gameplay.foot_placement")
        .after(write_locomotion_input)
        .before(apply_ragdoll_poses);
}

pub fn move_by_root_motion(
    entities: &Entities,
    mut animated: Query<(
        EntityId,
        &AnimatorRuntime,
        &mut Transform,
        Option<&CharacterMovement>,
    )>,
    mut turns: Sender<CharacterAnimationTurnRequest>,
    mut moves: Sender<CharacterRootMotionRequest>,
) {
    for (entity, animator, mut transform, character) in &mut animated {
        let motion = &animator.pending_root_motion;
        if let Some(yaw_delta_rad) = motion.clip_turn_yaw_delta_rad
            && character.is_some()
        {
            turns.send(CharacterAnimationTurnRequest {
                target: entities.make_ref(entity),
                yaw_delta_rad,
            });
        }
        let Some(step) = motion.entity_step else {
            continue;
        };
        let world_delta_m = transform.transform_vector(step.translation_m);
        if character.is_some_and(|character| character.enabled) {
            moves.send(CharacterRootMotionRequest {
                target: entities.make_ref(entity),
                world_delta_m,
                yaw_delta_rad: step.yaw_rad,
            });
        } else {
            let turn = Quat::from_axis_angle(Vec3::Y, step.yaw_rad);
            transform.edit(|transform| {
                transform.rotation = (turn * transform.rotation).normalize();
                transform.position = transform.position.translated(world_delta_m);
            });
        }
    }
}

/// Pushes the ragdoll of a character that this machine steers on the other machines too
#[derive(Clone, Debug, Reflect)]
pub struct RagdollPushMessage {
    #[field(replicated)]
    pub target: EntityRef,
    #[field(replicated)]
    pub impulse_ns: Vec3,
}
impl Message for RagdollPushMessage {
    const SHARED_BY: SharedBy<Self> = SharedBy::OwnerOf(|push| push.target);
}

/// Whether a ragdoll that another machine decides about lies there is told by its `RagdollRuntime`; every machine lets
/// its own limbs fall.
fn start_ragdolls(
    entities: &Entities,
    steering: Steering,
    mut physics: ResMut<PhysicsWorld>,
    mut requests: Taker<RagdollActivateRequest>,
    mut pushes: MessageWriter<RagdollPushMessage>,
    poses: ShownPoses,
    bodies: Query<(
        EntityId,
        &Transform,
        &Ragdoll,
        Option<&RagdollRuntime>,
        Option<&CharacterMovementRuntime>,
    )>,
) {
    let mut impulses: BTreeMap<EntityId, Vec3> = BTreeMap::new();
    for (entity, _, _, run, _) in &bodies {
        if steering.is_elsewhere(entity) && run.is_some_and(RagdollRuntime::is_physics_active) {
            impulses.insert(entity, Vec3::ZERO);
        }
    }
    for push in pushes.received() {
        let entity = entities.resolve(&push.target);
        if let Some(impulse_ns) = entity.and_then(|entity| impulses.get_mut(&entity)) {
            *impulse_ns += push.impulse_ns;
        }
    }
    for request in requests.take() {
        let entity = entities.resolve(&request.target);
        let Some(entity) = entity.filter(|entity| !steering.is_elsewhere(*entity)) else {
            continue;
        };
        *impulses.entry(entity).or_insert(Vec3::ZERO) += request.impulse_ns;
        if steering.is_shared(entity) {
            pushes.write(RagdollPushMessage {
                target: request.target,
                impulse_ns: request.impulse_ns,
            });
        }
    }
    for (entity, impulse_ns) in impulses {
        let body = bodies
            .get(entity)
            .filter(|(_, _, ragdoll, ..)| ragdoll.enabled);
        let Some((_, transform, ragdoll, _, character)) = body else {
            warn!(
                "RagdollActivateRequest dropped: entity {} has no enabled Ragdoll",
                entities.expect_uuid(entity)
            );
            continue;
        };
        if !physics.ragdoll_limb_poses(entity).is_empty() {
            if impulse_ns != Vec3::ZERO {
                physics.add_impulse(entity, impulse_ns);
            }
            continue;
        }
        physics.start_ragdoll(&RagdollStart {
            entity,
            transform,
            ragdoll,
            avatar: poses.avatar(entity),
            model_matrices: poses.model_matrices(entity),
            velocity_mps: character.map_or(Vec3::ZERO, |character| character.velocity_mps),
            impulse_ns,
        });
    }
}

/// The posture, and whether the feet stand on the ground.
fn posture_of(
    character: Option<&CharacterMovementRuntime>,
    ragdoll: Option<&RagdollRuntime>,
    is_held: bool,
) -> (Posture, bool) {
    let state = character.map(|character| character.state);
    if state == Some(CharacterMovementState::Ragdoll)
        || ragdoll.is_some_and(RagdollRuntime::is_physics_active)
    {
        return (Posture::Ragdoll, false);
    }
    if state == Some(CharacterMovementState::RecoveringFromRagdoll)
        || ragdoll.is_some_and(RagdollRuntime::is_recovering)
    {
        let lies_face_down =
            ragdoll.is_some_and(|ragdoll| ragdoll.state == RagdollState::GettingUpFaceDown);
        let posture = if lies_face_down {
            Posture::GetUpFront
        } else {
            Posture::GetUpBack
        };
        return (posture, false);
    }
    let Some(character) = character else {
        return (Posture::Grounded, true);
    };
    if is_held || state == Some(CharacterMovementState::ExternalControl) {
        (Posture::Grounded, false)
    } else if character.jump_takeoff_remaining_sec > 0.0 || !character.is_grounded {
        (Posture::Jumping, character.is_grounded)
    } else {
        (Posture::Grounded, true)
    }
}

type Mover = (
    &'static CharacterMovement,
    &'static CharacterMovementRuntime,
    Option<&'static CharacterMoveInput>,
    Option<&'static CharacterExternalControl>,
);

fn write_locomotion_input(
    mut animated: Query<(
        EntityId,
        &Transform,
        &mut LocomotionInputRuntime,
        Option<&RagdollRuntime>,
    )>,
    movers: Query<Mover>,
    characters: Query<&CharacterMovement>,
) {
    // In front of a wall it stops on a way as long as it goes in this time.
    const BRAKING_SEC: f32 = 0.22;
    for (entity, transform, input, ragdoll) in &mut animated {
        let Some((character, run, asked, held)) = movers.get(entity) else {
            if ragdoll.is_some() && !characters.contains(entity) {
                (input.posture, input.on_ground) = posture_of(None, ragdoll, false);
            }
            continue;
        };
        if !character.enabled {
            *input = LocomotionInputRuntime {
                ground_travel_m: input.ground_travel_m,
                ..LocomotionInputRuntime::default()
            };
            (input.posture, input.on_ground) = posture_of(None, ragdoll, false);
            continue;
        }
        let to_local = |world: Vec3| transform.rotation.inverse() * world;
        let xz = |world: Vec3| {
            let local = to_local(world);
            Vec2::new(local.x, local.z)
        };
        let stands_still = CharacterMoveInput::default();
        let asked = asked.unwrap_or(&stands_still);
        let stopped = input.local_move_input != Vec2::ZERO && input.asked_speed_mps <= 0.0;
        let braking_m = run.speed_over_ground_mps * BRAKING_SEC;
        input.wall_ahead_m = if run.is_way_closed {
            Some(0.0)
        } else {
            (run.wall_ahead_m).filter(|wall_m| stopped || *wall_m <= braking_m)
        };
        input.local_move_velocity_xz_mps = xz(run.move_velocity_mps());
        input.locomotion_speed_mps = run.speed_over_ground_mps;
        input.ground_travel_m = run.ground_travel_m;
        input.local_move_input = xz(asked.world_move_input());
        input.asked_speed_mps = if input.wall_ahead_m.is_some() {
            0.0
        } else {
            asked.move_speed_mps * input.local_move_input.length().min(1.0)
        };
        input.local_facing_yaw_rad =
            (asked.facing_yaw_rad).map(|yaw| Radians(yaw_rad_of(to_local(yaw_forward(yaw.0)))));
        input.local_move_limits = ground_move_limits_of(character, asked);
        input.crouching = run.state == CharacterMovementState::Crouching;
        input.falling = run.state == CharacterMovementState::Falling;
        input.takeoff_sec = run.jump_takeoff_remaining_sec;
        input.vertical_speed_mps = to_local(run.move_velocity_mps()).y;
        (input.posture, input.on_ground) = posture_of(Some(run), ragdoll, held.is_some());
    }
}

fn send_ragdoll_poses(
    entities: &Entities,
    physics: Physics,
    poses: ShownPoses,
    ragdolls: Query<(EntityId, &Ragdoll, &RagdollRuntime)>,
    mut requests: Sender<AnimationRagdollPoseRequest>,
) {
    for (entity, ragdoll, run) in &ragdolls {
        let limbs = physics.world().ragdoll_limb_poses(entity);
        if !ragdoll.enabled || !run.is_physics_active() || limbs.is_empty() {
            continue;
        }
        let avatar = poses.avatar(entity);
        // A body that started to fall before its model was loaded did not know the joints yet.
        let joint_of = |bone: BoneId| {
            let without_chest = (bone == BoneId::Chest).then_some(BoneId::Spine);
            std::iter::once(bone)
                .chain(without_chest)
                .find_map(|bone| avatar?.joint_index(bone))
        };
        let limbs = limbs.iter().filter_map(|limb| {
            Some(RagdollLimbPose {
                joint: limb.joint.or_else(|| joint_of(limb.bone))?,
                position: limb.position,
                rotation: limb.rotation,
            })
        });
        requests.send(AnimationRagdollPoseRequest {
            target: entities.make_ref(entity),
            limbs: limbs.collect(),
        });
    }
}

fn place_feet(
    time: Res<FixedTime>,
    shown_lines: Res<DebugDrawParams>,
    mut lines: SrvMut<DebugDraw>,
    physics: Physics,
    poses: ShownPoses,
    mut walkers: Query<(
        EntityId,
        &AnimationGraphPlayer,
        &Transform,
        &AnimatorRuntime,
        Option<&LocomotionInputRuntime>,
        &mut FootPlacementRuntime,
    )>,
) {
    let ground_layers = physics.world().wall_layers();
    for (entity, _, transform, animator, input, feet) in &mut walkers {
        if animator.locomotion.last_entity_position.is_none() {
            *feet = FootPlacementRuntime::default();
            continue;
        }
        let Some(avatar) = poses.avatar(entity).filter(|avatar| {
            [BoneId::LeftFoot, BoneId::RightFoot]
                .iter()
                .all(|foot| avatar.joint_index(*foot).is_some())
        }) else {
            continue;
        };
        let character = ShownCharacter {
            transform,
            avatar: Some(avatar),
            model_matrices: poses.model_matrices(entity),
            input,
            only_seen_small: animator.only_seen_small,
        };
        let probe = |origin: WorldPosition, max_distance_m: f64| {
            let hit = physics.raycast_closest(&Raycast {
                origin,
                direction: Vec3::NEG_Y,
                max_distance_m,
                filter: PhysicsQueryFilter {
                    layers: ground_layers,
                    ignore: &[entity],
                    ..PhysicsQueryFilter::default()
                },
            });
            if shown_lines.humanoid_skeleton {
                let (end, color) = match &hit {
                    Some(hit) => (hit.position, Vec4::new(0.25, 1.0, 0.45, 1.0)),
                    None => (
                        origin.translated(Vec3::NEG_Y * max_distance_m as f32),
                        Vec4::new(1.0, 0.30, 0.25, 1.0),
                    ),
                };
                lines.line(origin, end, LineStyle::color(color).over_everything());
            }
            hit.map(|hit| GroundHit {
                position: hit.position,
                normal: hit.normal,
            })
        };
        update_foot_placement(
            &FootPlacementSettings::DEFAULT,
            &character,
            time.delta_sec,
            probe,
            feet,
        );
    }
}

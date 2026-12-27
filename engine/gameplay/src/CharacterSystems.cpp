#include "plana/gameplay/CharacterSystems.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <span>
#include <string>
#include <utility>

#include "GameplayWriteKey.h"
#include "LocomotionDebugDraw.h"
#include "SkeletonDebugDraw.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/anim/FootPlacement.h"
#include "plana/anim/LocomotionAdjustment.h"
#include "plana/anim/SkinnedMeshRuntimeComponent.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/Profiler.h"
#include "plana/core/Types.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::gameplay {

namespace {

using RootMotionHandoffWorld = world::SystemWorld<
    world::Reads<
        anim::AnimatorComponent,
        anim::AnimatorRuntimeComponent,
        physics::CharacterControllerComponent,
        world::FixedTime>,
    world::Writes<world::TransformComponent>,
    world::Sends<physics::CharacterAnimationTurnRequest, physics::CharacterRootMotionRequest>>;

using RagdollActivationSystemWorld = world::SystemWorld<
    world::Reads<
        world::FixedTime,
        world::TransformComponent,
        physics::RagdollComponent,
        physics::RagdollRuntimeComponent,
        physics::CharacterControllerRuntimeComponent,
        anim::SkinnedMeshRuntimeComponent,
        anim::LeaderPoseComponent>,
    world::Writes<physics::PhysicsWorld>,
    world::Sends<>,
    world::Takes<physics::RagdollActivateRequest>>;

using HumanoidPostPhysicsWorld = world::SystemWorld<
    world::Reads<
        world::TransformComponent,
        physics::CharacterControllerComponent,
        physics::CharacterMoveInputComponent,
        physics::CharacterExternalControlComponent,
        physics::CharacterControllerRuntimeComponent,
        physics::RagdollComponent,
        physics::RagdollRuntimeComponent,
        anim::SkinnedMeshRuntimeComponent,
        anim::LeaderPoseComponent,
        anim::AnimatorComponent,
        anim::AnimatorRuntimeComponent,
        anim::AnimationGraphPlayerComponent,
        world::FixedTime,
        physics::PhysicsWorld,
        world::DebugDrawParams>,
    world::Writes<anim::LocomotionInputRuntimeComponent, anim::FootPlacementRuntimeComponent, world::DebugDrawBuffer>,
    world::Sends<anim::AnimationRagdollPoseRequest>>;

struct BodyPosture {
    anim::LocomotionAnimationState Posture = anim::LocomotionAnimationState::Grounded;
    bool OnGround = true;
};

[[nodiscard]] BodyPosture DecideBodyPosture(
    const HumanoidPostPhysicsWorld& ActiveWorld,
    world::EntityId Entity,
    const physics::CharacterControllerRuntimeComponent* CharacterRun
) {
    const auto* RagdollRun = ActiveWorld.TryGet<physics::RagdollRuntimeComponent>(Entity);
    const auto CharacterIn = [&](physics::CharacterMovementState State) {
        return CharacterRun != nullptr && CharacterRun->State == State;
    };
    if (CharacterIn(physics::CharacterMovementState::Ragdoll) ||
        (RagdollRun != nullptr && RagdollRun->IsPhysicsActive())) {
        return BodyPosture{.Posture = anim::LocomotionAnimationState::Ragdoll, .OnGround = false};
    }
    if (CharacterIn(physics::CharacterMovementState::RecoveringFromRagdoll) ||
        (RagdollRun != nullptr && RagdollRun->IsRecovering())) {
        const bool Front = RagdollRun != nullptr && RagdollRun->State == physics::RagdollState::GettingUpFaceDown;
        return BodyPosture{
            .Posture = Front ? anim::LocomotionAnimationState::GetUpFront : anim::LocomotionAnimationState::GetUpBack,
            .OnGround = false,
        };
    }
    if (CharacterRun == nullptr) {
        return BodyPosture{};
    }
    if (ActiveWorld.Has<physics::CharacterExternalControlComponent>(Entity) ||
        CharacterIn(physics::CharacterMovementState::ExternalControl)) {
        return BodyPosture{.Posture = anim::LocomotionAnimationState::Grounded, .OnGround = false};
    }
    const bool OnGround = CharacterRun->IsGrounded;
    const bool Airborne = CharacterRun->JumpTakeoffRemainingSec > 0.0f || !OnGround;
    return BodyPosture{
        .Posture = Airborne ? anim::LocomotionAnimationState::Jumping : anim::LocomotionAnimationState::Grounded,
        .OnGround = OnGround,
    };
}

void WriteLocomotionInput(HumanoidPostPhysicsWorld& ActiveWorld) {
    ActiveWorld.Each<
        world::TransformComponent,
        physics::CharacterControllerComponent,
        physics::CharacterControllerRuntimeComponent,
        anim::LocomotionInputRuntimeComponent>([&](world::EntityId Entity,
                                                   const world::TransformComponent& Transform,
                                                   const physics::CharacterControllerComponent& Character,
                                                   const physics::CharacterControllerRuntimeComponent& CharacterRun,
                                                   anim::LocomotionInputRuntimeComponent& Input) {
        if (!Character.Enabled) {
            return;
        }
        const core::Vec3 LocalVelocity = glm::inverse(Transform.Rotation) * CharacterRun.MoveVelocityMps();
        Input.LocalMoveVelocityXzMps = core::Vec2{LocalVelocity.x, LocalVelocity.z};
        Input.LocomotionSpeedMps = CharacterRun.SpeedOverGroundMps;
        Input.GroundTravelM = CharacterRun.GroundTravelM;
        const auto* AskedMoveInput = ActiveWorld.TryGet<physics::CharacterMoveInputComponent>(Entity);
        const physics::CharacterMoveInputComponent MoveIntent =
            AskedMoveInput != nullptr ? *AskedMoveInput : physics::CharacterMoveInputComponent{};
        const core::Vec3 LocalIntent = glm::inverse(Transform.Rotation) * MoveIntent.WorldMoveInput();
        Input.LocalMoveInput = core::Vec2{LocalIntent.x, LocalIntent.z};
        Input.AskedSpeedMps = MoveIntent.MoveSpeedMps * std::min(1.0f, glm::length(Input.LocalMoveInput));
        Input.LocalFacingYawRad.reset();
        if (MoveIntent.FacingYawRad.has_value()) {
            const core::Vec3 WantedFacing = core::YawForward(MoveIntent.FacingYawRad->Value);
            Input.LocalFacingYawRad = core::Radians{core::YawRadOf(glm::inverse(Transform.Rotation) * WantedFacing)};
        }
        Input.LocalMoveLimits = physics::GroundMoveLimitsOf(Character, MoveIntent);
        Input.Crouching = CharacterRun.State == physics::CharacterMovementState::Crouching;
        Input.Falling = CharacterRun.State == physics::CharacterMovementState::Falling;
        Input.VerticalSpeedMps = LocalVelocity.y;
        const BodyPosture Body = DecideBodyPosture(ActiveWorld, Entity, &CharacterRun);
        Input.Posture = Body.Posture;
        Input.OnGround = Body.OnGround;
    });

    ActiveWorld.Each<physics::RagdollRuntimeComponent, anim::LocomotionInputRuntimeComponent>(
        [&](world::EntityId Entity,
            const physics::RagdollRuntimeComponent&,
            anim::LocomotionInputRuntimeComponent& Input) {
            if (ActiveWorld.Has<physics::CharacterControllerComponent>(Entity)) {
                return;
            }
            const BodyPosture Body = DecideBodyPosture(ActiveWorld, Entity, nullptr);
            Input.Posture = Body.Posture;
            Input.OnGround = Body.OnGround;
        }
    );
}

void SendRagdollPoses(HumanoidPostPhysicsWorld& ActiveWorld, const physics::PhysicsWorld& Physics) {
    ActiveWorld.Each<physics::RagdollComponent, physics::RagdollRuntimeComponent>(
        [&](world::EntityId Entity,
            const physics::RagdollComponent& Ragdoll,
            const physics::RagdollRuntimeComponent& RagdollRun) {
            if (!Ragdoll.Enabled || !RagdollRun.IsPhysicsActive()) {
                return;
            }
            const auto LimbPoses = Physics.FindRagdollLimbPoses(Entity);
            if (LimbPoses.empty()) {
                return;
            }
            const asset::HumanoidAvatarData* Avatar = anim::FindEntityAvatar(ActiveWorld, Entity);
            anim::AnimationRagdollPoseRequest Request{.Target = ActiveWorld.MakeRef(Entity)};
            Request.Limbs.reserve(std::min<usize>(LimbPoses.size(), physics::RagdollLimbCount));
            for (const physics::RagdollLimbPose& Source : LimbPoses) {
                if (Request.Limbs.size() >= physics::RagdollLimbCount) {
                    break;
                }
                i32 JointIndex = Source.SkeletonJointIndex;
                if (JointIndex < 0 && Avatar != nullptr) {
                    JointIndex = Avatar->FindJointIndex(Source.Bone);
                    if (JointIndex < 0 && Source.Bone == asset::HumanoidBoneId::Chest) {
                        JointIndex = Avatar->FindJointIndex(asset::HumanoidBoneId::Spine);
                    }
                }
                Request.Limbs.push_back(
                    anim::RagdollLimbWorldPose{
                        .JointIndex = JointIndex,
                        .WorldPosition = Source.WorldPosition,
                        .WorldRotation = Source.WorldRotation,
                    }
                );
            }
            ActiveWorld.SendRequest(std::move(Request));
        }
    );
}

void SolveFootPlacement(
    HumanoidPostPhysicsWorld& ActiveWorld,
    const physics::PhysicsWorld& Physics,
    f32 StepDeltaSec,
    bool DrawHumanoidDebug
) {
    const u32 IkGroundMask = Physics.WallLayerMask();
    world::DebugDrawBuffer& Debug = ActiveWorld.GetResource<world::DebugDrawBuffer>();
    world::EntityId ProbedEntity{};
    const anim::FootGroundProbe ProbeGround = [&](const core::WorldPosition64& Origin, f64 DistanceM) {
        physics::RaycastQuery Ray{};
        Ray.Origin = Origin;
        Ray.Direction = -core::Axis::Up;
        Ray.MaxDistance = DistanceM;
        Ray.Filter.LayerMask = IkGroundMask;
        Ray.Filter.IgnoreEntities = std::span<const world::EntityId>(&ProbedEntity, 1u);
        const physics::RaycastHit Hit = Physics.RaycastClosest(Ray);
        if (DrawHumanoidDebug) {
            const core::WorldPosition64 RayEnd =
                Hit.Hit ? Hit.Position : Origin.Translated(core::Vec3{0.0f, -static_cast<f32>(DistanceM), 0.0f});
            const core::Vec4 RayColor =
                Hit.Hit ? core::Vec4{0.25f, 1.0f, 0.45f, 1.0f} : core::Vec4{1.0f, 0.30f, 0.25f, 1.0f};
            Debug.AddLine(Origin, RayEnd, RayColor, false, 1);
        }
        return anim::FootGroundHit{.Hit = Hit.Hit, .Position = Hit.Position, .Normal = Hit.Normal};
    };

    ActiveWorld.Each<world::TransformComponent, anim::AnimationGraphPlayerComponent>(
        [&](world::EntityId Entity,
            const world::TransformComponent& Transform,
            const anim::AnimationGraphPlayerComponent&) {
            auto* const FootRun = ActiveWorld.TryGet<anim::FootPlacementRuntimeComponent>(Entity);
            const auto* const Run = ActiveWorld.TryGet<anim::AnimatorRuntimeComponent>(Entity);
            if (FootRun == nullptr || Run == nullptr) {
                return;
            }
            const bool WasPosed = Run->Locomotion.HasLastEntity;
            if (!WasPosed) {
                *FootRun = anim::FootPlacementRuntimeComponent{};
                return;
            }
            const asset::HumanoidAvatarData* const Avatar = anim::FindEntityAvatar(ActiveWorld, Entity);
            if (Avatar == nullptr || Avatar->FindJointIndex(asset::HumanoidBoneId::LeftFoot) < 0 ||
                Avatar->FindJointIndex(asset::HumanoidBoneId::RightFoot) < 0) {
                return;
            }
            ProbedEntity = Entity;
            const anim::FootPlacementPose Pose{
                .Transform = Transform,
                .Avatar = Avatar,
                .ModelMatrices = anim::FindModelSpaceMatrices(ActiveWorld, Entity),
                .Input = ActiveWorld.TryGet<anim::LocomotionInputRuntimeComponent>(Entity),
                .OnlySeenSmall = Run->OnlySeenSmall,
            };
            anim::UpdateFootPlacement(anim::FootPlacementParams{}, Pose, StepDeltaSec, ProbeGround, *FootRun);
        }
    );
}

void HandOffRootMotionToPhysics(RootMotionHandoffWorld& ActiveWorld) {
    ActiveWorld.Each<world::TransformComponent, anim::AnimatorComponent>(
        [&](world::EntityId Entity, world::TransformComponent Transform, const anim::AnimatorComponent&) {
            const auto* Run = ActiveWorld.TryGet<anim::AnimatorRuntimeComponent>(Entity);
            const anim::RootMotionDelta RootDelta = Run != nullptr ? Run->PendingRootMotion : anim::RootMotionDelta{};
            const auto* Character = ActiveWorld.TryGet<physics::CharacterControllerComponent>(Entity);
            if (RootDelta.HasClipTurn && Character != nullptr) {
                ActiveWorld.SendRequest(
                    physics::CharacterAnimationTurnRequest{
                        .Target = ActiveWorld.MakeRef(Entity),
                        .YawDeltaRad = RootDelta.ClipTurnYawDeltaRad,
                    }
                );
            }
            if (!RootDelta.Active) {
                return;
            }
            const core::Vec3 WorldDelta = Transform.TransformVector(RootDelta.LocalTranslationDelta);
            if (Character != nullptr && Character->Enabled) {
                ActiveWorld.SendRequest(
                    physics::CharacterRootMotionRequest{
                        .Target = ActiveWorld.MakeRef(Entity),
                        .WorldDeltaM = WorldDelta,
                        .YawDeltaRad = RootDelta.YawDeltaRad,
                    }
                );
            } else {
                if (std::abs(RootDelta.YawDeltaRad) > 1e-6f) {
                    Transform.Rotation =
                        glm::normalize(glm::angleAxis(RootDelta.YawDeltaRad, core::Axis::Up) * Transform.Rotation);
                }
                Transform.Position = Transform.Position.Translated(WorldDelta);
                ActiveWorld.Set(Entity, Transform);
            }
        }
    );
}

void ActivateRequestedRagdolls(RagdollActivationSystemWorld& ActiveWorld) {
    physics::PhysicsWorld& Physics = ActiveWorld.GetResource<physics::PhysicsWorld>();
    std::map<world::EntityId, core::Vec3> Impulses;
    for (const physics::RagdollActivateRequest& Request : ActiveWorld.TakeRequests<physics::RagdollActivateRequest>()) {
        if (const world::EntityId Entity = ActiveWorld.Resolve(Request.Target); Entity.IsValid()) {
            Impulses.try_emplace(Entity, 0.0f, 0.0f, 0.0f).first->second += Request.ImpulseNs;
        }
    }
    for (const auto& [Entity, ImpulseNs] : Impulses) {
        const auto* Ragdoll = ActiveWorld.TryGet<physics::RagdollComponent>(Entity);
        const auto* RagdollRun = ActiveWorld.TryGet<physics::RagdollRuntimeComponent>(Entity);
        if (Ragdoll == nullptr || !Ragdoll->Enabled) {
            PLANA_LOG_WARN(
                "RagdollActivateRequest dropped: entity {} has no enabled Ragdoll",
                ActiveWorld.GetUuid(Entity).ToString()
            );
            continue;
        }
        if (RagdollRun != nullptr && RagdollRun->IsPhysicsActive()) {
            Physics.AddImpulse(Entity, ImpulseNs);
            continue;
        }
        core::Vec3 InheritedVelocity{0.0f, 0.0f, 0.0f};
        if (const auto* CharacterRun = ActiveWorld.TryGet<physics::CharacterControllerRuntimeComponent>(Entity)) {
            InheritedVelocity = CharacterRun->VelocityMps;
        }
        const asset::HumanoidAvatarData* Avatar = anim::FindEntityAvatar(ActiveWorld, Entity);
        const auto ModelMatrices = anim::FindModelSpaceMatrices(ActiveWorld, Entity);
        if (!Physics.ActivateRagdoll(ActiveWorld, Entity, Avatar, ModelMatrices, InheritedVelocity, ImpulseNs)) {
            PLANA_LOG_ERROR("'{}' could not start its ragdoll", ActiveWorld.GetUuid(Entity).ToString());
        }
    }
}

void SyncPostPhysicsHumanoidState(HumanoidPostPhysicsWorld& ActiveWorld) {
    PLANA_PROFILE_SCOPE("Gameplay::SyncPostPhysicsHumanoidState");
    const physics::PhysicsWorld& Physics = ActiveWorld.GetResource<physics::PhysicsWorld>();
    WriteLocomotionInput(ActiveWorld);
    SendRagdollPoses(ActiveWorld, Physics);
    SolveFootPlacement(
        ActiveWorld,
        Physics,
        ActiveWorld.GetResource<world::FixedTime>().DeltaSec,
        ActiveWorld.GetResource<world::DebugDrawParams>().HumanoidSkeleton
    );
}

}  // namespace

core::Result<void> AddCharacterSystems(world::SystemScheduler& Systems) {
    return Systems.AddSystems({
        world::MakeSystem(
            {.Name = "gameplay.root_motion_handoff",
             .Stage = world::SystemStage::PrePhysics,
             .WritesOnly = {.OnlyWith = world::Access<anim::AnimatorComponent>()}},
            &HandOffRootMotionToPhysics
        ),
        world::MakeSystem(
            {.Name = "gameplay.ragdoll_activation",
             .Stage = world::SystemStage::PrePhysics,
             .Before = {"gameplay.kinematic_mover"}},
            &ActivateRequestedRagdolls
        ),
        world::MakeSystem(
            {.Name = "gameplay.humanoid_post_physics",
             .Stage = world::SystemStage::Physics,
             .Before = {"anim.ragdoll_pose"}},
            &SyncPostPhysicsHumanoidState,
            GameplayWrite
        ),
        world::MakeSystem(
            {.Name = "gameplay.skeleton_debug_draw",
             .Stage = world::SystemStage::Extract,
             .After = {"physics.debug_draw"}},
            &EmitSkeletonDebugDraw
        ),
        world::MakeSystem(
            {.Name = "gameplay.locomotion_debug_draw",
             .Stage = world::SystemStage::Extract,
             .After = {"gameplay.skeleton_debug_draw"}},
            &EmitLocomotionDebugDraw
        ),
    });
}

}  // namespace plana::gameplay

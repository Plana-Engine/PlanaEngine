#include "plana/character/CharacterSystems.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <span>
#include <string>
#include <utility>

#include "CharacterWriteKey.h"
#include "LocomotionDebugDraw.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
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
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::character {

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
        anim::FootPlacementComponent,
        world::FixedTime,
        physics::PhysicsWorld,
        world::DebugDrawParams>,
    world::Writes<anim::LocomotionInputRuntimeComponent, anim::FootPlacementRuntimeComponent, world::DebugDrawBuffer>,
    world::Sends<anim::AnimationRagdollPoseRequest>>;

// Walking down stairs leaves the ground for a few ticks at every edge. That still looks like walking, for as long as
// the character may still jump and the next step is below: walking off a ledge is a fall at once.
bool LooksGrounded(
    const physics::PhysicsWorld& Physics,
    world::EntityId Entity,
    const world::TransformComponent& Transform,
    const physics::CharacterControllerRuntimeComponent& CharacterRun
) {
    if (CharacterRun.IsGrounded || CharacterRun.CoyoteTimerSec <= 0.0f) {
        return CharacterRun.IsGrounded;
    }
    constexpr f32 StepBelowM = 0.45f;
    constexpr f32 UpMarginM = 0.10f;
    physics::RaycastQuery Ray{};
    Ray.Origin = Transform.Position.Translated(core::Vec3{0.0f, UpMarginM, 0.0f});
    Ray.Direction = core::Vec3{0.0f, -1.0f, 0.0f};
    Ray.MaxDistance = static_cast<f64>(UpMarginM + StepBelowM);
    Ray.LayerMask =
        physics::LayerBit(physics::PhysicsLayer::StaticWorld) | physics::LayerBit(physics::PhysicsLayer::DynamicProp);
    Ray.IgnoreEntity1 = Entity;
    return Physics.RaycastClosest(Ray).Hit;
}

// The body posture the animation plays and whether the feet stand on the ground (foot placement may plant them),
// decided once per tick from the CharacterController (null without one) and the Ragdoll.
struct BodyPosture {
    anim::LocomotionAnimationState Posture = anim::LocomotionAnimationState::Grounded;
    bool OnGround = true;
};

[[nodiscard]] BodyPosture DecideBodyPosture(
    const HumanoidPostPhysicsWorld& ActiveWorld,
    const physics::PhysicsWorld& Physics,
    world::EntityId Entity,
    const world::TransformComponent& Transform,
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
        const bool Front = RagdollRun != nullptr && RagdollRun->State == physics::RagdollState::RecoveringFront;
        return BodyPosture{
            .Posture = Front ? anim::LocomotionAnimationState::GetUpFront : anim::LocomotionAnimationState::GetUpBack,
            .OnGround = false,
        };
    }
    if (CharacterRun == nullptr) {
        return BodyPosture{};
    }
    // Moved by game code: the Animator's CustomStateName and actions decide what plays, and nothing plants the feet.
    if (ActiveWorld.Has<physics::CharacterExternalControlComponent>(Entity) ||
        CharacterIn(physics::CharacterMovementState::ExternalControl)) {
        return BodyPosture{.Posture = anim::LocomotionAnimationState::Grounded, .OnGround = false};
    }
    const bool OnGround = LooksGrounded(Physics, Entity, Transform, *CharacterRun);
    // The push-off before a delayed jump plays as part of the jump clip.
    const bool Airborne = CharacterRun->JumpTakeoffTimerSec > 0.0f || !OnGround;
    return BodyPosture{
        .Posture = Airborne ? anim::LocomotionAnimationState::Jumping : anim::LocomotionAnimationState::Grounded,
        .OnGround = OnGround,
    };
}

// Writes each animated character's LocomotionInputRuntimeComponent: its CharacterController's movement and posture,
// and the ragdoll posture of NPCs without a CharacterController. Values hold while nothing writes them.
void WriteLocomotionInput(HumanoidPostPhysicsWorld& ActiveWorld, const physics::PhysicsWorld& Physics) {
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
        const core::Vec3 LocalVelocity =
            glm::inverse(Transform.Rotation) * (CharacterRun.VelocityMps - CharacterRun.BlockedVelocityMps);
        Input.LocalMoveVelocityMps = core::Vec2{LocalVelocity.x, LocalVelocity.z};
        Input.LocomotionSpeedMps = std::min(CharacterRun.HorizontalSpeedMps, glm::length(Input.LocalMoveVelocityMps));
        // No CharacterMoveInput: no intent, so LocalMoveInput stays zero.
        Input.LocalMoveInput = core::Vec2{0.0f, 0.0f};
        if (const auto* MoveIntent = ActiveWorld.TryGet<physics::CharacterMoveInputComponent>(Entity)) {
            const f32 ReferenceYaw = MoveIntent->ReferenceYawRad.Value;
            const core::Vec3 Intent = core::YawRight(ReferenceYaw) * MoveIntent->MoveInput.x +
                core::YawForward(ReferenceYaw) * MoveIntent->MoveInput.y;
            const core::Vec3 LocalIntent = glm::inverse(Transform.Rotation) * Intent;
            Input.LocalMoveInput = core::Vec2{LocalIntent.x, LocalIntent.z};
        }
        Input.LocalMoveLimits = physics::GroundMoveLimitsOf(Character);
        Input.Crouching = CharacterRun.State == physics::CharacterMovementState::Crouching;
        const BodyPosture Body = DecideBodyPosture(ActiveWorld, Physics, Entity, Transform, &CharacterRun);
        Input.Posture = Body.Posture;
        Input.OnGround = Body.OnGround;
    });

    // Ragdoll posture of NPCs without a CharacterController.
    ActiveWorld
        .Each<world::TransformComponent, physics::RagdollRuntimeComponent, anim::LocomotionInputRuntimeComponent>(
            [&](world::EntityId Entity,
                const world::TransformComponent& Transform,
                const physics::RagdollRuntimeComponent& /*RagdollRun*/,
                anim::LocomotionInputRuntimeComponent& Input) {
                if (ActiveWorld.Has<physics::CharacterControllerComponent>(Entity)) {
                    return;
                }
                const BodyPosture Body = DecideBodyPosture(ActiveWorld, Physics, Entity, Transform, nullptr);
                Input.Posture = Body.Posture;
                Input.OnGround = Body.OnGround;
            }
        );
}

// Sends where each active ragdoll put its limbs to the animation (anim.ragdoll_pose poses the skeleton with them).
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

// Solve physics-raycast foot placement: FootPlacementComponent settings in, FootPlacementRuntimeComponent out.
void SolveFootPlacement(
    HumanoidPostPhysicsWorld& ActiveWorld,
    const physics::PhysicsWorld& Physics,
    f32 StepDeltaSec,
    bool DrawHumanoidDebug
) {
    const u32 IkGroundMask =
        physics::LayerBit(physics::PhysicsLayer::StaticWorld) | physics::LayerBit(physics::PhysicsLayer::DynamicProp);
    world::DebugDrawBuffer& Debug = ActiveWorld.GetResource<world::DebugDrawBuffer>();

    ActiveWorld.Each<world::TransformComponent, anim::FootPlacementComponent>(
        [&](world::EntityId Entity,
            const world::TransformComponent& Transform,
            const anim::FootPlacementComponent& Foot) {
            auto* const FootRunPtr = ActiveWorld.TryGet<anim::FootPlacementRuntimeComponent>(Entity);
            if (FootRunPtr == nullptr) {
                return;
            }
            anim::FootPlacementRuntimeComponent& FootRun = *FootRunPtr;
            const auto* Animator = ActiveWorld.TryGet<anim::AnimatorComponent>(Entity);
            const auto* Run = ActiveWorld.TryGet<anim::AnimatorRuntimeComponent>(Entity);
            if (Animator == nullptr || Run == nullptr) {
                return;
            }
            // Planted only on the ground (as runtime decided this tick) and below the foot IK's top speed.
            const anim::LocomotionInputRuntimeComponent* Input =
                ActiveWorld.TryGet<anim::LocomotionInputRuntimeComponent>(Entity);
            const bool GroundedEligible =
                Foot.Enabled && Input != nullptr && Input->OnGround && Input->LocomotionSpeedMps < Foot.MaxSpeedMps;

            if (GroundedEligible) {
                const asset::HumanoidAvatarData* Avatar = anim::FindEntityAvatar(ActiveWorld, Entity);
                const auto ModelMatrices = anim::FindModelSpaceMatrices(ActiveWorld, Entity);
                core::Vec3 LeftFootXz{0.10f, 0.0f, 0.0f};
                core::Vec3 RightFootXz{-0.10f, 0.0f, 0.0f};
                if (Avatar != nullptr && !ModelMatrices.empty()) {
                    const i32 LIndex = Avatar->FindJointIndex(asset::HumanoidBoneId::LeftFoot);
                    const i32 RIndex = Avatar->FindJointIndex(asset::HumanoidBoneId::RightFoot);
                    if (LIndex >= 0 && std::cmp_less(LIndex, ModelMatrices.size())) {
                        const core::Mat4& Lm = ModelMatrices[static_cast<usize>(LIndex)];
                        LeftFootXz = core::Vec3{Lm[3].x, 0.0f, Lm[3].z};
                    }
                    if (RIndex >= 0 && std::cmp_less(RIndex, ModelMatrices.size())) {
                        const core::Mat4& Rm = ModelMatrices[static_cast<usize>(RIndex)];
                        RightFootXz = core::Vec3{Rm[3].x, 0.0f, Rm[3].z};
                    }
                }

                const f32 ScaleY = std::max(0.01f, std::abs(Transform.Scale.y));
                const f32 UpMargin = Foot.RayUpMarginM;
                const f32 DownMargin = Foot.RayDownMarginM;

                const auto ProbeFoot =
                    [&](const core::Vec3& FootModelXz, f32& OutDeltaY, core::Vec3& OutModelNormal) -> bool {
                    const core::WorldPosition64 BaseWorld =
                        Transform.Position.Translated(Transform.Rotation * (FootModelXz * Transform.Scale));
                    physics::RaycastQuery Ray{};
                    Ray.Origin = BaseWorld.Translated(core::Vec3{0.0f, UpMargin, 0.0f});
                    Ray.Direction = core::Vec3{0.0f, -1.0f, 0.0f};
                    Ray.MaxDistance = static_cast<f64>(UpMargin + DownMargin);
                    Ray.LayerMask = IkGroundMask;
                    Ray.IgnoreEntity1 = Entity;
                    const physics::RaycastHit Hit = Physics.RaycastClosest(Ray);
                    if (DrawHumanoidDebug) {
                        const core::WorldPosition64 RayEnd = Hit.Hit
                            ? Hit.Position
                            : Ray.Origin.Translated(core::Vec3{0.0f, -(UpMargin + DownMargin), 0.0f});
                        const core::Vec4 RayColor =
                            Hit.Hit ? core::Vec4{0.25f, 1.0f, 0.45f, 1.0f} : core::Vec4{1.0f, 0.30f, 0.25f, 1.0f};
                        Debug.AddLine(Ray.Origin, RayEnd, RayColor, false, 1);
                    }
                    if (!Hit.Hit) {
                        OutDeltaY = 0.0f;
                        OutModelNormal = core::Vec3{0.0f, 1.0f, 0.0f};
                        return false;
                    }
                    OutDeltaY = static_cast<f32>(Hit.Position.Y - Transform.Position.Y);
                    const core::Vec3 LocalNormal = glm::inverse(Transform.Rotation) * Hit.Normal;
                    const f32 NLength = glm::length(LocalNormal);
                    OutModelNormal = (NLength > 1e-4f) ? (LocalNormal / NLength) : core::Vec3{0.0f, 1.0f, 0.0f};
                    return true;
                };

                f32 LeftDeltaY = 0.0f;
                f32 RightDeltaY = 0.0f;
                core::Vec3 LeftNormal{0.0f, 1.0f, 0.0f};
                core::Vec3 RightNormal{0.0f, 1.0f, 0.0f};
                const bool HitL = ProbeFoot(LeftFootXz, LeftDeltaY, LeftNormal);
                const bool HitR = ProbeFoot(RightFootXz, RightDeltaY, RightNormal);
                // A foot on a stair also stands on the tread under its toes, and a swinging foot rises before it
                // reaches the edge of the next tread.
                const core::Vec3 TravelMps{Input->LocalMoveVelocityMps.x, 0.0f, Input->LocalMoveVelocityMps.y};
                const auto RaiseToToes = [&](const core::Vec3& FootModelXz,
                                             const core::Vec3& PreviousFootModel,
                                             const core::Vec3& Normal,
                                             f32& InOutDeltaY) {
                    constexpr f32 ToeAheadM = 0.15f;
                    constexpr f32 SwingLookaheadSec = 0.12f;
                    constexpr f32 MaxSwingAheadM = 0.45f;
                    constexpr f32 FlatNormal = 0.98f;
                    if (Normal.y <= FlatNormal) {
                        return;
                    }
                    core::Vec3 SwingAheadM{0.0f};
                    if (FootRun.Active) {
                        const core::Vec3 FootMps = TravelMps + ((FootModelXz - PreviousFootModel) / StepDeltaSec);
                        SwingAheadM = core::Vec3{FootMps.x, 0.0f, FootMps.z} * SwingLookaheadSec;
                        SwingAheadM *= std::min(1.0f, MaxSwingAheadM / std::max(glm::length(SwingAheadM), 1e-4f));
                    }
                    const core::Vec3 ToeModelXz = FootModelXz + core::Axis::Forward * ToeAheadM;
                    for (const core::Vec3& ProbeXz : {ToeModelXz, ToeModelXz + SwingAheadM}) {
                        f32 ToeDeltaY = 0.0f;
                        core::Vec3 ToeNormal{0.0f, 1.0f, 0.0f};
                        // A probe that starts inside a wall or a crate reports its own start height.
                        if (ProbeFoot(ProbeXz, ToeDeltaY, ToeNormal) && ToeNormal.y > FlatNormal &&
                            ToeDeltaY < UpMargin - 0.01f) {
                            InOutDeltaY = std::max(InOutDeltaY, ToeDeltaY);
                        }
                    }
                };
                RaiseToToes(LeftFootXz, FootRun.LeftFootTargetModel, LeftNormal, LeftDeltaY);
                RaiseToToes(RightFootXz, FootRun.RightFootTargetModel, RightNormal, RightDeltaY);

                if (HitL || HitR) {
                    const f32 LowestFootDelta = std::min({0.0f, HitL ? LeftDeltaY : 0.0f, HitR ? RightDeltaY : 0.0f});
                    const f32 TargetPelvisOffset = std::clamp(LowestFootDelta / ScaleY, -Foot.MaxPelvisDropM, 0.0f);
                    const f32 InterpAlpha = 1.0f - std::exp(-Foot.PelvisInterpSpeed * StepDeltaSec);
                    FootRun.PelvisHeightOffsetM =
                        glm::mix(FootRun.PelvisHeightOffsetM, TargetPelvisOffset, InterpAlpha);

                    FootRun.LeftFootTargetModel = core::Vec3{
                        LeftFootXz.x,
                        ((HitL ? LeftDeltaY : 0.0f) / ScaleY) + Foot.SoleHeightM,
                        LeftFootXz.z,
                    };
                    FootRun.RightFootTargetModel = core::Vec3{
                        RightFootXz.x,
                        ((HitR ? RightDeltaY : 0.0f) / ScaleY) + Foot.SoleHeightM,
                        RightFootXz.z,
                    };
                    FootRun.LeftFootNormalModel = LeftNormal;
                    FootRun.RightFootNormalModel = RightNormal;
                    FootRun.Active = true;
                    FootRun.Weight = glm::mix(FootRun.Weight, 1.0f, InterpAlpha);
                } else {
                    FootRun.Weight = 0.0f;
                    FootRun.PelvisHeightOffsetM = 0.0f;
                }
            } else {
                const f32 BlendOutRate = Foot.BlendOutSpeed;
                const f32 DecayAlpha = std::min(1.0f, StepDeltaSec * BlendOutRate);
                FootRun.Weight = glm::mix(FootRun.Weight, 0.0f, DecayAlpha);
                FootRun.PelvisHeightOffsetM = glm::mix(FootRun.PelvisHeightOffsetM, 0.0f, DecayAlpha);
                if (FootRun.Weight < 1e-3f) {
                    FootRun.Active = false;
                }
            }
        }
    );
}

// character.root_motion_handoff
void HandOffRootMotionToPhysics(RootMotionHandoffWorld& ActiveWorld) {
    if (ActiveWorld.GetResource<world::FixedTime>().IsPaused()) {
        return;  // Nothing moves; anim.prepare keeps the motion for the next tick that does.
    }
    ActiveWorld.Each<world::TransformComponent, anim::AnimatorComponent>(
        [&](world::EntityId Entity, world::TransformComponent& Transform, const anim::AnimatorComponent& /*Animator*/) {
            const auto* Run = ActiveWorld.TryGet<anim::AnimatorRuntimeComponent>(Entity);
            const anim::RootMotionDelta RootDelta = Run != nullptr ? Run->PendingRootMotion : anim::RootMotionDelta{};
            const auto* Character = ActiveWorld.TryGet<physics::CharacterControllerComponent>(Entity);
            if (RootDelta.TurnActive && Character != nullptr) {
                ActiveWorld.SendRequest(
                    physics::CharacterAnimationTurnRequest{
                        .Target = ActiveWorld.MakeRef(Entity),
                        .YawDeltaRad = RootDelta.TurnYawDeltaRad,
                    }
                );
            }
            if (!RootDelta.Active) {
                return;
            }
            const core::Vec3 WorldDelta = Transform.Rotation * (RootDelta.LocalTranslationDelta * Transform.Scale);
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
                    Transform.Rotation = glm::normalize(
                        glm::angleAxis(RootDelta.YawDeltaRad, core::Vec3{0.0f, 1.0f, 0.0f}) * Transform.Rotation
                    );
                }
                Transform.Position = Transform.Position.Translated(WorldDelta);
            }
        }
    );
}

// character.ragdoll_activation
void ActivateRequestedRagdolls(RagdollActivationSystemWorld& ActiveWorld) {
    if (ActiveWorld.GetResource<world::FixedTime>().IsPaused()) {
        return;  // The requests wait for the next tick that moves.
    }
    physics::PhysicsWorld& Physics = ActiveWorld.GetResource<physics::PhysicsWorld>();
    // In entity order (like every other physics pass), impulses of one entity summed.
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
        (void)Physics.ActivateRagdoll(ActiveWorld, Entity, Avatar, ModelMatrices, InheritedVelocity, ImpulseNs);
    }
}

// character.humanoid_post_physics. A paused tick steps no physics, so there is nothing new to hand over: a character
// physics never stepped would read as in the air, and probing the feet again from the IK-adjusted pose would move them.
void SyncPostPhysicsHumanoidState(HumanoidPostPhysicsWorld& ActiveWorld) {
    if (ActiveWorld.GetResource<world::FixedTime>().IsPaused()) {
        return;
    }
    PLANA_PROFILE_SCOPE("Character::SyncPostPhysicsHumanoidState");
    const physics::PhysicsWorld& Physics = ActiveWorld.GetResource<physics::PhysicsWorld>();
    WriteLocomotionInput(ActiveWorld, Physics);
    SendRagdollPoses(ActiveWorld, Physics);
    SolveFootPlacement(
        ActiveWorld,
        Physics,
        static_cast<f32>(ActiveWorld.GetResource<world::FixedTime>().DeltaSec),
        ActiveWorld.GetResource<world::DebugDrawParams>().HumanoidSkeleton
    );
}

}  // namespace

core::Result<void> AddCharacterSystems(world::SystemScheduler& Systems) {
    if (core::Result<void> Added = Systems.AddSystem(
            world::MakeSystem(
                {.Name = "character.root_motion_handoff", .Stage = world::SystemStage::PrePhysics},
                &HandOffRootMotionToPhysics
            )
        );
        !Added) {
        return Added;
    }
    if (core::Result<void> Added = Systems.AddSystem(
            world::MakeSystem(
                {.Name = "character.ragdoll_activation", .Stage = world::SystemStage::PrePhysics},
                &ActivateRequestedRagdolls
            )
        );
        !Added) {
        return Added;
    }
    if (core::Result<void> Added = Systems.AddSystem(
            world::MakeSystem(
                {.Name = "character.humanoid_post_physics", .Stage = world::SystemStage::PostPhysics},
                &SyncPostPhysicsHumanoidState,
                CharacterWrite
            )
        );
        !Added) {
        return Added;
    }
    return Systems.AddSystem(
        world::MakeSystem(
            {.Name = "character.locomotion_debug_draw", .Stage = world::SystemStage::Extract},
            &EmitLocomotionDebugDraw
        )
    );
}

}  // namespace plana::character

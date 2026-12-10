#include "HumanoidRuntimeBridge.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <span>
#include <string>
#include <utility>

#include "LookTuningServices.h"
#include "RuntimeWriteKey.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/anim/LocomotionAdjustment.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"

namespace plana::runtime {

namespace {

using RootMotionHandoffWorld = world::SystemWorld<
    world::Reads<anim::AnimatorComponent, anim::AnimatorRuntimeComponent, physics::CharacterControllerComponent>,
    world::Writes<world::TransformComponent>,
    world::Sends<physics::CharacterAnimationTurnRequest, physics::CharacterRootMotionRequest>>;

using RagdollActivationSystemWorld = world::SystemWorld<
    world::Reads<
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
        RenderTuningService>,
    world::Writes<anim::FootPlacementRuntimeComponent, world::DebugDrawBuffer>,
    world::Sends<anim::AnimationMovementRequest, anim::AnimationPostureRequest, anim::AnimationRagdollPoseRequest>>;

[[nodiscard]] std::string LookupExpectedSkeletonForMesh(
    const asset::AssetManager& Assets,
    std::string_view MeshLogicalPath
) {
    if (MeshLogicalPath.empty()) {
        return {};
    }
    if (const asset::CookedModelEntry* DirectModel = Assets.FindModelPrefab(MeshLogicalPath)) {
        if (!DirectModel->SkeletonLogicalPath.empty()) {
            return DirectModel->SkeletonLogicalPath;
        }
    }
    const usize Slash = MeshLogicalPath.rfind('/');
    if (Slash != std::string_view::npos && Slash > 0u) {
        const std::string_view Prefix = MeshLogicalPath.substr(0u, Slash);
        if (const asset::CookedModelEntry* ParentModel = Assets.FindModelPrefab(Prefix)) {
            for (const asset::CookedModelNodeDescription& Node : ParentModel->Nodes) {
                if (Node.MeshLogicalPath == MeshLogicalPath && !Node.SkeletonLogicalPath.empty()) {
                    return Node.SkeletonLogicalPath;
                }
            }
            if (!ParentModel->SkeletonLogicalPath.empty()) {
                return ParentModel->SkeletonLogicalPath;
            }
        }
    }
    return {};
}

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

// Posture and movement this tick sends to the animation, per entity (foot placement reads them before anim.prepare
// applies them).
struct CharacterMotion {
    anim::LocomotionAnimationState Posture = anim::LocomotionAnimationState::Grounded;
    f32 LocomotionSpeedMps = 0.0f;
};
using CharacterMotions = std::map<world::EntityId, CharacterMotion>;

[[nodiscard]] anim::LocomotionAnimationState RagdollPosture(const physics::RagdollRuntimeComponent& RagdollRun) {
    if (RagdollRun.IsPhysicsActive()) {
        return anim::LocomotionAnimationState::Ragdoll;
    }
    if (RagdollRun.IsRecovering()) {
        return (RagdollRun.State == physics::RagdollState::RecoveringFront) ? anim::LocomotionAnimationState::GetUpFront
                                                                            : anim::LocomotionAnimationState::GetUpBack;
    }
    return anim::LocomotionAnimationState::Grounded;
}

// Sends CharacterController movement and posture to the animation (AnimationMovementRequest, AnimationPostureRequest),
// and the ragdoll posture of NPCs without a CharacterController.
[[nodiscard]] CharacterMotions SendCharacterMotion(HumanoidPostPhysicsWorld& ActiveWorld, const physics::PhysicsWorld& Physics) {
    CharacterMotions Sent;
    ActiveWorld
        .Each<
            world::TransformComponent,
            physics::CharacterControllerComponent,
            physics::CharacterControllerRuntimeComponent,
            anim::AnimatorComponent>([&](world::EntityId Entity,
                                         const world::TransformComponent& Transform,
                                         const physics::CharacterControllerComponent& Character,
                                         const physics::CharacterControllerRuntimeComponent& CharacterRun,
                                         const anim::AnimatorComponent& /*Animator*/) {
            if (!Character.Enabled) {
                return;
            }
            anim::AnimationMovementRequest Movement{.Target = ActiveWorld.MakeRef(Entity)};
            const core::Vec3 LocalVelocity =
                glm::inverse(Transform.Rotation) * (CharacterRun.VelocityMps - CharacterRun.BlockedVelocityMps);
            Movement.LocalMoveVelocityMps = core::Vec2{LocalVelocity.x, LocalVelocity.z};
            Movement.LocomotionSpeedMps =
                std::min(CharacterRun.HorizontalSpeedMps, glm::length(Movement.LocalMoveVelocityMps));
            // No CharacterMoveInput: no intent, so LocalMoveInput stays zero.
            if (const auto* MoveIntent = ActiveWorld.TryGet<physics::CharacterMoveInputComponent>(Entity)) {
                const f32 ReferenceYaw = MoveIntent->ReferenceYawRad.Value;
                const core::Vec3 Intent = core::YawRight(ReferenceYaw) * MoveIntent->MoveInput.x +
                    core::YawForward(ReferenceYaw) * MoveIntent->MoveInput.y;
                const core::Vec3 LocalIntent = glm::inverse(Transform.Rotation) * Intent;
                Movement.LocalMoveInput = core::Vec2{LocalIntent.x, LocalIntent.z};
            }
            Movement.LocalMoveLimits =
                physics::GroundMoveLimitsOf(Physics.GetCharacterTuning().GetProfile(Character.TuningProfile));
            Movement.Crouching = CharacterRun.State == physics::CharacterMovementState::Crouching;

            const auto* RagdollRun = ActiveWorld.TryGet<physics::RagdollRuntimeComponent>(Entity);
            anim::LocomotionAnimationState Posture = anim::LocomotionAnimationState::Grounded;
            if (CharacterRun.State == physics::CharacterMovementState::Ragdoll ||
                (RagdollRun != nullptr && RagdollRun->IsPhysicsActive())) {
                Posture = anim::LocomotionAnimationState::Ragdoll;
            } else if (
                CharacterRun.State == physics::CharacterMovementState::RecoveringFromRagdoll ||
                (RagdollRun != nullptr && RagdollRun->IsRecovering())
            ) {
                Posture = (RagdollRun != nullptr && RagdollRun->State == physics::RagdollState::RecoveringFront)
                    ? anim::LocomotionAnimationState::GetUpFront
                    : anim::LocomotionAnimationState::GetUpBack;
            } else if (
                !ActiveWorld.Has<physics::CharacterExternalControlComponent>(Entity) &&
                CharacterRun.State != physics::CharacterMovementState::ExternalControl &&
                // The push-off before a delayed jump plays as part of the jump clip.
                (CharacterRun.JumpTakeoffTimerSec > 0.0f || !LooksGrounded(Physics, Entity, Transform, CharacterRun))
            ) {
                Posture = anim::LocomotionAnimationState::Jumping;
            }
            // Otherwise on the ground, or moved by game code (ExternalControl): the Animator's CustomStateName
            // and actions decide what plays.
            Sent[Entity] = CharacterMotion{.Posture = Posture, .LocomotionSpeedMps = Movement.LocomotionSpeedMps};
            ActiveWorld.SendRequest(Movement);
            ActiveWorld.SendRequest(
                anim::AnimationPostureRequest{.Target = ActiveWorld.MakeRef(Entity), .Posture = Posture}
            );
        });

    // Ragdoll posture of NPCs without a CharacterController.
    ActiveWorld
        .Each<physics::RagdollRuntimeComponent>([&](world::EntityId Entity,
                                                    const physics::RagdollRuntimeComponent& RagdollRun) {
            if (ActiveWorld.Has<physics::CharacterControllerComponent>(Entity)) {
                return;
            }
            const anim::LocomotionAnimationState Posture = RagdollPosture(RagdollRun);
            const auto* Run = ActiveWorld.TryGet<anim::AnimatorRuntimeComponent>(Entity);
            Sent[Entity] = CharacterMotion{
                .Posture = Posture,
                .LocomotionSpeedMps = Run != nullptr ? Run->LocomotionSpeedMps : 0.0f,
            };
            ActiveWorld.SendRequest(
                anim::AnimationPostureRequest{.Target = ActiveWorld.MakeRef(Entity), .Posture = Posture}
            );
        });
    return Sent;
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
    const CharacterMotions& Motions,
    f32 StepDeltaSec,
    bool DrawHumanoidDebug
) {
    const u32 IkGroundMask =
        physics::LayerBit(physics::PhysicsLayer::StaticWorld) | physics::LayerBit(physics::PhysicsLayer::DynamicProp);
    world::DebugDrawBuffer& Debug = ActiveWorld.GetResource<world::DebugDrawBuffer>();

    ActiveWorld.MatchRuntimeComponents<anim::FootPlacementRuntimeComponent>();
    ActiveWorld
        .Each<world::TransformComponent, anim::FootPlacementComponent>([&](world::EntityId Entity,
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
            // Zero dt (paused tick): keep last tick's foot targets. Re-probing from the already IK-adjusted pose
            // would move the targets and the legs on every paused frame.
            if (!(StepDeltaSec > 0.0f)) {
                return;
            }
            const auto* CharacterRun = ActiveWorld.TryGet<physics::CharacterControllerRuntimeComponent>(Entity);
            const auto* RagdollRun = ActiveWorld.TryGet<physics::RagdollRuntimeComponent>(Entity);
            const bool InRagdoll =
                (RagdollRun != nullptr && (RagdollRun->IsPhysicsActive() || RagdollRun->IsRecovering())) ||
                (CharacterRun != nullptr &&
                 (CharacterRun->State == physics::CharacterMovementState::Ragdoll ||
                  CharacterRun->State == physics::CharacterMovementState::RecoveringFromRagdoll));

            const bool ExternallyControlled = ActiveWorld.Has<physics::CharacterExternalControlComponent>(Entity) ||
                (CharacterRun != nullptr && CharacterRun->State == physics::CharacterMovementState::ExternalControl);
            // This tick's posture and speed (sent to anim.prepare, which has not applied them yet).
            const auto Motion = Motions.find(Entity);
            const anim::LocomotionAnimationState Posture =
                Motion != Motions.end() ? Motion->second.Posture : Run->LocomotionState;
            const f32 LocomotionSpeedMps =
                Motion != Motions.end() ? Motion->second.LocomotionSpeedMps : Run->LocomotionSpeedMps;
            const f32 MaxIkSpeed = Foot.MaxSpeedMps;
            const bool GroundedEligible = Foot.Enabled && !InRagdoll &&
                ((CharacterRun != nullptr)
                     ? (LooksGrounded(Physics, Entity, Transform, *CharacterRun) && !ExternallyControlled)
                     : (Posture == anim::LocomotionAnimationState::Grounded)) &&
                LocomotionSpeedMps < MaxIkSpeed;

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
                const core::Vec3 TravelMps = (CharacterRun != nullptr)
                    ? glm::inverse(Transform.Rotation) * (CharacterRun->VelocityMps - CharacterRun->BlockedVelocityMps)
                    : core::Vec3{0.0f};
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
                    const f32 InterpAlpha = (StepDeltaSec > 0.0f)
                        ? (1.0f - std::exp(-Foot.PelvisInterpSpeed * StepDeltaSec))
                        : 0.0f;  // Zero dt (paused tick): hold, never snap to the target.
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
                const f32 DecayAlpha = (StepDeltaSec > 0.0f) ? std::min(1.0f, StepDeltaSec * BlendOutRate) : 0.0f;
                FootRun.Weight = glm::mix(FootRun.Weight, 0.0f, DecayAlpha);
                FootRun.PelvisHeightOffsetM = glm::mix(FootRun.PelvisHeightOffsetM, 0.0f, DecayAlpha);
                if (FootRun.Weight < 1e-3f) {
                    FootRun.Active = false;
                }
            }
        });
}

}  // namespace

bool IsPartMeshCompatibleWithSkeleton(
    const asset::AssetManager& Assets,
    std::string_view PartMeshLogicalPath,
    std::string_view OwnerSkeletonLogicalPath
) {
    if (PartMeshLogicalPath.empty() || OwnerSkeletonLogicalPath.empty()) {
        return true;
    }
    const std::string PartSkeletonKey = LookupExpectedSkeletonForMesh(Assets, PartMeshLogicalPath);
    if (PartSkeletonKey.empty()) {
        return true;
    }
    const std::string PartSkeletonCooked = Assets.ResolveCookedPath(PartSkeletonKey);
    const std::string OwnerSkeletonCooked = Assets.ResolveCookedPath(OwnerSkeletonLogicalPath);
    if (PartSkeletonCooked.empty() || OwnerSkeletonCooked.empty()) {
        return true;
    }
    return PartSkeletonCooked == OwnerSkeletonCooked;
}

namespace {

// runtime.root_motion_handoff
void HandOffRootMotionToPhysics(RootMotionHandoffWorld& ActiveWorld) {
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

// runtime.ragdoll_activation
void ActivateRequestedRagdolls(RagdollActivationSystemWorld& ActiveWorld) {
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

// runtime.humanoid_post_physics
void SyncPostPhysicsHumanoidState(HumanoidPostPhysicsWorld& ActiveWorld) {
    PLANA_PROFILE_SCOPE("Runtime::SyncPostPhysicsHumanoidState");
    const physics::PhysicsWorld& Physics = ActiveWorld.GetResource<physics::PhysicsWorld>();
    const CharacterMotions Motions = SendCharacterMotion(ActiveWorld, Physics);
    SendRagdollPoses(ActiveWorld, Physics);
    SolveFootPlacement(
        ActiveWorld,
        Physics,
        Motions,
        static_cast<f32>(ActiveWorld.GetResource<world::FixedTime>().DeltaSec),
        ActiveWorld.GetResource<RenderTuningService>().Store->GetParams().DrawHumanoidSkeleton
    );
}

}  // namespace

bool AddHumanoidSystems(world::SystemScheduler& Systems, std::string& OutError) {
    return Systems.AddSystem(
               world::MakeSystem(
                   {.Name = "runtime.root_motion_handoff", .Stage = world::SystemStage::PrePhysics},
                   &HandOffRootMotionToPhysics
               ),
               OutError
           ) &&
        Systems.AddSystem(
            world::MakeSystem(
                {.Name = "runtime.ragdoll_activation", .Stage = world::SystemStage::PrePhysics},
                &ActivateRequestedRagdolls
            ),
            OutError
        ) &&
        Systems.AddSystem(
            world::MakeSystem(
                {.Name = "runtime.humanoid_post_physics", .Stage = world::SystemStage::PostPhysics},
                &SyncPostPhysicsHumanoidState,
                RuntimeWrite
            ),
            OutError
        );
}

void EmitHumanoidSkeletonDebugDraw(world::World& ActiveWorld, asset::AssetManager& Assets) {
    world::DebugDrawBuffer& Debug = ActiveWorld.GetDebugDraw();
    ActiveWorld.Each<world::GlobalTransformComponent, anim::SkinnedMeshComponent>(
        [&](world::EntityId Entity,
            const world::GlobalTransformComponent& Transform,
            const anim::SkinnedMeshComponent& SkeletonComponent) {
            if (!ActiveWorld.IsVisible(Entity)) {
                return;
            }
            const auto ModelMatrices = anim::FindModelSpaceMatrices(ActiveWorld, Entity);
            if (ModelMatrices.empty()) {
                return;
            }
            const asset::SkeletonLease SkeletonLease = Assets.LoadSkeletonSync(SkeletonComponent.SkeletonAssetPath);
            const asset::SkeletonAssetPtr SkeletonPtr = Assets.GetSkeleton(SkeletonLease);
            if (SkeletonPtr == nullptr) {
                return;
            }
            for (usize JIndex = 0; JIndex < std::min(ModelMatrices.size(), SkeletonPtr->Joints.size()); ++JIndex) {
                const core::Mat4& JMat = ModelMatrices[JIndex];
                const core::Vec3 LocalPosition = core::Vec3{JMat[3].x, JMat[3].y, JMat[3].z} * Transform.Scale;
                const core::WorldPosition64 JointWorld =
                    Transform.Position.Translated(Transform.Rotation * LocalPosition);
                Debug.AddWireSphere(JointWorld, 0.022f, core::Vec4{0.20f, 0.95f, 1.0f, 1.0f}, 6, false, 1);
                const i32 ParentIndex = SkeletonPtr->Joints[JIndex].ParentIndex;
                if (ParentIndex >= 0 && std::cmp_less(ParentIndex, ModelMatrices.size())) {
                    const core::Mat4& PMat = ModelMatrices[static_cast<usize>(ParentIndex)];
                    const core::Vec3 ParentLocalPosition =
                        core::Vec3{PMat[3].x, PMat[3].y, PMat[3].z} * Transform.Scale;
                    const core::WorldPosition64 ParentWorld =
                        Transform.Position.Translated(Transform.Rotation * ParentLocalPosition);
                    Debug.AddLine(ParentWorld, JointWorld, core::Vec4{0.95f, 0.85f, 0.25f, 1.0f}, false, 1);
                }
            }

            if (const asset::HumanoidAvatarData* Avatar = anim::FindEntityAvatar(ActiveWorld, Entity)) {
                for (const asset::BoneSocketDescription& Socket : Avatar->Sockets) {
                    const i32 SocketJoint =
                        (Socket.JointIndex >= 0) ? Socket.JointIndex : Avatar->FindJointIndex(Socket.ParentBone);
                    if (SocketJoint >= 0 && std::cmp_less(SocketJoint, ModelMatrices.size())) {
                        const core::Mat4& BMat = ModelMatrices[static_cast<usize>(SocketJoint)];
                        const core::Vec4 SocketModel = BMat * core::Vec4{Socket.LocalOffset, 1.0f};
                        const core::WorldPosition64 SocketWorld = Transform.Position.Translated(
                            Transform.Rotation *
                            (core::Vec3{SocketModel.x, SocketModel.y, SocketModel.z} * Transform.Scale)
                        );
                        Debug.AddWireSphere(SocketWorld, 0.04f, core::Vec4{1.0f, 0.30f, 0.85f, 1.0f}, 8, false, 1);
                    }
                }
            }

            // Also visualize active Foot Placement IK targets & ground normals!
            if (const auto* FootComponent = ActiveWorld.TryGet<anim::FootPlacementRuntimeComponent>(Entity);
                FootComponent != nullptr && FootComponent->Active && FootComponent->Weight > 1e-3f) {
                const auto DrawFootTarget = [&](const core::Vec3& TargetModel, const core::Vec3& NormalModel) {
                    const core::WorldPosition64 TargetWorld =
                        Transform.Position.Translated(Transform.Rotation * (TargetModel * Transform.Scale));
                    const core::Vec3 WorldNormal = Transform.Rotation * NormalModel;
                    Debug.AddWireSphere(TargetWorld, 0.035f, core::Vec4{0.15f, 1.0f, 0.45f, 1.0f}, 8, false, 1);
                    Debug.AddLine(
                        TargetWorld,
                        TargetWorld.Translated(WorldNormal * 0.22f),
                        core::Vec4{0.35f, 1.0f, 0.65f, 1.0f},
                        false,
                        1
                    );
                };
                DrawFootTarget(FootComponent->LeftFootTargetModel, FootComponent->LeftFootNormalModel);
                DrawFootTarget(FootComponent->RightFootTargetModel, FootComponent->RightFootNormalModel);
            }
        }
    );
}

void EmitLocomotionDebugDraw(world::World& ActiveWorld) {
    // Lines float this far above the capsule's base so the floor does not hide them; the arrow is this long at a full
    // stick, its head this long.
    constexpr f64 AboveFloorM = 0.03;
    constexpr f32 InputArrowM = 1.0f;
    constexpr f32 ArrowHeadM = 0.15f;
    constexpr f32 DotRadiusM = 0.05f;
    const core::Vec4 InputColor{0.25f, 0.55f, 1.0f, 1.0f};
    const core::Vec4 PredictedColor{0.25f, 0.95f, 0.35f, 1.0f};
    const core::Vec4 PlayingColor{1.0f, 0.6f, 0.15f, 1.0f};
    const core::Vec4 BodyColor{1.0f, 1.0f, 1.0f, 1.0f};
    const core::Vec4 PinnedColor{1.0f, 0.2f, 0.2f, 1.0f};
    const core::Vec4 TargetColor{1.0f, 0.95f, 0.2f, 1.0f};
    world::DebugDrawBuffer& Debug = ActiveWorld.GetDebugDraw();
    std::as_const(ActiveWorld)
        .Each<world::GlobalTransformComponent, anim::AnimatorRuntimeComponent>(
            [&](world::EntityId Entity,
                const world::GlobalTransformComponent& Transform,
                const anim::AnimatorRuntimeComponent& Run) {
                if (!ActiveWorld.IsVisible(Entity)) {
                    return;
                }
                const f64 FloorY = Transform.Position.Y + AboveFloorM;
                const auto OnFloor = [FloorY](core::Vec2 PointM) {
                    return core::WorldPosition64{PointM.x, FloorY, PointM.y};
                };
                const core::Vec2 CapsuleM{
                    static_cast<f32>(Transform.Position.X),
                    static_cast<f32>(Transform.Position.Z),
                };
                if (const auto* MoveIntent = ActiveWorld.TryGet<physics::CharacterMoveInputComponent>(Entity);
                    MoveIntent != nullptr && glm::length(MoveIntent->MoveInput) > 1e-3f) {
                    const f32 ReferenceYaw = MoveIntent->ReferenceYawRad.Value;
                    const core::Vec3 Intent = core::YawRight(ReferenceYaw) * MoveIntent->MoveInput.x +
                        core::YawForward(ReferenceYaw) * MoveIntent->MoveInput.y;
                    const core::Vec2 TipM = CapsuleM + core::Vec2{Intent.x, Intent.z} * InputArrowM;
                    Debug.AddLine(OnFloor(CapsuleM), OnFloor(TipM), InputColor, false);
                    const core::Vec2 Back = -glm::normalize(core::Vec2{Intent.x, Intent.z}) * ArrowHeadM;
                    const core::Vec2 Side{-Back.y * 0.5f, Back.x * 0.5f};
                    Debug.AddLine(OnFloor(TipM), OnFloor(TipM + Back + Side), InputColor, false);
                    Debug.AddLine(OnFloor(TipM), OnFloor(TipM + Back - Side), InputColor, false);
                }
                const anim::MotionMatchingState& Motion = Run.MotionMatching;
                if (Run.Trajectory.Predicted && Motion.Active) {
                    const core::Vec2 ShownM = Motion.HasRootFollow ? CapsuleM + Motion.RootOffsetM : CapsuleM;
                    core::Vec2 PredictedFrom = CapsuleM;
                    core::Vec2 PlayingFrom = ShownM;
                    for (usize Point = 0; Point < anim::MotionTrajectoryTimesSec.size(); ++Point) {
                        Debug.AddLine(
                            OnFloor(PredictedFrom),
                            OnFloor(Motion.PredictedPathWorldM[Point]),
                            PredictedColor,
                            false
                        );
                        Debug.AddLine(
                            OnFloor(PlayingFrom),
                            OnFloor(Motion.PlayingPathWorldM[Point]),
                            PlayingColor,
                            false
                        );
                        PredictedFrom = Motion.PredictedPathWorldM[Point];
                        PlayingFrom = Motion.PlayingPathWorldM[Point];
                    }
                    Debug.AddLine(OnFloor(CapsuleM), OnFloor(ShownM), BodyColor, false);
                }
                for (const anim::FootLockFootState* Foot : {&Run.Locomotion.LeftFoot, &Run.Locomotion.RightFoot}) {
                    if (Foot->Locked) {
                        Debug.AddWireSphere(Foot->LockWorld, DotRadiusM, PinnedColor, 8, false);
                    }
                }
                if (const auto* Feet = ActiveWorld.TryGet<anim::FootPlacementRuntimeComponent>(Entity);
                    Feet != nullptr && Feet->Active && Feet->Weight > 0.0f) {
                    for (const core::Vec3& TargetModel : {Feet->LeftFootTargetModel, Feet->RightFootTargetModel}) {
                        const core::WorldPosition64 TargetWorld =
                            Transform.Position.Translated(Transform.Rotation * (TargetModel * Transform.Scale));
                        Debug.AddWireSphere(TargetWorld, DotRadiusM * 0.6f, TargetColor, 6, false);
                    }
                }
            }
        );
}

}  // namespace plana::runtime

#include "HumanoidRuntimeBridge.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <string>

#include "plana/anim/AnimComponents.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"

namespace plana::runtime {

namespace {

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
            for (const asset::CookedModelNodeDesc& Node : ParentModel->Nodes) {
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
    const std::string PartSkelCooked = Assets.ResolveCookedPath(PartSkeletonKey);
    const std::string OwnerSkelCooked = Assets.ResolveCookedPath(OwnerSkeletonLogicalPath);
    if (PartSkelCooked.empty() || OwnerSkelCooked.empty()) {
        return true;
    }
    return PartSkelCooked == OwnerSkelCooked;
}

void HandOffRootMotionToPhysics(world::World& ActiveWorld) {
    ActiveWorld.EachDeterministic<world::TransformComponent, anim::AnimatorComponent>(
        [&](world::EntityId Ent, world::TransformComponent& Transform, const anim::AnimatorComponent& /*Animator*/) {
            const anim::RootMotionDelta RootDelta = anim::AnimationSystem::ConsumeRootMotionDelta(ActiveWorld, Ent);
            if (!RootDelta.Active) {
                return;
            }
            const core::Vec3 WorldDelta = Transform.Rotation * (RootDelta.LocalTranslationDelta * Transform.Scale);
            if (auto* Char = ActiveWorld.TryGet<physics::CharacterControllerComponent>(Ent);
                Char != nullptr && Char->Enabled) {
                Char->HasPendingRootMotion = true;
                Char->PendingRootMotionWorldDelta += WorldDelta;
                Char->PendingRootMotionYawDeltaRad += RootDelta.YawDeltaRad;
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

void ActivateRequestedRagdolls(
    world::World& ActiveWorld,
    physics::PhysicsWorld& Physics,
    const anim::AnimationSystem& Anim
) {
    ActiveWorld.EachDeterministic<world::TransformComponent, physics::RagdollComponent>(
        [&](world::EntityId Ent, const world::TransformComponent& /*Transform*/, physics::RagdollComponent& Rag) {
            if (!Rag.Enabled || Rag.IsPhysicsActive() || !Rag.TriggerRequested) {
                return;
            }
            core::Vec3 InheritedVel{0.0f, 0.0f, 0.0f};
            if (const auto* Char = ActiveWorld.TryGet<physics::CharacterControllerComponent>(Ent)) {
                InheritedVel = Char->Velocity;
            }
            const core::Vec3 ImpulseNs = Rag.PendingImpulseNs;
            Rag.TriggerRequested = false;
            Rag.PendingImpulseNs = core::Vec3{0.0f, 0.0f, 0.0f};
            const asset::HumanoidAvatarData* Avatar = Anim.FindEntityAvatar(Ent);
            const auto ModelMats = Anim.FindModelSpaceMatrices(Ent);
            (void)Physics.ActivateRagdoll(ActiveWorld, Ent, Avatar, ModelMats, InheritedVel, ImpulseNs);
        }
    );
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
void SyncPostPhysicsHumanoidState(
    world::World& ActiveWorld,
    physics::PhysicsWorld& Physics,
    anim::AnimationSystem& Anim,
    asset::AssetManager& Assets,
    f32 StepDtSeconds,
    bool WaitForAssets,
    bool DrawHumanoidDebug
) {
    PLANA_PROFILE_SCOPE("Runtime::SyncPostPhysicsHumanoidState");
    // 1) Sync CharacterController state & local planar velocity into AnimatorComponent.
    ActiveWorld.EachDeterministic<
        world::TransformComponent,
        physics::CharacterControllerComponent,
        anim::AnimatorComponent>([&](world::EntityId Ent,
                                     const world::TransformComponent& Transform,
                                     const physics::CharacterControllerComponent& Char,
                                     anim::AnimatorComponent& Animator) {
        if (!Char.Enabled) {
            return;
        }
        const core::Vec3 LocalVel = glm::inverse(Transform.Rotation) * Char.Velocity;
        Animator.LocalMoveVelocity = core::Vec2{LocalVel.x, LocalVel.z};
        Animator.LocomotionSpeedMps = Char.HorizontalSpeedMps;

        const auto* Rag = ActiveWorld.TryGet<physics::RagdollComponent>(Ent);
        if (Char.State == physics::CharacterMovementState::Ragdoll || (Rag != nullptr && Rag->IsPhysicsActive())) {
            Animator.LocomotionState = anim::LocomotionAnimState::Ragdoll;
        } else if (
            Char.State == physics::CharacterMovementState::RecoveringFromRagdoll ||
            (Rag != nullptr && Rag->IsRecovering())
        ) {
            Animator.LocomotionState = (Rag != nullptr && Rag->State == physics::RagdollState::RecoveringFront)
                ? anim::LocomotionAnimState::GetUpFront
                : anim::LocomotionAnimState::GetUpBack;
        } else if (Char.ExternalControlActive || Char.State == physics::CharacterMovementState::ExternalControl) {
            // External gameplay owns Animator state while CharacterVirtual is suspended.
        } else if (!Char.IsGrounded) {
            Animator.LocomotionState = anim::LocomotionAnimState::Jumping;
        } else if (Animator.LocomotionState != anim::LocomotionAnimState::CustomState) {
            Animator.LocomotionState = anim::LocomotionAnimState::Grounded;
        }
    });

    // Sync RagdollComponent -> AnimatorComponent for NPCs without CharacterController.
    ActiveWorld.EachDeterministic<physics::RagdollComponent, anim::AnimatorComponent>(
        [&](world::EntityId Ent, const physics::RagdollComponent& Rag, anim::AnimatorComponent& Animator) {
            if (ActiveWorld.TryGet<physics::CharacterControllerComponent>(Ent) != nullptr) {
                return;
            }
            if (Rag.IsPhysicsActive()) {
                Animator.LocomotionState = anim::LocomotionAnimState::Ragdoll;
            } else if (Rag.IsRecovering()) {
                Animator.LocomotionState = (Rag.State == physics::RagdollState::RecoveringFront)
                    ? anim::LocomotionAnimState::GetUpFront
                    : anim::LocomotionAnimState::GetUpBack;
            } else if (
                Animator.LocomotionState == anim::LocomotionAnimState::Ragdoll ||
                Animator.LocomotionState == anim::LocomotionAnimState::GetUpFront ||
                Animator.LocomotionState == anim::LocomotionAnimState::GetUpBack
            ) {
                Animator.LocomotionState = anim::LocomotionAnimState::Grounded;
            }
        }
    );

    // 2) Transfer active Jolt Ragdoll world limb poses onto evaluated skeletons.
    ActiveWorld.EachDeterministic<physics::RagdollComponent>([&](world::EntityId Ent,
                                                                 const physics::RagdollComponent& Rag) {
        if (!Rag.Enabled || !Rag.IsPhysicsActive()) {
            return;
        }
        const auto LimbPoses = Physics.FindRagdollLimbPoses(Ent);
        if (LimbPoses.empty()) {
            return;
        }
        const asset::HumanoidAvatarData* Avatar = Anim.FindEntityAvatar(Ent);
        std::array<anim::RagdollLimbWorldPose, physics::RagdollLimbCount> Converted{};
        usize ValidCount = 0;
        for (const physics::RagdollLimbPose& Src : LimbPoses) {
            if (ValidCount >= Converted.size()) {
                break;
            }
            i32 JointIdx = Src.SkeletonJointIndex;
            if (JointIdx < 0 && Avatar != nullptr) {
                JointIdx = Avatar->FindJointIndex(Src.Bone);
                if (JointIdx < 0 && Src.Bone == asset::HumanoidBoneId::Chest) {
                    JointIdx = Avatar->FindJointIndex(asset::HumanoidBoneId::Spine);
                }
            }
            Converted[ValidCount++] = anim::RagdollLimbWorldPose{
                .JointIndex = JointIdx,
                .WorldPosition = Src.WorldPosition,
                .WorldRotation = Src.WorldRotation,
            };
        }
        Anim.ApplyRagdollWorldPoses(
            ActiveWorld,
            Assets,
            Ent,
            std::span<const anim::RagdollLimbWorldPose>(Converted.data(), ValidCount),
            WaitForAssets
        );
    });

    // 3) Solve physics-raycast foot placement: FootPlacementComponent settings in, its telemetry block out.
    const u32 IkGroundMask = physics::LayerBit(physics::PhysicsLayer::StaticWorld) |
        physics::LayerBit(physics::PhysicsLayer::DynamicProp) |
        physics::LayerBit(physics::PhysicsLayer::VehicleChassis);
    world::DebugDrawBuffer& Dbg = ActiveWorld.GetDebugDraw();

    ActiveWorld.EachDeterministic<world::TransformComponent, anim::FootPlacementComponent>(
        [&](world::EntityId Ent, const world::TransformComponent& Transform, anim::FootPlacementComponent& Foot) {
            const auto* Animator = ActiveWorld.TryGet<anim::AnimatorComponent>(Ent);
            if (Animator == nullptr) {
                return;
            }
            // Zero dt (paused tick): keep last tick's foot targets. Re-probing from the already IK-adjusted pose
            // would move the targets and the legs on every paused frame.
            if (!(StepDtSeconds > 0.0f)) {
                return;
            }
            const auto* Char = ActiveWorld.TryGet<physics::CharacterControllerComponent>(Ent);
            const auto* Rag = ActiveWorld.TryGet<physics::RagdollComponent>(Ent);
            const bool InRagdoll = (Rag != nullptr && (Rag->IsPhysicsActive() || Rag->IsRecovering())) ||
                (Char != nullptr &&
                 (Char->State == physics::CharacterMovementState::Ragdoll ||
                  Char->State == physics::CharacterMovementState::RecoveringFromRagdoll));

            const bool ExternallyControlled = (Char != nullptr) &&
                (Char->ExternalControlActive || Char->State == physics::CharacterMovementState::ExternalControl);
            const f32 MaxIkSpeed = std::max(0.5f, Foot.MaxSpeedMps);
            const bool GroundedEligible = Foot.Enabled && !InRagdoll &&
                ((Char != nullptr) ? (Char->IsGrounded && !ExternallyControlled)
                                   : (Animator->LocomotionState == anim::LocomotionAnimState::Grounded)) &&
                Animator->LocomotionSpeedMps < MaxIkSpeed;

            if (GroundedEligible) {
                const asset::HumanoidAvatarData* Avatar = Anim.FindEntityAvatar(Ent);
                const auto ModelMats = Anim.FindModelSpaceMatrices(Ent);
                core::Vec3 LeftFootXz{0.10f, 0.0f, 0.0f};
                core::Vec3 RightFootXz{-0.10f, 0.0f, 0.0f};
                if (Avatar != nullptr && !ModelMats.empty()) {
                    const i32 LIdx = Avatar->FindJointIndex(asset::HumanoidBoneId::LeftFoot);
                    const i32 RIdx = Avatar->FindJointIndex(asset::HumanoidBoneId::RightFoot);
                    if (LIdx >= 0 && std::cmp_less(LIdx, ModelMats.size())) {
                        const core::Mat4& Lm = ModelMats[static_cast<usize>(LIdx)];
                        LeftFootXz = core::Vec3{Lm[3].x, 0.0f, Lm[3].z};
                    }
                    if (RIdx >= 0 && std::cmp_less(RIdx, ModelMats.size())) {
                        const core::Mat4& Rm = ModelMats[static_cast<usize>(RIdx)];
                        RightFootXz = core::Vec3{Rm[3].x, 0.0f, Rm[3].z};
                    }
                }

                const f32 ScaleY = std::max(0.01f, std::abs(Transform.Scale.y));
                const f32 UpMargin = std::max(0.10f, Foot.RayUpMarginM);
                const f32 DownMargin = std::max(0.10f, Foot.RayDownMarginM);

                const auto ProbeFoot =
                    [&](const core::Vec3& FootModelXz, f32& OutDeltaY, core::Vec3& OutModelNormal) -> bool {
                    const core::WorldPos64 BaseWorld =
                        Transform.Position.Translated(Transform.Rotation * (FootModelXz * Transform.Scale));
                    physics::RaycastQuery Ray{};
                    Ray.Origin = BaseWorld.Translated(core::Vec3{0.0f, UpMargin, 0.0f});
                    Ray.Direction = core::Vec3{0.0f, -1.0f, 0.0f};
                    Ray.MaxDistance = static_cast<f64>(UpMargin + DownMargin);
                    Ray.LayerMask = IkGroundMask;
                    Ray.IgnoreEntity1 = Ent;
                    const physics::RaycastHit Hit = Physics.RaycastClosest(Ray);
                    if (DrawHumanoidDebug) {
                        const core::WorldPos64 RayEnd = Hit.Hit
                            ? Hit.Position
                            : Ray.Origin.Translated(core::Vec3{0.0f, -(UpMargin + DownMargin), 0.0f});
                        const core::Vec4 RayColor =
                            Hit.Hit ? core::Vec4{0.25f, 1.0f, 0.45f, 1.0f} : core::Vec4{1.0f, 0.30f, 0.25f, 1.0f};
                        Dbg.AddLine(Ray.Origin, RayEnd, RayColor, false, 1);
                    }
                    if (!Hit.Hit) {
                        OutDeltaY = 0.0f;
                        OutModelNormal = core::Vec3{0.0f, 1.0f, 0.0f};
                        return false;
                    }
                    OutDeltaY = static_cast<f32>(Hit.Position.Y - Transform.Position.Y);
                    const core::Vec3 LocalNormal = glm::inverse(Transform.Rotation) * Hit.Normal;
                    const f32 NLen = glm::length(LocalNormal);
                    OutModelNormal = (NLen > 1e-4f) ? (LocalNormal / NLen) : core::Vec3{0.0f, 1.0f, 0.0f};
                    return true;
                };

                f32 LeftDeltaY = 0.0f;
                f32 RightDeltaY = 0.0f;
                core::Vec3 LeftNormal{0.0f, 1.0f, 0.0f};
                core::Vec3 RightNormal{0.0f, 1.0f, 0.0f};
                const bool HitL = ProbeFoot(LeftFootXz, LeftDeltaY, LeftNormal);
                const bool HitR = ProbeFoot(RightFootXz, RightDeltaY, RightNormal);

                if (HitL || HitR) {
                    const f32 LowestFootDelta = std::min({0.0f, HitL ? LeftDeltaY : 0.0f, HitR ? RightDeltaY : 0.0f});
                    const f32 TargetPelvisOffset =
                        std::clamp(LowestFootDelta / ScaleY, -std::max(0.0f, Foot.MaxPelvisDropM), 0.0f);
                    const f32 InterpAlpha = (StepDtSeconds > 0.0f)
                        ? (1.0f - std::exp(-std::max(1.0f, Foot.PelvisInterpSpeed) * StepDtSeconds))
                        : 0.0f;  // Zero dt (paused tick): hold, never snap to the target.
                    Foot.PelvisHeightOffsetM = glm::mix(Foot.PelvisHeightOffsetM, TargetPelvisOffset, InterpAlpha);

                    const f32 StrideSpan = std::max(0.10f, Foot.StrideSpeedRangeMps);
                    const f32 StrideSpeedFactor =
                        std::clamp((Animator->LocomotionSpeedMps - Foot.StrideStartSpeedMps) / StrideSpan, 0.0f, 1.0f);
                    const f32 WeightDrop = std::clamp(Foot.StrideWeightDrop, 0.0f, 1.0f);

                    Foot.LeftFootTargetModel = core::Vec3{
                        LeftFootXz.x,
                        ((HitL ? LeftDeltaY : 0.0f) / ScaleY) + Foot.SoleHeightM,
                        LeftFootXz.z,
                    };
                    Foot.RightFootTargetModel = core::Vec3{
                        RightFootXz.x,
                        ((HitR ? RightDeltaY : 0.0f) / ScaleY) + Foot.SoleHeightM,
                        RightFootXz.z,
                    };
                    Foot.LeftFootNormalModel = LeftNormal;
                    Foot.RightFootNormalModel = RightNormal;
                    Foot.Active = true;
                    Foot.Weight = glm::mix(Foot.Weight, 1.0f - WeightDrop * StrideSpeedFactor, InterpAlpha);
                } else {
                    Foot.Weight = 0.0f;
                    Foot.PelvisHeightOffsetM = 0.0f;
                }
            } else {
                const f32 BlendOutRate = std::max(0.5f, Foot.BlendOutSpeed);
                const f32 DecayAlpha = (StepDtSeconds > 0.0f) ? std::min(1.0f, StepDtSeconds * BlendOutRate) : 0.0f;
                Foot.Weight = glm::mix(Foot.Weight, 0.0f, DecayAlpha);
                Foot.PelvisHeightOffsetM = glm::mix(Foot.PelvisHeightOffsetM, 0.0f, DecayAlpha);
                if (Foot.Weight < 1e-3f) {
                    Foot.Active = false;
                }
            }
        }
    );
}

void EmitHumanoidSkeletonDebugDraw(
    world::World& ActiveWorld,
    const anim::AnimationSystem& Anim,
    asset::AssetManager& Assets
) {
    world::DebugDrawBuffer& Dbg = ActiveWorld.GetDebugDraw();
    ActiveWorld.EachDeterministic<world::TransformComponent, anim::SkeletalMeshComponent>(
        [&](world::EntityId Ent,
            const world::TransformComponent& Transform,
            const anim::SkeletalMeshComponent& SkelComp) {
            if (!SkelComp.Visible) {
                return;
            }
            const auto ModelMats = Anim.FindModelSpaceMatrices(Ent);
            if (ModelMats.empty()) {
                return;
            }
            const asset::SkeletonAssetHandle SkelHandle = Assets.LoadSkeletonSync(SkelComp.SkeletonAssetPath);
            const asset::SkeletonAssetPtr SkelPtr = Assets.GetSkeleton(SkelHandle);
            if (SkelPtr == nullptr) {
                if (SkelHandle.IsValid()) {
                    Assets.ReleaseSkeleton(SkelHandle);
                }
                return;
            }
            for (usize JIdx = 0; JIdx < std::min(ModelMats.size(), SkelPtr->Joints.size()); ++JIdx) {
                const core::Mat4& JMat = ModelMats[JIdx];
                const core::Vec3 LocalPos = core::Vec3{JMat[3].x, JMat[3].y, JMat[3].z} * Transform.Scale;
                const core::WorldPos64 JointWorld = Transform.Position.Translated(Transform.Rotation * LocalPos);
                Dbg.AddWireSphere(JointWorld, 0.022f, core::Vec4{0.20f, 0.95f, 1.0f, 1.0f}, 6, false, 1);
                const i32 ParentIdx = SkelPtr->Joints[JIdx].ParentIndex;
                if (ParentIdx >= 0 && std::cmp_less(ParentIdx, ModelMats.size())) {
                    const core::Mat4& PMat = ModelMats[static_cast<usize>(ParentIdx)];
                    const core::Vec3 ParentLocalPos = core::Vec3{PMat[3].x, PMat[3].y, PMat[3].z} * Transform.Scale;
                    const core::WorldPos64 ParentWorld =
                        Transform.Position.Translated(Transform.Rotation * ParentLocalPos);
                    Dbg.AddLine(ParentWorld, JointWorld, core::Vec4{0.95f, 0.85f, 0.25f, 1.0f}, false, 1);
                }
            }
            Assets.ReleaseSkeleton(SkelHandle);

            if (const asset::HumanoidAvatarData* Avatar = Anim.FindEntityAvatar(Ent)) {
                for (const asset::BoneSocketDesc& Sock : Avatar->Sockets) {
                    const i32 SockJoint =
                        (Sock.JointIndex >= 0) ? Sock.JointIndex : Avatar->FindJointIndex(Sock.ParentBone);
                    if (SockJoint >= 0 && std::cmp_less(SockJoint, ModelMats.size())) {
                        const core::Mat4& BMat = ModelMats[static_cast<usize>(SockJoint)];
                        const core::Vec4 SockModel = BMat * core::Vec4{Sock.LocalOffset, 1.0f};
                        const core::WorldPos64 SockWorld = Transform.Position.Translated(
                            Transform.Rotation * (core::Vec3{SockModel.x, SockModel.y, SockModel.z} * Transform.Scale)
                        );
                        Dbg.AddWireSphere(SockWorld, 0.04f, core::Vec4{1.0f, 0.30f, 0.85f, 1.0f}, 8, false, 1);
                    }
                }
            }

            // Also visualize active Foot Placement IK targets & ground normals!
            if (const auto* FootComp = ActiveWorld.TryGet<anim::FootPlacementComponent>(Ent);
                FootComp != nullptr && FootComp->Active && FootComp->Weight > 1e-3f) {
                const auto DrawFootTarget = [&](const core::Vec3& TargetModel, const core::Vec3& NormalModel) {
                    const core::WorldPos64 TargetWorld =
                        Transform.Position.Translated(Transform.Rotation * (TargetModel * Transform.Scale));
                    const core::Vec3 WorldNormal = Transform.Rotation * NormalModel;
                    Dbg.AddWireSphere(TargetWorld, 0.035f, core::Vec4{0.15f, 1.0f, 0.45f, 1.0f}, 8, false, 1);
                    Dbg.AddLine(
                        TargetWorld,
                        TargetWorld.Translated(WorldNormal * 0.22f),
                        core::Vec4{0.35f, 1.0f, 0.65f, 1.0f},
                        false,
                        1
                    );
                };
                DrawFootTarget(FootComp->LeftFootTargetModel, FootComp->LeftFootNormalModel);
                DrawFootTarget(FootComp->RightFootTargetModel, FootComp->RightFootNormalModel);
            }
        }
    );
}

}  // namespace plana::runtime

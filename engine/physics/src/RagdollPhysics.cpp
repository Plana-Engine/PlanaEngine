#include <algorithm>
#include <cmath>
#include <format>
#include <utility>

#include "PhysicsWorldInternal.h"
#include "PhysicsWriteKey.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"

namespace plana::physics {

namespace {

enum class LimbConstraintKind : u8 {
    None = 0,
    SwingTwist = 1,
    HingeKnee = 2,
    HingeLeftElbow = 3,
    HingeRightElbow = 4,
};

struct RagdollPartDescription {
    const char* Name = "";
    i32 ParentPartIndex = -1;
    asset::HumanoidBoneId Bone = asset::HumanoidBoneId::Hips;
    asset::HumanoidBoneId FallbackBone = asset::HumanoidBoneId::Hips;
    asset::HumanoidBoneId EndBone = asset::HumanoidBoneId::Spine;
    core::Vec3 DefaultStartModel{0.0f, 0.94f, 0.0f};
    core::Vec3 DefaultEndModel{0.0f, 1.16f, 0.0f};
    f32 MassFraction = 0.10f;
    LimbConstraintKind ConstraintKind = LimbConstraintKind::None;
    core::Vec3 ParentTPoseAxis = core::Axis::Up;
    core::Vec3 ParentTPoseSecondaryAxis = core::Axis::Forward;
    core::Vec3 ChildTPoseAxis = core::Axis::Up;
    core::Vec3 ChildTPoseSecondaryAxis = core::Axis::Forward;
};

constexpr f32 ShoulderNeutralCos = 0.76604444f;
constexpr f32 ShoulderNeutralSin = -0.64278761f;

constexpr std::array<RagdollPartDescription, RagdollLimbCount> RagdollPartDescriptions = {{
    RagdollPartDescription{
        .Name = "Hips",
        .ParentPartIndex = -1,
        .Bone = asset::HumanoidBoneId::Hips,
        .FallbackBone = asset::HumanoidBoneId::Hips,
        .EndBone = asset::HumanoidBoneId::Chest,
        .DefaultStartModel = core::Vec3{0.0f, 0.94f, 0.0f},
        .DefaultEndModel = core::Vec3{0.0f, 1.18f, 0.0f},
        .MassFraction = 0.20f,
        .ConstraintKind = LimbConstraintKind::None,
    },
    RagdollPartDescription{
        .Name = "Chest",
        .ParentPartIndex = 0,
        .Bone = asset::HumanoidBoneId::Chest,
        .FallbackBone = asset::HumanoidBoneId::Spine,
        .EndBone = asset::HumanoidBoneId::Head,
        .DefaultStartModel = core::Vec3{0.0f, 1.18f, 0.0f},
        .DefaultEndModel = core::Vec3{0.0f, 1.50f, 0.0f},
        .MassFraction = 0.26f,
        .ConstraintKind = LimbConstraintKind::SwingTwist,
        .ParentTPoseAxis = core::Vec3{0.0f, 1.0f, 0.0f},
        .ParentTPoseSecondaryAxis = core::Vec3{0.0f, 0.0f, -1.0f},
        .ChildTPoseAxis = core::Vec3{0.0f, 1.0f, 0.0f},
        .ChildTPoseSecondaryAxis = core::Vec3{0.0f, 0.0f, -1.0f},
    },
    RagdollPartDescription{
        .Name = "Head",
        .ParentPartIndex = 1,
        .Bone = asset::HumanoidBoneId::Head,
        .FallbackBone = asset::HumanoidBoneId::Neck,
        .EndBone = asset::HumanoidBoneId::Head,
        .DefaultStartModel = core::Vec3{0.0f, 1.50f, 0.0f},
        .DefaultEndModel = core::Vec3{0.0f, 1.72f, 0.0f},
        .MassFraction = 0.08f,
        .ConstraintKind = LimbConstraintKind::SwingTwist,
        .ParentTPoseAxis = core::Vec3{0.0f, 1.0f, 0.0f},
        .ParentTPoseSecondaryAxis = core::Vec3{0.0f, 0.0f, -1.0f},
        .ChildTPoseAxis = core::Vec3{0.0f, 1.0f, 0.0f},
        .ChildTPoseSecondaryAxis = core::Vec3{0.0f, 0.0f, -1.0f},
    },
    RagdollPartDescription{
        .Name = "LeftUpperArm",
        .ParentPartIndex = 1,
        .Bone = asset::HumanoidBoneId::LeftUpperArm,
        .FallbackBone = asset::HumanoidBoneId::LeftUpperArm,
        .EndBone = asset::HumanoidBoneId::LeftLowerArm,
        .DefaultStartModel = core::Vec3{-0.18f, 1.44f, 0.0f},
        .DefaultEndModel = core::Vec3{-0.46f, 1.44f, 0.0f},
        .MassFraction = 0.05f,
        .ConstraintKind = LimbConstraintKind::SwingTwist,
        .ParentTPoseAxis = core::Vec3{-ShoulderNeutralCos, ShoulderNeutralSin, 0.0f},
        .ParentTPoseSecondaryAxis = core::Vec3{0.0f, 0.0f, -1.0f},
        .ChildTPoseAxis = core::Vec3{-1.0f, 0.0f, 0.0f},
        .ChildTPoseSecondaryAxis = core::Vec3{0.0f, 0.0f, -1.0f},
    },
    RagdollPartDescription{
        .Name = "LeftLowerArm",
        .ParentPartIndex = 3,
        .Bone = asset::HumanoidBoneId::LeftLowerArm,
        .FallbackBone = asset::HumanoidBoneId::LeftLowerArm,
        .EndBone = asset::HumanoidBoneId::LeftHand,
        .DefaultStartModel = core::Vec3{-0.46f, 1.44f, 0.0f},
        .DefaultEndModel = core::Vec3{-0.72f, 1.44f, 0.0f},
        .MassFraction = 0.03f,
        .ConstraintKind = LimbConstraintKind::HingeLeftElbow,
        .ParentTPoseAxis = core::Vec3{0.0f, -1.0f, 0.0f},
        .ParentTPoseSecondaryAxis = core::Vec3{-1.0f, 0.0f, 0.0f},
        .ChildTPoseAxis = core::Vec3{0.0f, -1.0f, 0.0f},
        .ChildTPoseSecondaryAxis = core::Vec3{-1.0f, 0.0f, 0.0f},
    },
    RagdollPartDescription{
        .Name = "RightUpperArm",
        .ParentPartIndex = 1,
        .Bone = asset::HumanoidBoneId::RightUpperArm,
        .FallbackBone = asset::HumanoidBoneId::RightUpperArm,
        .EndBone = asset::HumanoidBoneId::RightLowerArm,
        .DefaultStartModel = core::Vec3{0.18f, 1.44f, 0.0f},
        .DefaultEndModel = core::Vec3{0.46f, 1.44f, 0.0f},
        .MassFraction = 0.05f,
        .ConstraintKind = LimbConstraintKind::SwingTwist,
        .ParentTPoseAxis = core::Vec3{ShoulderNeutralCos, ShoulderNeutralSin, 0.0f},
        .ParentTPoseSecondaryAxis = core::Vec3{0.0f, 0.0f, -1.0f},
        .ChildTPoseAxis = core::Vec3{1.0f, 0.0f, 0.0f},
        .ChildTPoseSecondaryAxis = core::Vec3{0.0f, 0.0f, -1.0f},
    },
    RagdollPartDescription{
        .Name = "RightLowerArm",
        .ParentPartIndex = 5,
        .Bone = asset::HumanoidBoneId::RightLowerArm,
        .FallbackBone = asset::HumanoidBoneId::RightLowerArm,
        .EndBone = asset::HumanoidBoneId::RightHand,
        .DefaultStartModel = core::Vec3{0.46f, 1.44f, 0.0f},
        .DefaultEndModel = core::Vec3{0.72f, 1.44f, 0.0f},
        .MassFraction = 0.03f,
        .ConstraintKind = LimbConstraintKind::HingeRightElbow,
        .ParentTPoseAxis = core::Vec3{0.0f, 1.0f, 0.0f},
        .ParentTPoseSecondaryAxis = core::Vec3{1.0f, 0.0f, 0.0f},
        .ChildTPoseAxis = core::Vec3{0.0f, 1.0f, 0.0f},
        .ChildTPoseSecondaryAxis = core::Vec3{1.0f, 0.0f, 0.0f},
    },
    RagdollPartDescription{
        .Name = "LeftUpperLeg",
        .ParentPartIndex = 0,
        .Bone = asset::HumanoidBoneId::LeftUpperLeg,
        .FallbackBone = asset::HumanoidBoneId::LeftUpperLeg,
        .EndBone = asset::HumanoidBoneId::LeftLowerLeg,
        .DefaultStartModel = core::Vec3{-0.10f, 0.92f, 0.0f},
        .DefaultEndModel = core::Vec3{-0.10f, 0.50f, 0.0f},
        .MassFraction = 0.09f,
        .ConstraintKind = LimbConstraintKind::SwingTwist,
        .ParentTPoseAxis = core::Vec3{0.0f, -1.0f, 0.0f},
        .ParentTPoseSecondaryAxis = core::Vec3{0.0f, 0.0f, -1.0f},
        .ChildTPoseAxis = core::Vec3{0.0f, -1.0f, 0.0f},
        .ChildTPoseSecondaryAxis = core::Vec3{0.0f, 0.0f, -1.0f},
    },
    RagdollPartDescription{
        .Name = "LeftLowerLeg",
        .ParentPartIndex = 7,
        .Bone = asset::HumanoidBoneId::LeftLowerLeg,
        .FallbackBone = asset::HumanoidBoneId::LeftLowerLeg,
        .EndBone = asset::HumanoidBoneId::LeftFoot,
        .DefaultStartModel = core::Vec3{-0.10f, 0.50f, 0.0f},
        .DefaultEndModel = core::Vec3{-0.10f, 0.08f, 0.0f},
        .MassFraction = 0.06f,
        .ConstraintKind = LimbConstraintKind::HingeKnee,
        .ParentTPoseAxis = core::Vec3{-1.0f, 0.0f, 0.0f},
        .ParentTPoseSecondaryAxis = core::Vec3{0.0f, -1.0f, 0.0f},
        .ChildTPoseAxis = core::Vec3{-1.0f, 0.0f, 0.0f},
        .ChildTPoseSecondaryAxis = core::Vec3{0.0f, -1.0f, 0.0f},
    },
    RagdollPartDescription{
        .Name = "RightUpperLeg",
        .ParentPartIndex = 0,
        .Bone = asset::HumanoidBoneId::RightUpperLeg,
        .FallbackBone = asset::HumanoidBoneId::RightUpperLeg,
        .EndBone = asset::HumanoidBoneId::RightLowerLeg,
        .DefaultStartModel = core::Vec3{0.10f, 0.92f, 0.0f},
        .DefaultEndModel = core::Vec3{0.10f, 0.50f, 0.0f},
        .MassFraction = 0.09f,
        .ConstraintKind = LimbConstraintKind::SwingTwist,
        .ParentTPoseAxis = core::Vec3{0.0f, -1.0f, 0.0f},
        .ParentTPoseSecondaryAxis = core::Vec3{0.0f, 0.0f, -1.0f},
        .ChildTPoseAxis = core::Vec3{0.0f, -1.0f, 0.0f},
        .ChildTPoseSecondaryAxis = core::Vec3{0.0f, 0.0f, -1.0f},
    },
    RagdollPartDescription{
        .Name = "RightLowerLeg",
        .ParentPartIndex = 9,
        .Bone = asset::HumanoidBoneId::RightLowerLeg,
        .FallbackBone = asset::HumanoidBoneId::RightLowerLeg,
        .EndBone = asset::HumanoidBoneId::RightFoot,
        .DefaultStartModel = core::Vec3{0.10f, 0.50f, 0.0f},
        .DefaultEndModel = core::Vec3{0.10f, 0.08f, 0.0f},
        .MassFraction = 0.06f,
        .ConstraintKind = LimbConstraintKind::HingeKnee,
        .ParentTPoseAxis = core::Vec3{-1.0f, 0.0f, 0.0f},
        .ParentTPoseSecondaryAxis = core::Vec3{0.0f, -1.0f, 0.0f},
        .ChildTPoseAxis = core::Vec3{-1.0f, 0.0f, 0.0f},
        .ChildTPoseSecondaryAxis = core::Vec3{0.0f, -1.0f, 0.0f},
    },
}};

[[nodiscard]] f32 GetLimbRadius(const RagdollComponent& Tuning, usize PartIndex) noexcept {
    switch (PartIndex) {
        case 0:
            return Tuning.PelvisRadiusM;
        case 1:
            return Tuning.TorsoRadiusM;
        case 2:
            return Tuning.HeadRadiusM;
        case 3:
        case 5:
            return Tuning.UpperArmRadiusM;
        case 4:
        case 6:
            return Tuning.LowerArmRadiusM;
        case 7:
        case 9:
            return Tuning.UpperLegRadiusM;
        case 8:
        case 10:
        default:
            return Tuning.LowerLegRadiusM;
    }
}

[[nodiscard]] core::Quat RotationFromUnitY(const core::Vec3& TargetUnitDirection) noexcept {
    const f32 DotY = std::clamp(TargetUnitDirection.y, -1.0f, 1.0f);
    if (DotY > 0.9999f) {
        return core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    if (DotY < -0.9999f) {
        return glm::angleAxis(glm::pi<f32>(), core::Vec3{1.0f, 0.0f, 0.0f});
    }
    const core::Vec3 Axis = glm::normalize(glm::cross(core::Vec3{0.0f, 1.0f, 0.0f}, TargetUnitDirection));
    return SafeNormalizeQuat(glm::angleAxis(std::acos(DotY), Axis));
}

[[nodiscard]] JPH::RefConst<JPH::Shape> BuildLimbSegmentShape(
    JoltSimulationState& Sim,
    const core::Vec3& SegmentLocalVector,
    f32 Radius
) {
    const f32 SafeRadius = std::max(0.025f, Radius);
    const f32 SegmentLength = glm::length(SegmentLocalVector);
    const core::Vec3 UnitDirection =
        (SegmentLength > 1e-4f) ? (SegmentLocalVector / SegmentLength) : core::Vec3{0.0f, 1.0f, 0.0f};
    const core::Vec3 MidLocal = SegmentLocalVector * 0.5f;
    const f32 HalfCylHeight = std::max(0.008f, 0.5f * (SegmentLength - 2.0f * SafeRadius));

    const SurfacePhysicsMaterial* CharacterMaterial =
        Sim.JoltMaterials[static_cast<usize>(SurfaceType::Character)].GetPtr();
    JPH::CapsuleShapeSettings CapSettings(HalfCylHeight, SafeRadius, CharacterMaterial);
    auto CapResult = CapSettings.Create();
    PLANA_VERIFY(CapResult.IsValid(), "Failed to build Jolt Ragdoll CapsuleShape");

    const core::Quat AxisRotation = RotationFromUnitY(UnitDirection);
    JPH::RotatedTranslatedShapeSettings OffsetSettings(ToJoltVec3(MidLocal), ToJoltQuat(AxisRotation), CapResult.Get());
    auto OffsetResult = OffsetSettings.Create();
    if (OffsetResult.IsValid()) {
        return OffsetResult.Get();
    }
    return CapResult.Get();
}

[[nodiscard]] core::Vec3 BuildOrthogonalUnitAxis(const core::Vec3& UnitPrimary, const core::Vec3& HintAxis) noexcept {
    core::Vec3 Candidate = HintAxis - UnitPrimary * glm::dot(HintAxis, UnitPrimary);
    f32 LengthSquared = glm::dot(Candidate, Candidate);
    if (LengthSquared <= 1e-6f) {
        const core::Vec3 Alt = (std::abs(UnitPrimary.y) < 0.9f) ? core::Axis::Up : -core::Axis::Right;
        Candidate = glm::cross(UnitPrimary, Alt);
        LengthSquared = glm::dot(Candidate, Candidate);
    }
    return (LengthSquared > 1e-8f) ? (Candidate / std::sqrt(LengthSquared)) : core::Vec3{0.0f, 1.0f, 0.0f};
}

}  // namespace

const core::TypeDescriptor& RagdollComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<RagdollComponent>(
            "Humanoid Jolt Ragdoll physical simulation, requested activation, and get-up recovery."
        )
            .MarkRootOnly()
            .Field("Enabled", &RagdollComponent::Enabled)
            .Field("AutoRecoverWhenSettled", &RagdollComponent::AutoRecoverWhenSettled)
            .Field("TotalMassKg", &RagdollComponent::TotalMassKg)
            .AtLeast(10.0)
            .Field("LinearDampingPerSec", &RagdollComponent::LinearDampingPerSec)
            .AtLeast(0.0)
            .Field("AngularDampingPerSec", &RagdollComponent::AngularDampingPerSec)
            .AtLeast(0.0)
            .Field("Friction", &RagdollComponent::Friction)
            .AtLeast(0.0)
            .Field("Restitution", &RagdollComponent::Restitution)
            .Range(0.0, 1.0)
            .Field("JointMaxFrictionTorqueNm", &RagdollComponent::JointMaxFrictionTorqueNm)
            .AtLeast(0.0)
            .Field("PelvisRadiusM", &RagdollComponent::PelvisRadiusM)
            .AtLeast(0.03)
            .Field("TorsoRadiusM", &RagdollComponent::TorsoRadiusM)
            .AtLeast(0.03)
            .Field("HeadRadiusM", &RagdollComponent::HeadRadiusM)
            .AtLeast(0.03)
            .Field("UpperArmRadiusM", &RagdollComponent::UpperArmRadiusM)
            .AtLeast(0.02)
            .Field("LowerArmRadiusM", &RagdollComponent::LowerArmRadiusM)
            .AtLeast(0.02)
            .Field("UpperLegRadiusM", &RagdollComponent::UpperLegRadiusM)
            .AtLeast(0.02)
            .Field("LowerLegRadiusM", &RagdollComponent::LowerLegRadiusM)
            .AtLeast(0.02)
            .Field("SpineConeDeg", &RagdollComponent::SpineConeDeg)
            .Range(5.0, 120.0)
            .Field("SpineTwistDeg", &RagdollComponent::SpineTwistDeg)
            .Range(2.0, 90.0)
            .Field("NeckConeDeg", &RagdollComponent::NeckConeDeg)
            .Range(5.0, 120.0)
            .Field("NeckTwistDeg", &RagdollComponent::NeckTwistDeg)
            .Range(2.0, 90.0)
            .Field("ShoulderConeDeg", &RagdollComponent::ShoulderConeDeg)
            .Range(5.0, 120.0)
            .Field("ShoulderTwistDeg", &RagdollComponent::ShoulderTwistDeg)
            .Range(2.0, 90.0)
            .Field("ElbowMaxBendDeg", &RagdollComponent::ElbowMaxBendDeg)
            .Range(15.0, 160.0)
            .Field("HipConeDeg", &RagdollComponent::HipConeDeg)
            .Range(5.0, 120.0)
            .Field("HipTwistDeg", &RagdollComponent::HipTwistDeg)
            .Range(2.0, 90.0)
            .Field("KneeMaxBendDeg", &RagdollComponent::KneeMaxBendDeg)
            .Range(15.0, 160.0)
            .Field("HingeMinAngleDeg", &RagdollComponent::HingeMinAngleDeg)
            .Range(-20.0, 0.0)
            .Field("HingeFrictionScale", &RagdollComponent::HingeFrictionScale)
            .Range(0.0, 2.0)
            .Field("TorsoImpulseFraction", &RagdollComponent::TorsoImpulseFraction)
            .Range(0.0, 1.0)
            .Field("FallbackGroundOffsetM", &RagdollComponent::FallbackGroundOffsetM)
            .AtLeast(0.0)
            .Field("MinActiveDurationSec", &RagdollComponent::MinActiveDurationSec)
            .AtLeast(0.1)
            .Field("SettleLinearSpeedMps", &RagdollComponent::SettleLinearSpeedMps)
            .AtLeast(0.05)
            .Field("SettleAngularSpeedRad", &RagdollComponent::SettleAngularSpeedRad)
            .AtLeast(0.1)
            .Field("SettleRequiredDurationSec", &RagdollComponent::SettleRequiredDurationSec)
            .AtLeast(0.05)
            .Field("GetUpDurationSec", &RagdollComponent::GetUpDurationSec)
            .AtLeast(0.1)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& RagdollRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<RagdollRuntimeComponent>(
            "Ragdoll simulation state (runtime only, added by physics): state, timers, limb speed, bounds"
        )
            .EnumField("State", &RagdollRuntimeComponent::State)
            .Field("ActiveTimerSec", &RagdollRuntimeComponent::ActiveTimerSec)
            .Field("SettledTimerSec", &RagdollRuntimeComponent::SettledTimerSec)
            .Field("RecoveryTimerSec", &RagdollRuntimeComponent::RecoveryTimerSec)
            .Field("MaxLimbLinearSpeedMps", &RagdollRuntimeComponent::MaxLimbLinearSpeedMps)
            .Field("CurrentBoundsRadiusM", &RagdollRuntimeComponent::CurrentBoundsRadiusM)
            .Build();
    return Descriptor;
}

void DestroyTrackedRagdoll(JoltSimulationState& Sim, world::EntityId Entity) {
    if (!Entity.IsValid()) {
        return;
    }
    const auto Found = Sim.RagdollsByEntity.find(Entity);
    if (Found == Sim.RagdollsByEntity.end()) {
        return;
    }
    if (Found->second != nullptr && Found->second->RagdollInstance != nullptr) {
        Found->second->RagdollInstance->RemoveFromPhysicsSystem();
        Found->second->RagdollInstance = nullptr;
    }
    Sim.RagdollsByEntity.erase(Found);
}

void DestroyAllTrackedRagdolls(JoltSimulationState& Sim) {
    while (!Sim.RagdollsByEntity.empty()) {
        DestroyTrackedRagdoll(Sim, Sim.RagdollsByEntity.begin()->first);
    }
    Sim.NextRagdollGroupId = 1u;
}

namespace {

[[nodiscard]] JPH::Ref<JPH::Skeleton> BuildRagdollSkeleton() {
    JPH::Ref<JPH::Skeleton> JoltSkeleton = new JPH::Skeleton();
    for (usize Index = 0; Index < RagdollLimbCount; ++Index) {
        (void)
            JoltSkeleton->AddJoint(RagdollPartDescriptions[Index].Name, RagdollPartDescriptions[Index].ParentPartIndex);
    }
    JoltSkeleton->CalculateParentJointIndices();
    return JoltSkeleton;
}

// Limbs that touch at rest do not collide with each other: each with its parent, plus a few neighbours.
[[nodiscard]] JPH::Ref<JPH::GroupFilterTable> BuildRagdollGroupFilter() {
    JPH::Ref<JPH::GroupFilterTable> GroupFilter = new JPH::GroupFilterTable(static_cast<JPH::uint>(RagdollLimbCount));
    for (usize Index = 0; Index < RagdollLimbCount; ++Index) {
        const i32 ParentIndex = RagdollPartDescriptions[Index].ParentPartIndex;
        if (ParentIndex >= 0) {
            GroupFilter->DisableCollision(
                static_cast<JPH::CollisionGroup::SubGroupID>(Index),
                static_cast<JPH::CollisionGroup::SubGroupID>(ParentIndex)
            );
        }
    }
    GroupFilter->DisableCollision(0u, 2u);
    GroupFilter->DisableCollision(7u, 9u);
    GroupFilter->DisableCollision(3u, 0u);
    GroupFilter->DisableCollision(5u, 0u);
    GroupFilter->DisableCollision(3u, 5u);
    return GroupFilter;
}

// Where one limb starts and ends in the world at activation, and how it is turned from the T-pose.
struct ResolvedLimbFrame {
    i32 SkeletonJointIndex = -1;
    core::WorldPosition64 StartWorld{};
    core::WorldPosition64 EndWorld{};
    core::Quat WorldRotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Quat CharacterFromTPoseWorldRotation{1.0f, 0.0f, 0.0f, 0.0f};
};
using ResolvedLimbFrames = std::array<ResolvedLimbFrame, RagdollLimbCount>;

// The skeleton joint of Primary (else Fallback) that the pose covers, and that bone's T-pose model rotation; -1 and
// identity when neither is mapped.
[[nodiscard]] i32 ResolveBoneJointAndTPose(
    const asset::HumanoidAvatarData* Avatar,
    std::span<const core::Mat4> ModelSpaceMatrices,
    asset::HumanoidBoneId Primary,
    asset::HumanoidBoneId Fallback,
    core::Quat& OutTPoseRotation
) {
    OutTPoseRotation = core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    if (Avatar == nullptr) {
        return -1;
    }
    const i32 IndexA = Avatar->FindJointIndex(Primary);
    if (IndexA >= 0 && std::cmp_less(IndexA, ModelSpaceMatrices.size())) {
        if (static_cast<usize>(Primary) < Avatar->Bones.size()) {
            OutTPoseRotation = SafeNormalizeQuat(Avatar->Bones[static_cast<usize>(Primary)].TPoseModelRotation);
        }
        return IndexA;
    }
    const i32 IndexB = Avatar->FindJointIndex(Fallback);
    if (IndexB >= 0 && std::cmp_less(IndexB, ModelSpaceMatrices.size())) {
        if (static_cast<usize>(Fallback) < Avatar->Bones.size()) {
            OutTPoseRotation = SafeNormalizeQuat(Avatar->Bones[static_cast<usize>(Fallback)].TPoseModelRotation);
        }
        return IndexB;
    }
    return -1;
}

// Places every limb on the character's current pose (default proportions where the avatar has no bone) and records
// the limb poses and T-pose rotations on the ragdoll record.
[[nodiscard]] ResolvedLimbFrames ResolveLimbFrames(
    const asset::HumanoidAvatarData* Avatar,
    std::span<const core::Mat4> ModelSpaceMatrices,
    const core::WorldPosition64& EntityOrigin,
    const core::Quat& EntityRotation,
    const core::Vec3& AbsoluteScale,
    TrackedRagdollRecord& Record
) {
    ResolvedLimbFrames Frames{};
    for (usize Index = 0; Index < RagdollLimbCount; ++Index) {
        const RagdollPartDescription& PartDescription = RagdollPartDescriptions[Index];
        core::Quat TPoseModelRotation{1.0f, 0.0f, 0.0f, 0.0f};
        core::Quat UnusedEndTPose{1.0f, 0.0f, 0.0f, 0.0f};
        const i32 JointIndex = ResolveBoneJointAndTPose(
            Avatar,
            ModelSpaceMatrices,
            PartDescription.Bone,
            PartDescription.FallbackBone,
            TPoseModelRotation
        );
        const i32 EndJointIndex = ResolveBoneJointAndTPose(
            Avatar,
            ModelSpaceMatrices,
            PartDescription.EndBone,
            PartDescription.EndBone,
            UnusedEndTPose
        );
        Record.LimbTPoseModelRotations[Index] = TPoseModelRotation;

        core::Vec3 StartModel = PartDescription.DefaultStartModel * AbsoluteScale;
        core::Quat ModelRotation = TPoseModelRotation;
        if (JointIndex >= 0) {
            const core::Mat4& Matrix = ModelSpaceMatrices[static_cast<usize>(JointIndex)];
            StartModel = core::Vec3{Matrix[3].x, Matrix[3].y, Matrix[3].z} * AbsoluteScale;
            ModelRotation = core::ExtractRotation(Matrix);
        }
        const core::Quat CanonicalDeltaModelRotation =
            SafeNormalizeQuat(ModelRotation * glm::inverse(TPoseModelRotation));

        core::Vec3 EndModel = PartDescription.DefaultEndModel * AbsoluteScale;
        if (Index == 2u && JointIndex >= 0) {
            EndModel = StartModel + (CanonicalDeltaModelRotation * core::Vec3{0.0f, 0.21f * AbsoluteScale.y, 0.0f});
        } else if (EndJointIndex >= 0 && EndJointIndex != JointIndex) {
            const core::Mat4& EndMatrix = ModelSpaceMatrices[static_cast<usize>(EndJointIndex)];
            EndModel = core::Vec3{EndMatrix[3].x, EndMatrix[3].y, EndMatrix[3].z} * AbsoluteScale;
        } else if (JointIndex >= 0) {
            const core::Vec3 DefaultSpan =
                (PartDescription.DefaultEndModel - PartDescription.DefaultStartModel) * AbsoluteScale;
            EndModel = StartModel + (CanonicalDeltaModelRotation * DefaultSpan);
        }

        Frames[Index] = ResolvedLimbFrame{
            .SkeletonJointIndex = JointIndex,
            .StartWorld = EntityOrigin.Translated(EntityRotation * StartModel),
            .EndWorld = EntityOrigin.Translated(EntityRotation * EndModel),
            .WorldRotation = SafeNormalizeQuat(EntityRotation * ModelRotation),
            .CharacterFromTPoseWorldRotation = SafeNormalizeQuat(EntityRotation * CanonicalDeltaModelRotation),
        };
        Record.LimbPoses[Index] = RagdollLimbPose{
            .Bone = PartDescription.Bone,
            .SkeletonJointIndex = JointIndex,
            .WorldPosition = Frames[Index].StartWorld,
            .WorldRotation = Frames[Index].WorldRotation,
        };
    }
    return Frames;
}

// The joint between limb Index and its parent: swing-twist for spine, neck, shoulders and hips, a hinge for elbows
// and knees, with limits from the tuning.
[[nodiscard]] JPH::Ref<JPH::TwoBodyConstraintSettings> MakeLimbConstraint(
    const RagdollComponent& Tuning,
    usize Index,
    const ResolvedLimbFrame& Frame,
    const ResolvedLimbFrame& ParentFrame
) {
    const RagdollPartDescription& PartDescription = RagdollPartDescriptions[Index];
    const core::Quat ParentBasis = ParentFrame.CharacterFromTPoseWorldRotation;
    const core::Quat ChildBasis = Frame.CharacterFromTPoseWorldRotation;

    const core::Vec3 Axis1 = glm::normalize(ParentBasis * PartDescription.ParentTPoseAxis);
    const core::Vec3 Sec1 = BuildOrthogonalUnitAxis(Axis1, ParentBasis * PartDescription.ParentTPoseSecondaryAxis);
    const core::Vec3 Axis2 = glm::normalize(ChildBasis * PartDescription.ChildTPoseAxis);
    const core::Vec3 Sec2 = BuildOrthogonalUnitAxis(Axis2, ChildBasis * PartDescription.ChildTPoseSecondaryAxis);

    if (PartDescription.ConstraintKind == LimbConstraintKind::SwingTwist) {
        core::Degrees ConeDeg = Tuning.SpineConeDeg;
        core::Degrees TwistDeg = Tuning.SpineTwistDeg;
        if (Index == 2u) {
            ConeDeg = Tuning.NeckConeDeg;
            TwistDeg = Tuning.NeckTwistDeg;
        } else if (Index == 3u || Index == 5u) {
            ConeDeg = Tuning.ShoulderConeDeg;
            TwistDeg = Tuning.ShoulderTwistDeg;
        } else if (Index == 7u || Index == 9u) {
            ConeDeg = Tuning.HipConeDeg;
            TwistDeg = Tuning.HipTwistDeg;
        }

        JPH::Ref<JPH::SwingTwistConstraintSettings> St = new JPH::SwingTwistConstraintSettings();
        St->mSpace = JPH::EConstraintSpace::WorldSpace;
        St->mPosition1 = ToJoltRVec3(Frame.StartWorld);
        St->mPosition2 = ToJoltRVec3(Frame.StartWorld);
        St->mTwistAxis1 = ToJoltVec3(Axis1);
        St->mTwistAxis2 = ToJoltVec3(Axis2);
        St->mPlaneAxis1 = ToJoltVec3(Sec1);
        St->mPlaneAxis2 = ToJoltVec3(Sec2);
        const f32 ConeRad = core::ToRadians(ConeDeg).Value;
        const f32 TwistRad = core::ToRadians(TwistDeg).Value;
        St->mNormalHalfConeAngle = ConeRad;
        St->mPlaneHalfConeAngle = ConeRad;
        St->mTwistMinAngle = -TwistRad;
        St->mTwistMaxAngle = TwistRad;
        St->mMaxFrictionTorque = Tuning.JointMaxFrictionTorqueNm;
        return St.GetPtr();
    }

    JPH::Ref<JPH::HingeConstraintSettings> Hinge = new JPH::HingeConstraintSettings();
    Hinge->mSpace = JPH::EConstraintSpace::WorldSpace;
    Hinge->mPoint1 = ToJoltRVec3(Frame.StartWorld);
    Hinge->mPoint2 = ToJoltRVec3(Frame.StartWorld);

    core::Degrees MaxBendDeg = Tuning.KneeMaxBendDeg;
    if (PartDescription.ConstraintKind == LimbConstraintKind::HingeLeftElbow ||
        PartDescription.ConstraintKind == LimbConstraintKind::HingeRightElbow) {
        MaxBendDeg = Tuning.ElbowMaxBendDeg;
    }
    Hinge->mHingeAxis1 = ToJoltVec3(Axis1);
    Hinge->mHingeAxis2 = ToJoltVec3(Axis2);
    Hinge->mNormalAxis1 = ToJoltVec3(Sec1);
    Hinge->mNormalAxis2 = ToJoltVec3(Sec2);
    Hinge->mLimitsMin = core::ToRadians(Tuning.HingeMinAngleDeg).Value;
    Hinge->mLimitsMax = core::ToRadians(MaxBendDeg).Value;
    Hinge->mMaxFrictionTorque = Tuning.JointMaxFrictionTorqueNm * Tuning.HingeFrictionScale;
    Hinge->mNumPositionStepsOverride = 16;
    return Hinge.GetPtr();
}

// The body of limb Index: a capsule along the limb segment, its mass share, surface and collision group.
void SetUpRagdollPart(
    JoltSimulationState& Sim,
    const RagdollComponent& Tuning,
    usize Index,
    const ResolvedLimbFrame& Frame,
    const core::Vec3& AbsoluteScale,
    u64 EntityKey,
    const JPH::CollisionGroup& CollisionGroup,
    JPH::RagdollSettings::Part& Part
) {
    const RagdollPartDescription& PartDescription = RagdollPartDescriptions[Index];
    const core::DVec3 WorldSegmentD = Frame.EndWorld.OffsetFrom(Frame.StartWorld);
    const core::Vec3 WorldSegment{
        static_cast<f32>(WorldSegmentD.x),
        static_cast<f32>(WorldSegmentD.y),
        static_cast<f32>(WorldSegmentD.z)
    };
    const core::Vec3 LocalSegment = glm::inverse(Frame.WorldRotation) * WorldSegment;
    const f32 Radius = GetLimbRadius(Tuning, Index) * std::max(AbsoluteScale.x, AbsoluteScale.z);

    Part.SetShape(BuildLimbSegmentShape(Sim, LocalSegment, Radius));
    Part.mPosition = ToJoltRVec3(Frame.StartWorld);
    Part.mRotation = ToJoltQuat(Frame.WorldRotation);
    Part.mMotionType = JPH::EMotionType::Dynamic;
    Part.mMotionQuality = JPH::EMotionQuality::LinearCast;
    Part.mObjectLayer = EncodeObjectLayer(CompiledPhysicsLayers::RagdollIndex, /*IsMoving=*/true);
    Part.mUserData = EntityKey;
    Part.mFriction = Tuning.Friction;
    Part.mRestitution = Tuning.Restitution;
    Part.mLinearDamping = Tuning.LinearDampingPerSec;
    Part.mAngularDamping = Tuning.AngularDampingPerSec;
    Part.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
    Part.mMassPropertiesOverride.mMass = std::max(0.5f, Tuning.TotalMassKg * PartDescription.MassFraction);
    Part.mCollisionGroup = CollisionGroup;
}

// Splits the activation impulse: TorsoImpulseFraction over the two torso bodies, the rest spread over every limb.
void ApplyActivationImpulse(
    JoltSimulationState& Sim,
    JPH::Ragdoll& Instance,
    const RagdollComponent& Tuning,
    const core::Vec3& InitialImpulseNs
) {
    const f32 TorsoFraction = Tuning.TorsoImpulseFraction;
    const f32 LimbTotalFraction = 1.0f - TorsoFraction;
    JPH::BodyInterface& BodyInterface = Sim.JoltSystem.GetBodyInterface();
    const JPH::Vec3 TorsoImpulse = ToJoltVec3(InitialImpulseNs * (0.5f * TorsoFraction));
    if (Instance.GetBodyCount() >= 2u) {
        BodyInterface.AddImpulse(Instance.GetBodyID(0), TorsoImpulse);
        BodyInterface.AddImpulse(Instance.GetBodyID(1), TorsoImpulse);
    }
    const JPH::Vec3 PerLimbImpulse =
        ToJoltVec3(InitialImpulseNs * (LimbTotalFraction / static_cast<f32>(RagdollLimbCount)));
    Instance.AddImpulse(PerLimbImpulse);
}

}  // namespace

bool PhysicsWorld::ActivateRagdoll(
    RagdollActivationWorld TargetWorld,
    world::EntityId Entity,
    const asset::HumanoidAvatarData* Avatar,
    std::span<const core::Mat4> ModelSpaceMatrices,
    const core::Vec3& InheritedVelocity,
    const core::Vec3& InitialImpulseNs
) {
    if (!IsInitialized() || !TargetWorld.IsAlive(Entity)) {
        return false;
    }
    const auto* Transform = TargetWorld.TryGet<world::TransformComponent>(Entity);
    if (Transform == nullptr) {
        return false;
    }
    const auto* Ragdoll = TargetWorld.TryGet<RagdollComponent>(Entity);
    if (Ragdoll != nullptr && !Ragdoll->Enabled) {
        return false;
    }

    JoltSimulationState& Sim = *Impl->Sim;
    DestroyTrackedRagdoll(Sim, Entity);

    const RagdollComponent Tuning = Ragdoll != nullptr ? *Ragdoll : RagdollComponent{};
    const core::Quat EntityRotation = SafeNormalizeQuat(Transform->Rotation);
    const core::Vec3 AbsoluteScale = glm::max(glm::abs(Transform->Scale), core::Vec3{0.01f});

    SetTrackedCharacterPresence(Sim, Entity, false);
    Sim.StartedRagdolls.insert_or_assign(Entity, InheritedVelocity);

    auto Record = std::make_unique<TrackedRagdollRecord>();
    Record->Entity = Entity;
    Record->GroupId = Sim.NextRagdollGroupId++;
    Record->ActiveTuning = Tuning;
    Record->ReferenceHipsHeightM = (Avatar != nullptr && Avatar->ReferenceHipsHeightM > 0.15f)
        ? (Avatar->ReferenceHipsHeightM * AbsoluteScale.y)
        : (0.94f * AbsoluteScale.y);
    if (Avatar != nullptr && Avatar->FindJointIndex(asset::HumanoidBoneId::Hips) >= 0) {
        Record->HipsTPoseModelRotation =
            SafeNormalizeQuat(Avatar->Bones[static_cast<usize>(asset::HumanoidBoneId::Hips)].TPoseModelRotation);
    } else {
        Record->HipsTPoseModelRotation = core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    const ResolvedLimbFrames Frames =
        ResolveLimbFrames(Avatar, ModelSpaceMatrices, Transform->Position, EntityRotation, AbsoluteScale, *Record);

    JPH::Ref<JPH::RagdollSettings> Settings = new JPH::RagdollSettings();
    Settings->mSkeleton = BuildRagdollSkeleton();
    Settings->mParts.resize(RagdollLimbCount);
    const JPH::Ref<JPH::GroupFilterTable> GroupFilter = BuildRagdollGroupFilter();
    const u64 EntityKey = Entity.Pack64();
    for (usize Index = 0; Index < RagdollLimbCount; ++Index) {
        JPH::RagdollSettings::Part& Part = Settings->mParts[Index];
        const JPH::CollisionGroup CollisionGroup(
            GroupFilter,
            Record->GroupId,
            static_cast<JPH::CollisionGroup::SubGroupID>(Index)
        );
        SetUpRagdollPart(Sim, Tuning, Index, Frames[Index], AbsoluteScale, EntityKey, CollisionGroup, Part);
        const i32 ParentIndex = RagdollPartDescriptions[Index].ParentPartIndex;
        if (ParentIndex >= 0) {
            Part.mToParent = MakeLimbConstraint(Tuning, Index, Frames[Index], Frames[static_cast<usize>(ParentIndex)]);
        }
    }

    (void)Settings->Stabilize();
    Settings->CalculateBodyIndexToConstraintIndex();
    Settings->CalculateConstraintIndexToBodyIdxPair();

    JPH::Ref<JPH::Ragdoll> Instance = Settings->CreateRagdoll(Record->GroupId, EntityKey, &Sim.JoltSystem);
    if (Instance == nullptr) {
        return false;
    }

    Instance->AddToPhysicsSystem(JPH::EActivation::Activate);
    Instance->SetLinearAndAngularVelocity(ToJoltVec3(InheritedVelocity), JPH::Vec3::sZero());
    if (glm::dot(InitialImpulseNs, InitialImpulseNs) > 1e-6f) {
        ApplyActivationImpulse(Sim, *Instance, Tuning, InitialImpulseNs);
    }

    Record->Settings = std::move(Settings);
    Record->RagdollInstance = std::move(Instance);
    Sim.RagdollsByEntity.emplace(Entity, std::move(Record));

    return true;
}

bool PhysicsWorld::DeactivateRagdollToRecovery(RagdollRecoveryWorld TargetWorld, world::EntityId Entity) {
    if (!IsInitialized() || !TargetWorld.IsAlive(Entity)) {
        return false;
    }
    JoltSimulationState& Sim = *Impl->Sim;
    const auto Found = Sim.RagdollsByEntity.find(Entity);
    if (Found == Sim.RagdollsByEntity.end() || Found->second == nullptr || Found->second->RagdollInstance == nullptr) {
        return false;
    }

    const TrackedRagdollRecord& Record = *Found->second;
    const core::WorldPosition64 PelvisPosition = Record.LimbPoses[0].WorldPosition;
    const core::Quat PelvisRotation = Record.LimbPoses[0].WorldRotation;
    const core::WorldPosition64 ChestPosition = Record.LimbPoses[1].WorldPosition;

    // Convert raw pelvis joint rotation into canonical character space (core::Axis) via T-pose
    // calibration so prone/supine classification is invariant to rig bone roll or VRM 180Y root!
    const core::Quat PelvisCanonicalRotation =
        SafeNormalizeQuat(PelvisRotation * glm::inverse(Record.HipsTPoseModelRotation));
    const core::Vec3 PelvisForwardWorld = PelvisCanonicalRotation * core::Axis::Forward;
    const bool IsProneFaceDown = (PelvisForwardWorld.y < 0.0f);

    const core::DVec3 SpineDelta = ChestPosition.OffsetFrom(PelvisPosition);
    core::Vec2 FacingXz{static_cast<f32>(SpineDelta.x), static_cast<f32>(SpineDelta.z)};
    if (!IsProneFaceDown) {
        FacingXz = -FacingXz;
    }
    if (glm::dot(FacingXz, FacingXz) <= 1e-4f) {
        FacingXz = core::Vec2{PelvisForwardWorld.x, PelvisForwardWorld.z};
    }
    const f32 UprightYaw = (glm::dot(FacingXz, FacingXz) > 1e-6f) ? core::YawOfXz(FacingXz) : 0.0f;
    const core::Quat UprightRotation = glm::angleAxis(UprightYaw, core::Vec3{0.0f, 1.0f, 0.0f});

    const f64 GroundFallbackOffset = static_cast<f64>(Record.ActiveTuning.FallbackGroundOffsetM);
    core::WorldPosition64 GroundOrigin{PelvisPosition.X, PelvisPosition.Y - GroundFallbackOffset, PelvisPosition.Z};
    RaycastQuery FloorRay{};
    FloorRay.Origin = PelvisPosition.Translated(core::Vec3{0.0f, 0.85f, 0.0f});
    FloorRay.Direction = core::Vec3{0.0f, -1.0f, 0.0f};
    FloorRay.MaxDistance = 2.60;
    FloorRay.Filter.LayerMask = (1u << CompiledPhysicsLayers::DefaultIndex);
    FloorRay.Filter.IgnoreEntities = std::span<const world::EntityId>(&Entity, 1u);
    const RaycastHit FloorHit = RaycastClosest(FloorRay);
    if (FloorHit.Hit) {
        GroundOrigin = FloorHit.Position;
    }

    const f32 GetUpDuration = Record.ActiveTuning.GetUpDurationSec;

    DestroyTrackedRagdoll(Sim, Entity);

    if (const auto* CurrentTransform = TargetWorld.TryGet<world::TransformComponent>(Entity)) {
        auto Transform = *CurrentTransform;
        Transform.Position = GroundOrigin;
        Transform.Rotation = UprightRotation;
        TargetWorld.Set(Entity, Transform);
    }

    if (auto* RagdollRun = TargetWorld.RuntimeOf<RagdollRuntimeComponent>(Entity)) {
        RagdollRun->State = IsProneFaceDown ? RagdollState::RecoveringFront : RagdollState::RecoveringBack;
        RagdollRun->SettledTimerSec = 0.0f;
        RagdollRun->RecoveryTimerSec = 0.0f;
        RagdollRun->MaxLimbLinearSpeedMps = 0.0f;
        RagdollRun->CurrentBoundsRadiusM = RagdollDefaultBoundsRadiusM;
    }

    if (auto* CharacterRun = TargetWorld.RuntimeOf<CharacterControllerRuntimeComponent>(Entity)) {
        CharacterRun->State = CharacterMovementState::RecoveringFromRagdoll;
        CharacterRun->StateTimerSec = 0.0f;
        CharacterRun->RecoveryDurationSec = GetUpDuration;
        CharacterRun->VelocityMps = core::Vec3{0.0f, 0.0f, 0.0f};
        CharacterRun->HorizontalSpeedMps = 0.0f;
        TeleportTrackedCharacter(Sim, Entity, GroundOrigin, UprightRotation);
        SetTrackedCharacterPresence(Sim, Entity, true);
    }

    return true;
}

std::span<const RagdollLimbPose> PhysicsWorld::FindRagdollLimbPoses(world::EntityId Entity) const noexcept {
    if (!IsInitialized() || !Entity.IsValid()) {
        return {};
    }
    const auto Found = Impl->Sim->RagdollsByEntity.find(Entity);
    if (Found == Impl->Sim->RagdollsByEntity.end() || Found->second == nullptr) {
        return {};
    }
    return Found->second->LimbPoses;
}

void SyncRagdollsFromWorld(
    PhysicsWorld& Physics,
    JoltSimulationState& Sim,
    RagdollSourceWorld TargetWorld,
    f32 FixedDeltaSec
) {
    const f32 DeltaSec = std::max(0.0f, FixedDeltaSec);
    std::set<world::EntityId> Recovers;
    if (DeltaSec > 0.0f) {  // A paused tick leaves them for the next one that moves.
        for (const RagdollRecoverRequest& Recover : TargetWorld.TakeRequests<RagdollRecoverRequest>()) {
            Recovers.insert(TargetWorld.Resolve(Recover.Target));
        }
    }
    std::vector<world::EntityId> Stale;
    for (const auto& [Entity, _] : Sim.RagdollsByEntity) {
        const auto* Ragdoll = TargetWorld.TryGet<RagdollComponent>(Entity);
        if (!TargetWorld.IsAlive(Entity) || Ragdoll == nullptr || !Ragdoll->Enabled) {
            Stale.push_back(Entity);
        }
    }
    for (const world::EntityId Entity : Stale) {
        DestroyTrackedRagdoll(Sim, Entity);
        if (TargetWorld.IsAlive(Entity)) {
            if (auto* RagdollRun = TargetWorld.RuntimeOf<RagdollRuntimeComponent>(Entity)) {
                RagdollRun->State = RagdollState::Inactive;
                RagdollRun->ActiveTimerSec = 0.0f;
                RagdollRun->SettledTimerSec = 0.0f;
                RagdollRun->RecoveryTimerSec = 0.0f;
                RagdollRun->MaxLimbLinearSpeedMps = 0.0f;
                RagdollRun->CurrentBoundsRadiusM = RagdollDefaultBoundsRadiusM;
            }
            if (auto* CharacterRun = TargetWorld.RuntimeOf<CharacterControllerRuntimeComponent>(Entity);
                CharacterRun != nullptr &&
                (CharacterRun->State == CharacterMovementState::Ragdoll ||
                 CharacterRun->State == CharacterMovementState::RecoveringFromRagdoll)) {
                CharacterRun->State = CharacterMovementState::Grounded;
                CharacterRun->StateTimerSec = 0.0f;
                CharacterRun->VelocityMps = core::Vec3{0.0f, 0.0f, 0.0f};
                CharacterRun->HorizontalSpeedMps = 0.0f;
                if (const auto* Transform = TargetWorld.TryGet<world::TransformComponent>(Entity)) {
                    TeleportTrackedCharacter(Sim, Entity, Transform->Position, SafeNormalizeQuat(Transform->Rotation));
                }
                SetTrackedCharacterPresence(Sim, Entity, true);
            }
        }
    }

    TargetWorld.Each<RagdollComponent, RagdollRuntimeComponent>([&](world::EntityId Entity,
                                                                    const RagdollComponent& Ragdoll,
                                                                    RagdollRuntimeComponent& RagdollRun) {
        if (!Ragdoll.Enabled) {
            if (RagdollRun.State != RagdollState::Inactive) {
                RagdollRun.State = RagdollState::Inactive;
                RagdollRun.ActiveTimerSec = 0.0f;
                RagdollRun.SettledTimerSec = 0.0f;
                RagdollRun.RecoveryTimerSec = 0.0f;
                if (auto* CharacterRun = TargetWorld.RuntimeOf<CharacterControllerRuntimeComponent>(Entity);
                    CharacterRun != nullptr && CharacterRun->State == CharacterMovementState::RecoveringFromRagdoll) {
                    CharacterRun->State = CharacterMovementState::Grounded;
                    CharacterRun->StateTimerSec = 0.0f;
                    SetTrackedCharacterPresence(Sim, Entity, true);
                }
            }
            return;
        }
        const auto ActiveIt = Sim.RagdollsByEntity.find(Entity);
        if (ActiveIt != Sim.RagdollsByEntity.end() && ActiveIt->second != nullptr) {
            TrackedRagdollRecord& Record = *ActiveIt->second;
            if (Record.ActiveTuning != Ragdoll) {
                Record.ActiveTuning = Ragdoll;
                if (Record.RagdollInstance != nullptr) {
                    const RagdollComponent& T = Record.ActiveTuning;
                    JPH::Ragdoll& Instance = *Record.RagdollInstance;
                    for (usize Index = 0; Index < std::min(RagdollLimbCount, Instance.GetBodyCount()); ++Index) {
                        const JPH::BodyID BodyId = Instance.GetBodyID(static_cast<i32>(Index));
                        JPH::BodyLockWrite Lock(Sim.JoltSystem.GetBodyLockInterface(), BodyId);
                        if (Lock.Succeeded()) {
                            JPH::Body& Body = Lock.GetBody();
                            Body.SetFriction(T.Friction);
                            Body.SetRestitution(T.Restitution);
                            if (JPH::MotionProperties* Mp = Body.GetMotionProperties()) {
                                Mp->SetLinearDamping(T.LinearDampingPerSec);
                                Mp->SetAngularDamping(T.AngularDampingPerSec);
                                const f32 LimbMass =
                                    std::max(0.5f, T.TotalMassKg * RagdollPartDescriptions[Index].MassFraction);
                                if (Body.GetShape() != nullptr) {
                                    JPH::MassProperties MassProps = Body.GetShape()->GetMassProperties();
                                    MassProps.ScaleToMass(LimbMass);
                                    Mp->SetMassProperties(JPH::EAllowedDOFs::All, MassProps);
                                }
                            }
                        }
                    }
                    Instance.Activate();
                }
            }
            if (Recovers.contains(Entity)) {
                (void)Physics.DeactivateRagdollToRecovery(TargetWorld, Entity);
            }
        } else if (RagdollRun.IsRecovering() && DeltaSec > 0.0f) {
            RagdollRun.ActiveTimerSec = std::max(0.0f, RagdollRun.ActiveTimerSec - DeltaSec);
            RagdollRun.RecoveryTimerSec += DeltaSec;
            const f32 GetUpDuration = Ragdoll.GetUpDurationSec;
            if (RagdollRun.RecoveryTimerSec >= GetUpDuration) {
                RagdollRun.State = RagdollState::Inactive;
                RagdollRun.RecoveryTimerSec = 0.0f;
                if (auto* CharacterRun = TargetWorld.RuntimeOf<CharacterControllerRuntimeComponent>(Entity);
                    CharacterRun != nullptr && CharacterRun->State == CharacterMovementState::RecoveringFromRagdoll) {
                    CharacterRun->State = CharacterMovementState::Grounded;
                    CharacterRun->StateTimerSec = 0.0f;
                }
            }
        }
    });
}

void SyncRagdollsToWorld(
    PhysicsWorld& Physics,
    JoltSimulationState& Sim,
    RagdollRecoveryWorld TargetWorld,
    f32 FixedDeltaSec
) {
    if (Sim.RagdollsByEntity.empty()) {
        return;
    }

    const f32 DeltaSec = std::max(0.0f, FixedDeltaSec);
    const JPH::BodyInterface& BodyInterface = Sim.JoltSystem.GetBodyInterface();

    std::vector<world::EntityId> SortedKeys;
    SortedKeys.reserve(Sim.RagdollsByEntity.size());
    for (const auto& [Key, _] : Sim.RagdollsByEntity) {
        SortedKeys.push_back(Key);
    }

    std::vector<world::EntityId> PendingRecoveries;

    for (const world::EntityId Key : SortedKeys) {
        auto Found = Sim.RagdollsByEntity.find(Key);
        if (Found == Sim.RagdollsByEntity.end() || Found->second == nullptr ||
            Found->second->RagdollInstance == nullptr) {
            continue;
        }
        TrackedRagdollRecord& Record = *Found->second;
        if (!TargetWorld.IsAlive(Record.Entity)) {
            continue;
        }

        JPH::Ragdoll& Instance = *Record.RagdollInstance;
        f32 MaxLinearSpeedSquared = 0.0f;
        f32 MaxAngularSpeedSquared = 0.0f;

        for (usize Index = 0; Index < std::min(RagdollLimbCount, Instance.GetBodyCount()); ++Index) {
            const JPH::BodyID BodyId = Instance.GetBodyID(static_cast<i32>(Index));
            if (BodyId.IsInvalid()) {
                continue;
            }
            JPH::RVec3 JoltPosition{};
            JPH::Quat JoltRotation{};
            BodyInterface.GetPositionAndRotation(BodyId, JoltPosition, JoltRotation);
            Record.LimbPoses[Index].WorldPosition = FromJoltRVec3(JoltPosition);
            Record.LimbPoses[Index].WorldRotation = FromJoltQuat(JoltRotation);

            const core::Vec3 LinearVelocity = FromJoltVec3(BodyInterface.GetLinearVelocity(BodyId));
            const core::Vec3 AngularVelocity = FromJoltVec3(BodyInterface.GetAngularVelocity(BodyId));
            MaxLinearSpeedSquared = std::max(MaxLinearSpeedSquared, glm::dot(LinearVelocity, LinearVelocity));
            MaxAngularSpeedSquared = std::max(MaxAngularSpeedSquared, glm::dot(AngularVelocity, AngularVelocity));
        }

        const core::WorldPosition64 PelvisPosition = Record.LimbPoses[0].WorldPosition;
        const core::WorldPosition64 ChestPosition = Record.LimbPoses[1].WorldPosition;

        const f64 GroundFallbackOffset = static_cast<f64>(Record.ActiveTuning.FallbackGroundOffsetM);
        core::WorldPosition64 GroundedOrigin{
            PelvisPosition.X,
            PelvisPosition.Y - GroundFallbackOffset,
            PelvisPosition.Z
        };
        RaycastQuery FloorRay{};
        FloorRay.Origin = PelvisPosition.Translated(core::Vec3{0.0f, 0.75f, 0.0f});
        FloorRay.Direction = core::Vec3{0.0f, -1.0f, 0.0f};
        FloorRay.MaxDistance = 2.00;
        FloorRay.Filter.LayerMask = (1u << CompiledPhysicsLayers::DefaultIndex);
        FloorRay.Filter.IgnoreEntities = std::span<const world::EntityId>(&Record.Entity, 1u);
        const RaycastHit FloorHit = Physics.RaycastClosest(FloorRay);
        if (FloorHit.Hit) {
            GroundedOrigin = FloorHit.Position;
        }

        const core::Quat PelvisRotation = Record.LimbPoses[0].WorldRotation;
        const core::Quat PelvisCanonicalRotation =
            SafeNormalizeQuat(PelvisRotation * glm::inverse(Record.HipsTPoseModelRotation));
        const core::Vec3 PelvisForward = PelvisCanonicalRotation * core::Axis::Forward;
        const core::DVec3 SpineDelta = ChestPosition.OffsetFrom(PelvisPosition);
        core::Vec2 FacingXz{static_cast<f32>(SpineDelta.x), static_cast<f32>(SpineDelta.z)};
        if (PelvisForward.y >= 0.0f) {
            FacingXz = -FacingXz;
        }
        if (glm::dot(FacingXz, FacingXz) <= 1e-4f) {
            FacingXz = core::Vec2{PelvisForward.x, PelvisForward.z};
        }

        if (const auto* CurrentTransform = TargetWorld.TryGet<world::TransformComponent>(Record.Entity)) {
            auto Transform = *CurrentTransform;
            Transform.Position = GroundedOrigin;
            if (glm::dot(FacingXz, FacingXz) > 1e-6f) {
                const f32 Yaw = core::YawOfXz(FacingXz);
                Transform.Rotation = glm::angleAxis(Yaw, core::Vec3{0.0f, 1.0f, 0.0f});
            }
            TargetWorld.Set(Record.Entity, Transform);
        }

        constexpr f32 MinLimbReachM = 1.2f;
        constexpr f32 LimbExtentPaddingM = 0.45f;
        f32 MaxLimbDistanceSquared = MinLimbReachM * MinLimbReachM;
        for (const RagdollLimbPose& Pose : Record.LimbPoses) {
            MaxLimbDistanceSquared = std::max(
                MaxLimbDistanceSquared,
                static_cast<f32>(Pose.WorldPosition.DistanceSquaredTo(GroundedOrigin))
            );
        }
        const f32 DynamicBoundsRadius = std::sqrt(MaxLimbDistanceSquared) + LimbExtentPaddingM;
        const f32 MaxLinearSpeed = std::sqrt(MaxLinearSpeedSquared);
        const f32 MaxAngularSpeed = std::sqrt(MaxAngularSpeedSquared);

        if (auto* CharacterRun = TargetWorld.RuntimeOf<CharacterControllerRuntimeComponent>(Record.Entity)) {
            const JPH::BodyID PelvisBody = Instance.GetBodyID(0);
            CharacterRun->VelocityMps = PelvisBody.IsInvalid()
                ? core::Vec3{0.0f, 0.0f, 0.0f}
                : FromJoltVec3(BodyInterface.GetLinearVelocity(PelvisBody));
            CharacterRun->HorizontalSpeedMps = 0.0f;
            CharacterRun->IsGrounded = FloorHit.Hit;
        }

        const auto* Ragdoll = TargetWorld.TryGet<RagdollComponent>(Record.Entity);
        auto* RagdollRun = TargetWorld.RuntimeOf<RagdollRuntimeComponent>(Record.Entity);
        if (Ragdoll != nullptr && RagdollRun != nullptr) {
            RagdollRun->State = RagdollState::ActivePhysics;
            RagdollRun->ActiveTimerSec += DeltaSec;
            RagdollRun->MaxLimbLinearSpeedMps = MaxLinearSpeed;
            RagdollRun->CurrentBoundsRadiusM = DynamicBoundsRadius;

            const f32 SettleLinearThreshold = Record.ActiveTuning.SettleLinearSpeedMps;
            const f32 SettleAngularThreshold = Record.ActiveTuning.SettleAngularSpeedRad;
            const bool BelowThreshold =
                (MaxLinearSpeed <= SettleLinearThreshold && MaxAngularSpeed <= SettleAngularThreshold) ||
                !Instance.IsActive();

            if (BelowThreshold && FloorHit.Hit) {
                RagdollRun->SettledTimerSec += DeltaSec;
            } else {
                RagdollRun->SettledTimerSec = 0.0f;
            }

            const f32 MinActive = Record.ActiveTuning.MinActiveDurationSec;
            const f32 SettleDuration = Record.ActiveTuning.SettleRequiredDurationSec;
            if (Ragdoll->AutoRecoverWhenSettled && RagdollRun->ActiveTimerSec >= MinActive &&
                RagdollRun->SettledTimerSec >= SettleDuration) {
                PendingRecoveries.push_back(Record.Entity);
            }
        }
    }

    for (const world::EntityId Entity : PendingRecoveries) {
        (void)Physics.DeactivateRagdollToRecovery(TargetWorld, Entity);
    }
}

void EmitRagdollDebugDraw(
    const JoltSimulationState& Sim,
    PhysicsDebugDrawWorld /*TargetWorld*/,
    world::DebugDrawBuffer& OutDebugDraw,
    const core::WorldPosition64& ViewOrigin,
    const PhysicsDebugDrawSettings& Settings
) {
    if (!Settings.DrawColliders || Sim.RagdollsByEntity.empty()) {
        return;
    }
    const f64 MaxDistanceSquared = Settings.MaxDistance * Settings.MaxDistance;

    const core::Vec4 LimbColor{1.0f, 0.38f, 0.22f, 1.0f};
    for (const auto& [Entity, RecordPtr] : Sim.RagdollsByEntity) {
        const TrackedRagdollRecord& Record = *RecordPtr;
        if (Record.LimbPoses[0].WorldPosition.DistanceSquaredTo(ViewOrigin) > MaxDistanceSquared) {
            continue;
        }
        for (usize Index = 0; Index < RagdollLimbCount; ++Index) {
            const f32 Rad = GetLimbRadius(Record.ActiveTuning, Index);
            OutDebugDraw.AddWireSphere(Record.LimbPoses[Index].WorldPosition, Rad, LimbColor, 8, true, 1);
            const i32 ParentIndex = RagdollPartDescriptions[Index].ParentPartIndex;
            if (ParentIndex >= 0) {
                OutDebugDraw.AddLine(
                    Record.LimbPoses[static_cast<usize>(ParentIndex)].WorldPosition,
                    Record.LimbPoses[Index].WorldPosition,
                    LimbColor,
                    true,
                    1
                );
            }
        }
    }
}

core::Json InspectRagdolls(const JoltSimulationState& Sim, const world::World* OptionalWorld) {
    core::Json Array = core::Json::MakeArray();
    for (const auto& [Entity, RecordPtr] : Sim.RagdollsByEntity) {
        const TrackedRagdollRecord& Record = *RecordPtr;
        std::string_view StateString = "ActivePhysics";
        f32 ActiveSec = 0.0f;
        f32 SettledSec = 0.0f;
        if (OptionalWorld != nullptr) {
            if (const auto* Component = OptionalWorld->TryGet<RagdollRuntimeComponent>(Record.Entity)) {
                StateString = core::EnumName(Component->State);
                ActiveSec = Component->ActiveTimerSec;
                SettledSec = Component->SettledTimerSec;
            }
        }
        Array.PushBack({
            {"entity_index", Record.Entity.Index},
            {"group_id", Record.GroupId},
            {"state", StateString},
            {"active_timer_sec", ActiveSec},
            {"settled_timer_sec", SettledSec},
        });
    }
    return Array;
}

}  // namespace plana::physics

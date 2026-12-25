#include <algorithm>
#include <cmath>
#include <optional>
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

enum class Limb : u8 {
    Hips = 0,
    Chest = 1,
    Head = 2,
    LeftUpperArm = 3,
    LeftLowerArm = 4,
    RightUpperArm = 5,
    RightLowerArm = 6,
    LeftUpperLeg = 7,
    LeftLowerLeg = 8,
    RightUpperLeg = 9,
    RightLowerLeg = 10,
};

// Axes are in the T pose. A swing-twist joint has ConeDeg and TwistDeg, a hinge has MaxBendDeg.
struct RagdollJoint {
    Limb Parent = Limb::Hips;
    core::Degrees RagdollComponent::* ConeDeg = nullptr;
    core::Degrees RagdollComponent::* TwistDeg = nullptr;
    core::Degrees RagdollComponent::* MaxBendDeg = nullptr;
    core::Vec3 ParentAxis = core::Axis::Up;
    core::Vec3 ChildAxis = core::Axis::Up;
    core::Vec3 SecondaryAxis = core::Axis::Forward;
};

struct RagdollPart {
    const char* Name = "";
    asset::HumanoidBoneId Bone = asset::HumanoidBoneId::Hips;
    asset::HumanoidBoneId FallbackBone = asset::HumanoidBoneId::Hips;
    asset::HumanoidBoneId EndBone = asset::HumanoidBoneId::Spine;
    core::Vec3 DefaultStartModel{0.0f};
    core::Vec3 DefaultEndModel{0.0f};
    f32 MassFraction = 0.0f;
    f32 RagdollComponent::* RadiusM = nullptr;
    std::optional<RagdollJoint> Joint;
};

constexpr f32 ShoulderNeutralCos = 0.76604444f;
constexpr f32 ShoulderNeutralSin = -0.64278761f;
constexpr f32 HipNeutralCos = 0.90630779f;
constexpr f32 HipNeutralSin = 0.42261826f;
constexpr f32 SpineNeutralCos = 0.99026807f;
constexpr f32 SpineNeutralSin = 0.13917310f;

// In the order of Limb: a parent stands before its children.
constexpr std::array<RagdollPart, RagdollLimbCount> RagdollParts = {{
    RagdollPart{
        .Name = "Hips",
        .Bone = asset::HumanoidBoneId::Hips,
        .FallbackBone = asset::HumanoidBoneId::Hips,
        .EndBone = asset::HumanoidBoneId::Chest,
        .DefaultStartModel = core::Vec3{0.0f, 0.94f, 0.0f},
        .DefaultEndModel = core::Vec3{0.0f, 1.18f, 0.0f},
        .MassFraction = 0.20f,
        .RadiusM = &RagdollComponent::PelvisRadiusM,
    },
    RagdollPart{
        .Name = "Chest",
        .Bone = asset::HumanoidBoneId::Chest,
        .FallbackBone = asset::HumanoidBoneId::Spine,
        .EndBone = asset::HumanoidBoneId::Head,
        .DefaultStartModel = core::Vec3{0.0f, 1.18f, 0.0f},
        .DefaultEndModel = core::Vec3{0.0f, 1.50f, 0.0f},
        .MassFraction = 0.26f,
        .RadiusM = &RagdollComponent::TorsoRadiusM,
        .Joint = RagdollJoint{
            .Parent = Limb::Hips,
            .ConeDeg = &RagdollComponent::SpineConeDeg,
            .TwistDeg = &RagdollComponent::SpineTwistDeg,
            .ParentAxis = core::Vec3{0.0f, SpineNeutralCos, -SpineNeutralSin},
            .ChildAxis = core::Axis::Up,
            .SecondaryAxis = core::Axis::Forward,
        },
    },
    RagdollPart{
        .Name = "Head",
        .Bone = asset::HumanoidBoneId::Head,
        .FallbackBone = asset::HumanoidBoneId::Neck,
        .EndBone = asset::HumanoidBoneId::Head,
        .DefaultStartModel = core::Vec3{0.0f, 1.50f, 0.0f},
        .DefaultEndModel = core::Vec3{0.0f, 1.72f, 0.0f},
        .MassFraction = 0.08f,
        .RadiusM = &RagdollComponent::HeadRadiusM,
        .Joint = RagdollJoint{
            .Parent = Limb::Chest,
            .ConeDeg = &RagdollComponent::NeckConeDeg,
            .TwistDeg = &RagdollComponent::NeckTwistDeg,
            .ParentAxis = core::Axis::Up,
            .ChildAxis = core::Axis::Up,
            .SecondaryAxis = core::Axis::Forward,
        },
    },
    RagdollPart{
        .Name = "LeftUpperArm",
        .Bone = asset::HumanoidBoneId::LeftUpperArm,
        .FallbackBone = asset::HumanoidBoneId::LeftUpperArm,
        .EndBone = asset::HumanoidBoneId::LeftLowerArm,
        .DefaultStartModel = core::Vec3{-0.18f, 1.44f, 0.0f},
        .DefaultEndModel = core::Vec3{-0.46f, 1.44f, 0.0f},
        .MassFraction = 0.05f,
        .RadiusM = &RagdollComponent::UpperArmRadiusM,
        .Joint = RagdollJoint{
            .Parent = Limb::Chest,
            .ConeDeg = &RagdollComponent::ShoulderConeDeg,
            .TwistDeg = &RagdollComponent::ShoulderTwistDeg,
            .ParentAxis = core::Vec3{-ShoulderNeutralCos, ShoulderNeutralSin, 0.0f},
            .ChildAxis = -core::Axis::Right,
            .SecondaryAxis = core::Axis::Forward,
        },
    },
    RagdollPart{
        .Name = "LeftLowerArm",
        .Bone = asset::HumanoidBoneId::LeftLowerArm,
        .FallbackBone = asset::HumanoidBoneId::LeftLowerArm,
        .EndBone = asset::HumanoidBoneId::LeftHand,
        .DefaultStartModel = core::Vec3{-0.46f, 1.44f, 0.0f},
        .DefaultEndModel = core::Vec3{-0.72f, 1.44f, 0.0f},
        .MassFraction = 0.03f,
        .RadiusM = &RagdollComponent::LowerArmRadiusM,
        .Joint = RagdollJoint{
            .Parent = Limb::LeftUpperArm,
            .MaxBendDeg = &RagdollComponent::ElbowMaxBendDeg,
            .ParentAxis = -core::Axis::Up,
            .ChildAxis = -core::Axis::Up,
            .SecondaryAxis = -core::Axis::Right,
        },
    },
    RagdollPart{
        .Name = "RightUpperArm",
        .Bone = asset::HumanoidBoneId::RightUpperArm,
        .FallbackBone = asset::HumanoidBoneId::RightUpperArm,
        .EndBone = asset::HumanoidBoneId::RightLowerArm,
        .DefaultStartModel = core::Vec3{0.18f, 1.44f, 0.0f},
        .DefaultEndModel = core::Vec3{0.46f, 1.44f, 0.0f},
        .MassFraction = 0.05f,
        .RadiusM = &RagdollComponent::UpperArmRadiusM,
        .Joint = RagdollJoint{
            .Parent = Limb::Chest,
            .ConeDeg = &RagdollComponent::ShoulderConeDeg,
            .TwistDeg = &RagdollComponent::ShoulderTwistDeg,
            .ParentAxis = core::Vec3{ShoulderNeutralCos, ShoulderNeutralSin, 0.0f},
            .ChildAxis = core::Axis::Right,
            .SecondaryAxis = core::Axis::Forward,
        },
    },
    RagdollPart{
        .Name = "RightLowerArm",
        .Bone = asset::HumanoidBoneId::RightLowerArm,
        .FallbackBone = asset::HumanoidBoneId::RightLowerArm,
        .EndBone = asset::HumanoidBoneId::RightHand,
        .DefaultStartModel = core::Vec3{0.46f, 1.44f, 0.0f},
        .DefaultEndModel = core::Vec3{0.72f, 1.44f, 0.0f},
        .MassFraction = 0.03f,
        .RadiusM = &RagdollComponent::LowerArmRadiusM,
        .Joint = RagdollJoint{
            .Parent = Limb::RightUpperArm,
            .MaxBendDeg = &RagdollComponent::ElbowMaxBendDeg,
            .ParentAxis = core::Axis::Up,
            .ChildAxis = core::Axis::Up,
            .SecondaryAxis = core::Axis::Right,
        },
    },
    RagdollPart{
        .Name = "LeftUpperLeg",
        .Bone = asset::HumanoidBoneId::LeftUpperLeg,
        .FallbackBone = asset::HumanoidBoneId::LeftUpperLeg,
        .EndBone = asset::HumanoidBoneId::LeftLowerLeg,
        .DefaultStartModel = core::Vec3{-0.10f, 0.92f, 0.0f},
        .DefaultEndModel = core::Vec3{-0.10f, 0.50f, 0.0f},
        .MassFraction = 0.09f,
        .RadiusM = &RagdollComponent::UpperLegRadiusM,
        .Joint = RagdollJoint{
            .Parent = Limb::Hips,
            .ConeDeg = &RagdollComponent::HipConeDeg,
            .TwistDeg = &RagdollComponent::HipTwistDeg,
            .ParentAxis = core::Vec3{0.0f, -HipNeutralCos, -HipNeutralSin},
            .ChildAxis = -core::Axis::Up,
            .SecondaryAxis = core::Axis::Forward,
        },
    },
    RagdollPart{
        .Name = "LeftLowerLeg",
        .Bone = asset::HumanoidBoneId::LeftLowerLeg,
        .FallbackBone = asset::HumanoidBoneId::LeftLowerLeg,
        .EndBone = asset::HumanoidBoneId::LeftFoot,
        .DefaultStartModel = core::Vec3{-0.10f, 0.50f, 0.0f},
        .DefaultEndModel = core::Vec3{-0.10f, 0.08f, 0.0f},
        .MassFraction = 0.06f,
        .RadiusM = &RagdollComponent::LowerLegRadiusM,
        .Joint = RagdollJoint{
            .Parent = Limb::LeftUpperLeg,
            .MaxBendDeg = &RagdollComponent::KneeMaxBendDeg,
            .ParentAxis = -core::Axis::Right,
            .ChildAxis = -core::Axis::Right,
            .SecondaryAxis = -core::Axis::Up,
        },
    },
    RagdollPart{
        .Name = "RightUpperLeg",
        .Bone = asset::HumanoidBoneId::RightUpperLeg,
        .FallbackBone = asset::HumanoidBoneId::RightUpperLeg,
        .EndBone = asset::HumanoidBoneId::RightLowerLeg,
        .DefaultStartModel = core::Vec3{0.10f, 0.92f, 0.0f},
        .DefaultEndModel = core::Vec3{0.10f, 0.50f, 0.0f},
        .MassFraction = 0.09f,
        .RadiusM = &RagdollComponent::UpperLegRadiusM,
        .Joint = RagdollJoint{
            .Parent = Limb::Hips,
            .ConeDeg = &RagdollComponent::HipConeDeg,
            .TwistDeg = &RagdollComponent::HipTwistDeg,
            .ParentAxis = core::Vec3{0.0f, -HipNeutralCos, -HipNeutralSin},
            .ChildAxis = -core::Axis::Up,
            .SecondaryAxis = core::Axis::Forward,
        },
    },
    RagdollPart{
        .Name = "RightLowerLeg",
        .Bone = asset::HumanoidBoneId::RightLowerLeg,
        .FallbackBone = asset::HumanoidBoneId::RightLowerLeg,
        .EndBone = asset::HumanoidBoneId::RightFoot,
        .DefaultStartModel = core::Vec3{0.10f, 0.50f, 0.0f},
        .DefaultEndModel = core::Vec3{0.10f, 0.08f, 0.0f},
        .MassFraction = 0.06f,
        .RadiusM = &RagdollComponent::LowerLegRadiusM,
        .Joint = RagdollJoint{
            .Parent = Limb::RightUpperLeg,
            .MaxBendDeg = &RagdollComponent::KneeMaxBendDeg,
            .ParentAxis = -core::Axis::Right,
            .ChildAxis = -core::Axis::Right,
            .SecondaryAxis = -core::Axis::Up,
        },
    },
}};

[[nodiscard]] f32 LimbMassKg(const RagdollComponent& Tuning, const RagdollPart& Part) noexcept {
    return std::max(0.5f, Tuning.TotalMassKg * Part.MassFraction);
}

[[nodiscard]] JPH::RefConst<JPH::Shape> BuildLimbSegmentShape(
    JoltSimulationState& Sim,
    const core::Vec3& SegmentLocalVector,
    f32 Radius
) {
    const f32 SafeRadius = std::max(0.025f, Radius);
    const f32 SegmentLength = glm::length(SegmentLocalVector);
    const core::Vec3 UnitDirection = core::SafeNormalize(SegmentLocalVector, core::Axis::Up);
    const core::Vec3 MidLocal = SegmentLocalVector * 0.5f;
    const f32 HalfCylHeight = std::max(0.008f, 0.5f * (SegmentLength - 2.0f * SafeRadius));

    const SurfacePhysicsMaterial* CharacterMaterial =
        Sim.JoltMaterials[static_cast<usize>(SurfaceType::Character)].GetPtr();
    JPH::CapsuleShapeSettings CapSettings(HalfCylHeight, SafeRadius, CharacterMaterial);
    auto CapResult = CapSettings.Create();
    PLANA_VERIFY(CapResult.IsValid(), "Failed to build Jolt Ragdoll CapsuleShape");

    const core::Quat AxisRotation = core::ShortestArcRotation(core::Axis::Up, UnitDirection);
    JPH::RotatedTranslatedShapeSettings OffsetSettings(ToJoltVec3(MidLocal), ToJoltQuat(AxisRotation), CapResult.Get());
    auto OffsetResult = OffsetSettings.Create();
    PLANA_VERIFY(OffsetResult.IsValid(), "Failed to place a Jolt ragdoll capsule");
    return OffsetResult.Get();
}

[[nodiscard]] core::Vec3 BuildOrthogonalUnitAxis(const core::Vec3& UnitPrimary, const core::Vec3& HintAxis) noexcept {
    core::Vec3 Candidate = HintAxis - UnitPrimary * glm::dot(HintAxis, UnitPrimary);
    if (glm::dot(Candidate, Candidate) <= 1e-6f) {
        const core::Vec3 Alt = (std::abs(UnitPrimary.y) < 0.9f) ? core::Axis::Up : -core::Axis::Right;
        Candidate = glm::cross(UnitPrimary, Alt);
    }
    return core::SafeNormalize(Candidate, core::Axis::Up);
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
            .Field("SettleSpeedMps", &RagdollComponent::SettleSpeedMps)
            .Describe(
                "The body lies still below this speed, a root mean square over its mass with turning included; one "
                "forearm that tips over late hardly counts"
            )
            .AtLeast(0.05)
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
            .Field("State", &RagdollRuntimeComponent::State)
            .Field("ActiveTimerSec", &RagdollRuntimeComponent::ActiveTimerSec)
            .Field("SettledTimerSec", &RagdollRuntimeComponent::SettledTimerSec)
            .Field("RecoveryTimerSec", &RagdollRuntimeComponent::RecoveryTimerSec)
            .Field("MaxLimbLinearSpeedMps", &RagdollRuntimeComponent::MaxLimbLinearSpeedMps)
            .Field("CurrentBoundsRadiusM", &RagdollRuntimeComponent::CurrentBoundsRadiusM)
            .Build();
    return Descriptor;
}

void DestroyTrackedRagdoll(JoltSimulationState& Sim, world::EntityId Entity) {
    if (const auto Found = Sim.RagdollsByEntity.find(Entity); Found != Sim.RagdollsByEntity.end()) {
        Found->second->RagdollInstance->RemoveFromPhysicsSystem();
        Sim.RagdollsByEntity.erase(Found);
    }
}

void DestroyAllTrackedRagdolls(JoltSimulationState& Sim) {
    while (!Sim.RagdollsByEntity.empty()) {
        DestroyTrackedRagdoll(Sim, Sim.RagdollsByEntity.begin()->first);
    }
    Sim.Carried.NextRagdollGroupId = 1u;
}

namespace {

[[nodiscard]] JPH::Ref<JPH::Skeleton> BuildRagdollSkeleton() {
    JPH::Ref<JPH::Skeleton> JoltSkeleton = new JPH::Skeleton();
    for (const RagdollPart& Part : RagdollParts) {
        JoltSkeleton->AddJoint(Part.Name, Part.Joint ? static_cast<i32>(Part.Joint->Parent) : -1);
    }
    JoltSkeleton->CalculateParentJointIndices();
    return JoltSkeleton;
}

[[nodiscard]] JPH::Ref<JPH::GroupFilterTable> BuildRagdollGroupFilter() {
    JPH::Ref<JPH::GroupFilterTable> GroupFilter = new JPH::GroupFilterTable(static_cast<JPH::uint>(RagdollLimbCount));
    const auto NeverCollide = [&GroupFilter](Limb First, Limb Second) {
        GroupFilter->DisableCollision(static_cast<u32>(First), static_cast<u32>(Second));
    };
    for (usize Index = 0; Index < RagdollLimbCount; ++Index) {
        if (const std::optional<RagdollJoint>& Joint = RagdollParts[Index].Joint) {
            NeverCollide(static_cast<Limb>(Index), Joint->Parent);
        }
    }
    NeverCollide(Limb::Hips, Limb::Head);
    NeverCollide(Limb::LeftUpperLeg, Limb::RightUpperLeg);
    NeverCollide(Limb::LeftUpperArm, Limb::Hips);
    NeverCollide(Limb::RightUpperArm, Limb::Hips);
    NeverCollide(Limb::LeftUpperArm, Limb::RightUpperArm);
    return GroupFilter;
}

struct ResolvedLimbFrame {
    i32 SkeletonJointIndex = -1;
    core::WorldPosition64 StartWorld{};
    core::WorldPosition64 EndWorld{};
    core::Quat WorldRotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Quat CharacterFromTPoseWorldRotation{1.0f, 0.0f, 0.0f, 0.0f};
};
using ResolvedLimbFrames = std::array<ResolvedLimbFrame, RagdollLimbCount>;

struct PosedBone {
    i32 JointIndex = -1;
    core::Quat TPoseModelRotation{1.0f, 0.0f, 0.0f, 0.0f};
};

[[nodiscard]] std::optional<PosedBone> FindPosedBone(
    const asset::HumanoidAvatarData* Avatar,
    std::span<const core::Mat4> ModelSpaceMatrices,
    asset::HumanoidBoneId Bone
) {
    const i32 JointIndex = Avatar != nullptr ? Avatar->FindJointIndex(Bone) : -1;
    if (JointIndex < 0 || !std::cmp_less(JointIndex, ModelSpaceMatrices.size())) {
        return std::nullopt;
    }
    return PosedBone{
        .JointIndex = JointIndex,
        .TPoseModelRotation = SafeNormalizeQuat(Avatar->Bones[static_cast<usize>(Bone)].TPoseModelRotation),
    };
}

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
        const RagdollPart& Part = RagdollParts[Index];
        const std::optional<PosedBone> Start = FindPosedBone(Avatar, ModelSpaceMatrices, Part.Bone).or_else([&] {
            return FindPosedBone(Avatar, ModelSpaceMatrices, Part.FallbackBone);
        });
        const i32 JointIndex = Start ? Start->JointIndex : -1;
        const core::Quat TPoseModelRotation = Start.value_or(PosedBone{}).TPoseModelRotation;
        const i32 EndJointIndex =
            FindPosedBone(Avatar, ModelSpaceMatrices, Part.EndBone).value_or(PosedBone{}).JointIndex;

        core::Vec3 StartModel = Part.DefaultStartModel * AbsoluteScale;
        core::Quat ModelRotation = TPoseModelRotation;
        if (JointIndex >= 0) {
            const core::Mat4& Matrix = ModelSpaceMatrices[static_cast<usize>(JointIndex)];
            StartModel = core::Vec3{Matrix[3].x, Matrix[3].y, Matrix[3].z} * AbsoluteScale;
            ModelRotation = core::ExtractRotation(Matrix);
        }
        const core::Quat CanonicalDeltaModelRotation =
            SafeNormalizeQuat(ModelRotation * glm::inverse(TPoseModelRotation));

        core::Vec3 EndModel = Part.DefaultEndModel * AbsoluteScale;
        if (Index == static_cast<usize>(Limb::Head) && JointIndex >= 0) {
            EndModel = StartModel + (CanonicalDeltaModelRotation * core::Vec3{0.0f, 0.21f * AbsoluteScale.y, 0.0f});
        } else if (EndJointIndex >= 0 && EndJointIndex != JointIndex) {
            const core::Mat4& EndMatrix = ModelSpaceMatrices[static_cast<usize>(EndJointIndex)];
            EndModel = core::Vec3{EndMatrix[3].x, EndMatrix[3].y, EndMatrix[3].z} * AbsoluteScale;
        } else if (JointIndex >= 0) {
            const core::Vec3 DefaultSpan = (Part.DefaultEndModel - Part.DefaultStartModel) * AbsoluteScale;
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
            .Bone = Part.Bone,
            .SkeletonJointIndex = JointIndex,
            .WorldPosition = Frames[Index].StartWorld,
            .WorldRotation = Frames[Index].WorldRotation,
        };
    }
    return Frames;
}

[[nodiscard]] JPH::Ref<JPH::TwoBodyConstraintSettings> MakeLimbConstraint(
    const RagdollJoint& Joint,
    const ResolvedLimbFrame& Frame,
    const ResolvedLimbFrame& ParentFrame
) {
    const core::Quat ParentBasis = ParentFrame.CharacterFromTPoseWorldRotation;
    const core::Quat ChildBasis = Frame.CharacterFromTPoseWorldRotation;

    const core::Vec3 Axis1 = glm::normalize(ParentBasis * Joint.ParentAxis);
    const core::Vec3 Sec1 = BuildOrthogonalUnitAxis(Axis1, ParentBasis * Joint.SecondaryAxis);
    const core::Vec3 Axis2 = glm::normalize(ChildBasis * Joint.ChildAxis);
    const core::Vec3 Sec2 = BuildOrthogonalUnitAxis(Axis2, ChildBasis * Joint.SecondaryAxis);

    if (Joint.MaxBendDeg == nullptr) {
        JPH::Ref<JPH::SwingTwistConstraintSettings> St = new JPH::SwingTwistConstraintSettings();
        St->mSpace = JPH::EConstraintSpace::WorldSpace;
        St->mPosition1 = ToJoltRVec3(Frame.StartWorld);
        St->mPosition2 = ToJoltRVec3(Frame.StartWorld);
        St->mTwistAxis1 = ToJoltVec3(Axis1);
        St->mTwistAxis2 = ToJoltVec3(Axis2);
        St->mPlaneAxis1 = ToJoltVec3(Sec1);
        St->mPlaneAxis2 = ToJoltVec3(Sec2);
        return St.GetPtr();
    }

    JPH::Ref<JPH::HingeConstraintSettings> Hinge = new JPH::HingeConstraintSettings();
    Hinge->mSpace = JPH::EConstraintSpace::WorldSpace;
    Hinge->mPoint1 = ToJoltRVec3(Frame.StartWorld);
    Hinge->mPoint2 = ToJoltRVec3(Frame.StartWorld);

    Hinge->mHingeAxis1 = ToJoltVec3(Axis1);
    Hinge->mHingeAxis2 = ToJoltVec3(Axis2);
    Hinge->mNormalAxis1 = ToJoltVec3(Sec1);
    Hinge->mNormalAxis2 = ToJoltVec3(Sec2);
    Hinge->mNumPositionStepsOverride = 16;
    return Hinge.GetPtr();
}

void ApplyJointTuning(JPH::Ragdoll& Instance, const RagdollComponent& Tuning) {
    i32 ConstraintIndex = 0;
    for (const RagdollPart& Part : RagdollParts) {
        if (!Part.Joint) {
            continue;
        }
        const RagdollJoint& Joint = *Part.Joint;
        JPH::TwoBodyConstraint* Constraint = Instance.GetConstraint(ConstraintIndex++);
        if (Joint.MaxBendDeg != nullptr) {
            auto& Hinge = static_cast<JPH::HingeConstraint&>(*Constraint);
            Hinge.SetLimits(
                core::ToRadians(Tuning.HingeMinAngleDeg).Value,
                core::ToRadians(Tuning.*Joint.MaxBendDeg).Value
            );
            Hinge.SetMaxFrictionTorque(Tuning.JointMaxFrictionTorqueNm * Tuning.HingeFrictionScale);
            continue;
        }
        auto& SwingTwist = static_cast<JPH::SwingTwistConstraint&>(*Constraint);
        const f32 ConeRad = core::ToRadians(Tuning.*Joint.ConeDeg).Value;
        const f32 TwistRad = core::ToRadians(Tuning.*Joint.TwistDeg).Value;
        SwingTwist.SetNormalHalfConeAngle(ConeRad);
        SwingTwist.SetPlaneHalfConeAngle(ConeRad);
        SwingTwist.SetTwistMinAngle(-TwistRad);
        SwingTwist.SetTwistMaxAngle(TwistRad);
        SwingTwist.SetMaxFrictionTorque(Tuning.JointMaxFrictionTorqueNm);
    }
}

void SetUpRagdollPart(
    JoltSimulationState& Sim,
    const RagdollComponent& Tuning,
    const RagdollPart& Description,
    const ResolvedLimbFrame& Frame,
    const core::Vec3& AbsoluteScale,
    u64 EntityKey,
    const JPH::CollisionGroup& CollisionGroup,
    JPH::RagdollSettings::Part& Part
) {
    const core::Vec3 WorldSegment{Frame.EndWorld.OffsetFrom(Frame.StartWorld)};
    const core::Vec3 LocalSegment = glm::inverse(Frame.WorldRotation) * WorldSegment;
    const f32 Radius = Tuning.*Description.RadiusM * std::max(AbsoluteScale.x, AbsoluteScale.z);

    Part.SetShape(BuildLimbSegmentShape(Sim, LocalSegment, Radius));
    Part.mPosition = ToJoltRVec3(Frame.StartWorld);
    Part.mRotation = ToJoltQuat(Frame.WorldRotation);
    Part.mMotionType = JPH::EMotionType::Dynamic;
    Part.mMotionQuality = JPH::EMotionQuality::LinearCast;
    Part.mObjectLayer = EncodeObjectLayer(CompiledPhysicsLayers::RagdollIndex, BroadPhaseLayers::Moving);
    Part.mUserData = EntityKey;
    Part.mFriction = Tuning.Friction;
    Part.mRestitution = Tuning.Restitution;
    Part.mLinearDamping = Tuning.LinearDampingPerSec;
    Part.mAngularDamping = Tuning.AngularDampingPerSec;
    Part.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
    Part.mMassPropertiesOverride.mMass = LimbMassKg(Tuning, Description);
    Part.mCollisionGroup = CollisionGroup;
}

void ApplyActivationImpulse(
    JoltSimulationState& Sim,
    JPH::Ragdoll& Instance,
    const RagdollComponent& Tuning,
    const core::Vec3& InitialImpulseNs
) {
    // Shares by mass start every limb at one speed, so a push does not spin the body or fling the arms.
    const auto IsTorso = [](usize Index) {
        return Index == static_cast<usize>(Limb::Hips) || Index == static_cast<usize>(Limb::Chest);
    };
    f32 BodyMassKg = 0.0f;
    f32 TorsoMassKg = 0.0f;
    for (usize Index = 0; Index < RagdollLimbCount; ++Index) {
        const f32 MassKg = LimbMassKg(Tuning, RagdollParts[Index]);
        BodyMassKg += MassKg;
        TorsoMassKg += IsTorso(Index) ? MassKg : 0.0f;
    }
    const core::Vec3 BodySpeedMps = InitialImpulseNs * ((1.0f - Tuning.TorsoImpulseFraction) / BodyMassKg);
    const core::Vec3 TorsoSpeedMps = InitialImpulseNs * (Tuning.TorsoImpulseFraction / TorsoMassKg);
    JPH::BodyInterface& BodyInterface = Sim.JoltSystem.GetBodyInterface();
    for (usize Index = 0; Index < RagdollLimbCount; ++Index) {
        const core::Vec3 AddedSpeedMps = IsTorso(Index) ? BodySpeedMps + TorsoSpeedMps : BodySpeedMps;
        BodyInterface.AddImpulse(
            Instance.GetBodyID(static_cast<i32>(Index)),
            ToJoltVec3(AddedSpeedMps * LimbMassKg(Tuning, RagdollParts[Index]))
        );
    }
}

[[nodiscard]] core::Vec3 PelvisForward(const TrackedRagdollRecord& Record) {
    return SafeNormalizeQuat(Record.HipsPose().WorldRotation * glm::inverse(Record.HipsTPoseModelRotation)) *
        core::Axis::Forward;
}

[[nodiscard]] std::optional<f32> FindUprightYaw(const TrackedRagdollRecord& Record) {
    const core::Vec3 Forward = PelvisForward(Record);
    const core::DVec3 Spine =
        Record.LimbPoses[static_cast<usize>(Limb::Chest)].WorldPosition.OffsetFrom(Record.HipsPose().WorldPosition);
    core::Vec2 FacingXz{static_cast<f32>(Spine.x), static_cast<f32>(Spine.z)};
    if (Forward.y >= 0.0f) {
        FacingXz = -FacingXz;
    }
    if (glm::dot(FacingXz, FacingXz) <= 1e-4f) {
        FacingXz = core::Vec2{Forward.x, Forward.z};
    }
    return glm::dot(FacingXz, FacingXz) > 1e-6f ? std::optional<f32>{core::YawOfXz(FacingXz)} : std::nullopt;
}

struct StandingSpot {
    bool OnGround = false;
    core::WorldPosition64 Position{};
};

[[nodiscard]] StandingSpot FindSpotBelowPelvis(const PhysicsWorld& Physics, const TrackedRagdollRecord& Record) {
    constexpr f64 ReachM = 1.25;
    const core::WorldPosition64 Pelvis = Record.HipsPose().WorldPosition;
    RaycastQuery Ray{};
    Ray.Origin = Pelvis;
    Ray.Direction = -core::Axis::Up;
    Ray.MaxDistance = ReachM;
    Ray.Filter.LayerMask = (1u << CompiledPhysicsLayers::DefaultIndex);
    Ray.Filter.IgnoreEntities = std::span<const world::EntityId>(&Record.Entity, 1u);
    if (const RaycastHit Hit = Physics.RaycastClosest(Ray); Hit.Hit) {
        return {.OnGround = true, .Position = Hit.Position};
    }
    return {.Position = Pelvis.Translated(core::Vec3{0.0f, -Record.ActiveTuning.FallbackGroundOffsetM, 0.0f})};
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

    auto Record = std::make_unique<TrackedRagdollRecord>();
    Record->Entity = Entity;
    Record->GroupId = Sim.Carried.NextRagdollGroupId++;
    Record->ActiveTuning = Tuning;
    if (Avatar != nullptr && Avatar->FindJointIndex(asset::HumanoidBoneId::Hips) >= 0) {
        Record->HipsTPoseModelRotation =
            SafeNormalizeQuat(Avatar->Bones[static_cast<usize>(asset::HumanoidBoneId::Hips)].TPoseModelRotation);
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
        SetUpRagdollPart(
            Sim,
            Tuning,
            RagdollParts[Index],
            Frames[Index],
            AbsoluteScale,
            EntityKey,
            CollisionGroup,
            Part
        );
        if (const std::optional<RagdollJoint>& Joint = RagdollParts[Index].Joint) {
            Part.mToParent = MakeLimbConstraint(*Joint, Frames[Index], Frames[static_cast<usize>(Joint->Parent)]);
        }
    }

    Settings->CalculateBodyIndexToConstraintIndex();
    Settings->CalculateConstraintIndexToBodyIdxPair();

    JPH::Ref<JPH::Ragdoll> Instance = Settings->CreateRagdoll(Record->GroupId, EntityKey, &Sim.JoltSystem);
    if (Instance == nullptr) {
        PLANA_LOG_ERROR("Ragdoll of entity {}: Jolt has no free bodies for its limbs", Entity.Pack64());
        return false;
    }

    ApplyJointTuning(*Instance, Tuning);

    SetTrackedCharacterPresence(Sim, Entity, false);
    Sim.StartedRagdolls.insert_or_assign(Entity, InheritedVelocity);
    Instance->AddToPhysicsSystem(JPH::EActivation::Activate);
    Instance->SetLinearAndAngularVelocity(ToJoltVec3(InheritedVelocity), JPH::Vec3::sZero());
    if (glm::dot(InitialImpulseNs, InitialImpulseNs) > 1e-6f) {
        ApplyActivationImpulse(Sim, *Instance, Tuning, InitialImpulseNs);
    }

    Record->RagdollInstance = std::move(Instance);
    Sim.RagdollsByEntity.emplace(Entity, std::move(Record));

    return true;
}

std::span<const RagdollLimbPose> PhysicsWorld::FindRagdollLimbPoses(world::EntityId Entity) const noexcept {
    if (!IsInitialized() || !Entity.IsValid()) {
        return {};
    }
    const auto Found = Impl->Sim->RagdollsByEntity.find(Entity);
    if (Found == Impl->Sim->RagdollsByEntity.end()) {
        return {};
    }
    return Found->second->LimbPoses;
}

namespace {

void StartGettingUp(
    PhysicsWorld& Physics,
    JoltSimulationState& Sim,
    RagdollRecoveryWorld TargetWorld,
    world::EntityId Entity
) {
    const TrackedRagdollRecord& Record = *Sim.RagdollsByEntity.at(Entity);
    const bool FaceDown = PelvisForward(Record).y < 0.0f;
    const core::Quat UprightRotation = glm::angleAxis(FindUprightYaw(Record).value_or(0.0f), core::Axis::Up);
    const core::WorldPosition64 GroundOrigin = FindSpotBelowPelvis(Physics, Record).Position;
    const f32 GetUpDurationSec = Record.ActiveTuning.GetUpDurationSec;
    DestroyTrackedRagdoll(Sim, Entity);

    if (const auto* CurrentTransform = TargetWorld.TryGet<world::TransformComponent>(Entity)) {
        auto Transform = *CurrentTransform;
        Transform.Position = GroundOrigin;
        Transform.Rotation = UprightRotation;
        TargetWorld.Set(Entity, Transform);
    }
    if (auto* RagdollRun = TargetWorld.TryGetOrAddRuntime<RagdollRuntimeComponent>(Entity)) {
        RagdollRun->State = FaceDown ? RagdollState::RecoveringFront : RagdollState::RecoveringBack;
        RagdollRun->SettledTimerSec = 0.0f;
        RagdollRun->RecoveryTimerSec = 0.0f;
        RagdollRun->MaxLimbLinearSpeedMps = 0.0f;
        RagdollRun->CurrentBoundsRadiusM = RagdollDefaultBoundsRadiusM;
    }
    if (auto* CharacterRun = TargetWorld.TryGetOrAddRuntime<CharacterControllerRuntimeComponent>(Entity)) {
        CharacterRun->State = CharacterMovementState::RecoveringFromRagdoll;
        CharacterRun->StateTimerSec = 0.0f;
        CharacterRun->RecoveryDurationSec = GetUpDurationSec;
        CharacterRun->VelocityMps = core::Vec3{0.0f, 0.0f, 0.0f};
        CharacterRun->HorizontalSpeedMps = 0.0f;
        TeleportTrackedCharacter(Sim, Entity, GroundOrigin, UprightRotation);
        SetTrackedCharacterPresence(Sim, Entity, true);
    }
}

void FinishGettingUp(RagdollSourceWorld& TargetWorld, world::EntityId Entity, RagdollRuntimeComponent& RagdollRun) {
    RagdollRun = RagdollRuntimeComponent{};
    if (auto* CharacterRun = TargetWorld.TryGetOrAddRuntime<CharacterControllerRuntimeComponent>(Entity);
        CharacterRun != nullptr && CharacterRun->State == CharacterMovementState::RecoveringFromRagdoll) {
        CharacterRun->State = CharacterMovementState::Grounded;
        CharacterRun->StateTimerSec = 0.0f;
    }
}

void ReturnBodyToCharacter(JoltSimulationState& Sim, RagdollSourceWorld& TargetWorld, world::EntityId Entity) {
    if (auto* RagdollRun = TargetWorld.TryGetOrAddRuntime<RagdollRuntimeComponent>(Entity)) {
        *RagdollRun = RagdollRuntimeComponent{};
    }
    auto* CharacterRun = TargetWorld.TryGetOrAddRuntime<CharacterControllerRuntimeComponent>(Entity);
    if (CharacterRun == nullptr ||
        (CharacterRun->State != CharacterMovementState::Ragdoll &&
         CharacterRun->State != CharacterMovementState::RecoveringFromRagdoll)) {
        return;
    }
    CharacterRun->State = CharacterMovementState::Grounded;
    CharacterRun->StateTimerSec = 0.0f;
    CharacterRun->VelocityMps = core::Vec3{0.0f, 0.0f, 0.0f};
    CharacterRun->HorizontalSpeedMps = 0.0f;
    if (const auto* Transform = TargetWorld.TryGet<world::TransformComponent>(Entity)) {
        TeleportTrackedCharacter(Sim, Entity, Transform->Position, SafeNormalizeQuat(Transform->Rotation));
    }
    SetTrackedCharacterPresence(Sim, Entity, true);
}

void DestroyStaleRagdolls(JoltSimulationState& Sim, RagdollSourceWorld& TargetWorld) {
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
            ReturnBodyToCharacter(Sim, TargetWorld, Entity);
        }
    }
}

void ApplyChangedTuning(JoltSimulationState& Sim, TrackedRagdollRecord& Record, const RagdollComponent& Tuning) {
    const f32 MassScale = Tuning.TotalMassKg / Record.ActiveTuning.TotalMassKg;
    Record.ActiveTuning = Tuning;
    JPH::Ragdoll& Instance = *Record.RagdollInstance;
    for (usize Index = 0; Index < RagdollLimbCount; ++Index) {
        JPH::BodyLockWrite Lock(Sim.JoltSystem.GetBodyLockInterface(), Instance.GetBodyID(static_cast<i32>(Index)));
        if (!Lock.Succeeded()) {
            continue;
        }
        JPH::Body& Body = Lock.GetBody();
        Body.SetFriction(Tuning.Friction);
        Body.SetRestitution(Tuning.Restitution);
        JPH::MotionProperties* Motion = Body.GetMotionProperties();
        if (Motion == nullptr) {
            continue;
        }
        Motion->SetLinearDamping(Tuning.LinearDampingPerSec);
        Motion->SetAngularDamping(Tuning.AngularDampingPerSec);
        Motion->ScaleToMass(MassScale / Motion->GetInverseMass());
    }
    ApplyJointTuning(Instance, Tuning);
    Instance.Activate();
}

struct RagdollMotion {
    f32 MaxLinearSpeedMps = 0.0f;
    f32 MassSpeedMps = 0.0f;  // root mean square over the mass of all limbs, turning included
    core::Vec3 PelvisVelocityMps{0.0f, 0.0f, 0.0f};
    bool Asleep = false;
};

[[nodiscard]] f32 TwiceTurningEnergyJ(const JoltSimulationState& Sim, const JPH::BodyID& BodyId) {
    const JPH::BodyLockRead Lock(Sim.JoltSystem.GetBodyLockInterface(), BodyId);
    if (!Lock.Succeeded()) {
        return 0.0f;
    }
    const JPH::Body& Body = Lock.GetBody();
    const JPH::MotionProperties& Motion = *Body.GetMotionProperties();
    const JPH::Quat InertiaFrame = Body.GetRotation() * Motion.GetInertiaRotation();
    const JPH::Vec3 Turning = InertiaFrame.InverseRotate(Body.GetAngularVelocity());
    return (Turning * Turning / Motion.GetInverseInertiaDiagonal()).ReduceSum();
}

[[nodiscard]] RagdollMotion ReadLimbs(const JoltSimulationState& Sim, TrackedRagdollRecord& Record) {
    const JPH::BodyInterface& BodyInterface = Sim.JoltSystem.GetBodyInterface();
    const JPH::Ragdoll& Instance = *Record.RagdollInstance;
    RagdollMotion Motion;
    Motion.Asleep = !Instance.IsActive();
    f32 MassKg = 0.0f;
    f32 TwiceEnergyJ = 0.0f;
    for (usize Index = 0; Index < RagdollLimbCount; ++Index) {
        const JPH::BodyID BodyId = Instance.GetBodyID(static_cast<i32>(Index));
        JPH::RVec3 JoltPosition{};
        JPH::Quat JoltRotation{};
        BodyInterface.GetPositionAndRotation(BodyId, JoltPosition, JoltRotation);
        Record.LimbPoses[Index].WorldPosition = FromJoltRVec3(JoltPosition);
        Record.LimbPoses[Index].WorldRotation = FromJoltQuat(JoltRotation);

        const core::Vec3 LinearVelocity = FromJoltVec3(BodyInterface.GetLinearVelocity(BodyId));
        Motion.MaxLinearSpeedMps = std::max(Motion.MaxLinearSpeedMps, glm::length(LinearVelocity));
        const f32 LimbKg = LimbMassKg(Record.ActiveTuning, RagdollParts[Index]);
        MassKg += LimbKg;
        TwiceEnergyJ += LimbKg * glm::dot(LinearVelocity, LinearVelocity) + TwiceTurningEnergyJ(Sim, BodyId);
        if (Index == 0) {
            Motion.PelvisVelocityMps = LinearVelocity;
        }
    }
    Motion.MassSpeedMps = std::sqrt(TwiceEnergyJ / MassKg);
    return Motion;
}

[[nodiscard]] f32 FindBoundsRadius(const TrackedRagdollRecord& Record, const core::WorldPosition64& Center) {
    constexpr f32 MinLimbReachM = 1.2f;
    constexpr f32 LimbExtentPaddingM = 0.45f;
    f32 MaxDistanceSquared = MinLimbReachM * MinLimbReachM;
    for (const RagdollLimbPose& Pose : Record.LimbPoses) {
        MaxDistanceSquared =
            std::max(MaxDistanceSquared, static_cast<f32>(Pose.WorldPosition.DistanceSquaredTo(Center)));
    }
    return std::sqrt(MaxDistanceSquared) + LimbExtentPaddingM;
}

void MoveEntityUnderPelvis(
    RagdollRecoveryWorld& TargetWorld,
    const TrackedRagdollRecord& Record,
    const core::WorldPosition64& Position
) {
    if (const auto* CurrentTransform = TargetWorld.TryGet<world::TransformComponent>(Record.Entity)) {
        auto Transform = *CurrentTransform;
        Transform.Position = Position;
        if (const std::optional<f32> Yaw = FindUprightYaw(Record)) {
            Transform.Rotation = glm::angleAxis(*Yaw, core::Axis::Up);
        }
        TargetWorld.Set(Record.Entity, Transform);
    }
}

// Returns true once the ragdoll has lain still for as long as its tuning asks.
[[nodiscard]] bool AdvanceSettling(
    const RagdollComponent& Tuning,
    const RagdollMotion& Motion,
    bool OnGround,
    f32 DeltaSec,
    RagdollRuntimeComponent& RagdollRun
) {
    RagdollRun.ActiveTimerSec += DeltaSec;
    const bool Still = Motion.Asleep || Motion.MassSpeedMps <= Tuning.SettleSpeedMps;
    RagdollRun.SettledTimerSec = Still && OnGround ? RagdollRun.SettledTimerSec + DeltaSec : 0.0f;
    return RagdollRun.ActiveTimerSec >= Tuning.MinActiveDurationSec &&
        RagdollRun.SettledTimerSec >= Tuning.SettleRequiredDurationSec;
}

}  // namespace

void SyncRagdollsFromWorld(
    PhysicsWorld& Physics,
    JoltSimulationState& Sim,
    RagdollSourceWorld TargetWorld,
    f32 FixedDeltaSec
) {
    const f32 DeltaSec = std::max(0.0f, FixedDeltaSec);
    std::set<world::EntityId> Recovers;
    if (DeltaSec > 0.0f) {
        for (const RagdollRecoverRequest& Recover : TargetWorld.TakeRequests<RagdollRecoverRequest>()) {
            Recovers.insert(TargetWorld.Resolve(Recover.Target));
        }
    }
    DestroyStaleRagdolls(Sim, TargetWorld);

    TargetWorld.Each<RagdollComponent, RagdollRuntimeComponent>(
        [&](world::EntityId Entity, const RagdollComponent& Ragdoll, RagdollRuntimeComponent& RagdollRun) {
            if (!Ragdoll.Enabled) {
                if (RagdollRun.State != RagdollState::Inactive) {
                    FinishGettingUp(TargetWorld, Entity, RagdollRun);
                }
                return;
            }
            const auto Active = Sim.RagdollsByEntity.find(Entity);
            if (Active != Sim.RagdollsByEntity.end()) {
                if (Active->second->ActiveTuning != Ragdoll) {
                    ApplyChangedTuning(Sim, *Active->second, Ragdoll);
                }
                if (Recovers.contains(Entity)) {
                    StartGettingUp(Physics, Sim, TargetWorld, Entity);
                }
            } else if (RagdollRun.IsPhysicsActive()) {
                // Runtime state outlives the physics world across Fast Restart; without its limbs a ragdoll cannot
                // settle.
                ReturnBodyToCharacter(Sim, TargetWorld, Entity);
            } else if (RagdollRun.IsRecovering() && DeltaSec > 0.0f) {
                RagdollRun.RecoveryTimerSec += DeltaSec;
                if (RagdollRun.RecoveryTimerSec >= Ragdoll.GetUpDurationSec) {
                    FinishGettingUp(TargetWorld, Entity, RagdollRun);
                }
            }
        }
    );
}

void SyncRagdollsToWorld(
    PhysicsWorld& Physics,
    JoltSimulationState& Sim,
    RagdollRecoveryWorld TargetWorld,
    f32 FixedDeltaSec
) {
    const f32 DeltaSec = std::max(0.0f, FixedDeltaSec);
    std::vector<world::EntityId> Settled;
    for (const auto& [Entity, RecordPtr] : Sim.RagdollsByEntity) {
        if (!TargetWorld.IsAlive(Entity)) {
            continue;
        }
        TrackedRagdollRecord& Record = *RecordPtr;
        const RagdollMotion Motion = ReadLimbs(Sim, Record);
        const StandingSpot Spot = FindSpotBelowPelvis(Physics, Record);
        MoveEntityUnderPelvis(TargetWorld, Record, Spot.Position);

        if (auto* CharacterRun = TargetWorld.TryGetOrAddRuntime<CharacterControllerRuntimeComponent>(Entity)) {
            CharacterRun->VelocityMps = Motion.PelvisVelocityMps;
            CharacterRun->HorizontalSpeedMps = 0.0f;
            CharacterRun->IsGrounded = Spot.OnGround;
        }
        const auto* Ragdoll = TargetWorld.TryGet<RagdollComponent>(Entity);
        auto* RagdollRun = TargetWorld.TryGetOrAddRuntime<RagdollRuntimeComponent>(Entity);
        if (Ragdoll == nullptr || RagdollRun == nullptr) {
            continue;
        }
        RagdollRun->State = RagdollState::ActivePhysics;
        RagdollRun->MaxLimbLinearSpeedMps = Motion.MaxLinearSpeedMps;
        RagdollRun->CurrentBoundsRadiusM = FindBoundsRadius(Record, Spot.Position);
        const bool HasSettled = AdvanceSettling(Record.ActiveTuning, Motion, Spot.OnGround, DeltaSec, *RagdollRun);
        if (HasSettled && Ragdoll->AutoRecoverWhenSettled) {
            Settled.push_back(Entity);
        }
    }
    for (const world::EntityId Entity : Settled) {
        StartGettingUp(Physics, Sim, TargetWorld, Entity);
    }
}

void EmitRagdollDebugDraw(
    const JoltSimulationState& Sim,
    PhysicsDebugDrawWorld,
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
        if (Record.HipsPose().WorldPosition.DistanceSquaredTo(ViewOrigin) > MaxDistanceSquared) {
            continue;
        }
        for (usize Index = 0; Index < RagdollLimbCount; ++Index) {
            const f32 Rad = Record.ActiveTuning.*RagdollParts[Index].RadiusM;
            OutDebugDraw.AddWireSphere(Record.LimbPoses[Index].WorldPosition, Rad, LimbColor, 8, true, 1);
            if (const std::optional<RagdollJoint>& Joint = RagdollParts[Index].Joint) {
                OutDebugDraw.AddLine(
                    Record.LimbPoses[static_cast<usize>(Joint->Parent)].WorldPosition,
                    Record.LimbPoses[Index].WorldPosition,
                    LimbColor,
                    true,
                    1
                );
            }
        }
    }
}

core::Json InspectRagdolls(const JoltSimulationState& Sim, const world::World& TargetWorld) {
    core::Json Array = core::Json::MakeArray();
    for (const auto& [Entity, Record] : Sim.RagdollsByEntity) {
        const auto* RagdollRun = TargetWorld.TryGet<RagdollRuntimeComponent>(Entity);
        const RagdollRuntimeComponent Shown = RagdollRun != nullptr ? *RagdollRun : RagdollRuntimeComponent{};
        Array.PushBack({
            {"entity_index", Entity.Index},
            {"group_id", Record->GroupId},
            {"state", core::EnumName(Shown.State)},
            {"active_timer_sec", Shown.ActiveTimerSec},
            {"settled_timer_sec", Shown.SettledTimerSec},
        });
    }
    return Array;
}

}  // namespace plana::physics

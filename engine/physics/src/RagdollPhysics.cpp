#include <algorithm>
#include <cmath>
#include <format>
#include <nlohmann/json.hpp>
#include <utility>

#include "PhysicsWorldInternal.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/ProfileTuningStoreImpl.h"

namespace plana::physics {

namespace {

[[nodiscard]] std::span<const core::EnumEntry> GetRagdollStateEnumEntries() {
    static const std::array<core::EnumEntry, 4> Entries = {{
        {.Name = "Inactive", .Value = static_cast<i64>(RagdollState::Inactive)},
        {.Name = "ActivePhysics", .Value = static_cast<i64>(RagdollState::ActivePhysics)},
        {.Name = "RecoveringFront", .Value = static_cast<i64>(RagdollState::RecoveringFront)},
        {.Name = "RecoveringBack", .Value = static_cast<i64>(RagdollState::RecoveringBack)},
    }};
    return Entries;
}

enum class LimbConstraintKind : u8 {
    None = 0,
    SwingTwist = 1,
    HingeKnee = 2,
    HingeLeftElbow = 3,
    HingeRightElbow = 4,
};

struct RagdollPartBlueprint {
    const char* Name = "";
    i32 ParentPartIndex = -1;
    asset::HumanoidBoneId Bone = asset::HumanoidBoneId::Hips;
    asset::HumanoidBoneId FallbackBone = asset::HumanoidBoneId::Hips;
    asset::HumanoidBoneId EndBone = asset::HumanoidBoneId::Spine;
    core::Vec3 DefaultStartModel{0.0f, 0.94f, 0.0f};
    core::Vec3 DefaultEndModel{0.0f, 1.16f, 0.0f};
    f32 MassFraction = 0.10f;
    LimbConstraintKind ConstraintKind = LimbConstraintKind::None;
    core::Vec3 ParentTPoseAxis{0.0f, 1.0f, 0.0f};
    core::Vec3 ParentTPoseSecondaryAxis{0.0f, 0.0f, 1.0f};
    core::Vec3 ChildTPoseAxis{0.0f, 1.0f, 0.0f};
    core::Vec3 ChildTPoseSecondaryAxis{0.0f, 0.0f, 1.0f};
};

// Anatomical neutral shoulder cone axis (~40 deg downward A-pose from horizontal T-pose) so
// arms can both hang straight down at the sides and raise above horizontal without cone popping.
constexpr f32 ShoulderNeutralCos = 0.76604444f;
constexpr f32 ShoulderNeutralSin = -0.64278761f;

constexpr std::array<RagdollPartBlueprint, RagdollLimbCount> RagdollBlueprints = {{
    RagdollPartBlueprint{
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
    RagdollPartBlueprint{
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
        .ParentTPoseSecondaryAxis = core::Vec3{0.0f, 0.0f, 1.0f},
        .ChildTPoseAxis = core::Vec3{0.0f, 1.0f, 0.0f},
        .ChildTPoseSecondaryAxis = core::Vec3{0.0f, 0.0f, 1.0f},
    },
    RagdollPartBlueprint{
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
        .ParentTPoseSecondaryAxis = core::Vec3{0.0f, 0.0f, 1.0f},
        .ChildTPoseAxis = core::Vec3{0.0f, 1.0f, 0.0f},
        .ChildTPoseSecondaryAxis = core::Vec3{0.0f, 0.0f, 1.0f},
    },
    RagdollPartBlueprint{
        .Name = "LeftUpperArm",
        .ParentPartIndex = 1,
        .Bone = asset::HumanoidBoneId::LeftUpperArm,
        .FallbackBone = asset::HumanoidBoneId::LeftUpperArm,
        .EndBone = asset::HumanoidBoneId::LeftLowerArm,
        .DefaultStartModel = core::Vec3{0.18f, 1.44f, 0.0f},
        .DefaultEndModel = core::Vec3{0.46f, 1.44f, 0.0f},
        .MassFraction = 0.05f,
        .ConstraintKind = LimbConstraintKind::SwingTwist,
        .ParentTPoseAxis = core::Vec3{ShoulderNeutralCos, ShoulderNeutralSin, 0.0f},
        .ParentTPoseSecondaryAxis = core::Vec3{0.0f, 0.0f, 1.0f},
        .ChildTPoseAxis = core::Vec3{1.0f, 0.0f, 0.0f},
        .ChildTPoseSecondaryAxis = core::Vec3{0.0f, 0.0f, 1.0f},
    },
    RagdollPartBlueprint{
        .Name = "LeftLowerArm",
        .ParentPartIndex = 3,
        .Bone = asset::HumanoidBoneId::LeftLowerArm,
        .FallbackBone = asset::HumanoidBoneId::LeftLowerArm,
        .EndBone = asset::HumanoidBoneId::LeftHand,
        .DefaultStartModel = core::Vec3{0.46f, 1.44f, 0.0f},
        .DefaultEndModel = core::Vec3{0.72f, 1.44f, 0.0f},
        .MassFraction = 0.03f,
        .ConstraintKind = LimbConstraintKind::HingeLeftElbow,
        .ParentTPoseAxis = core::Vec3{0.0f, -1.0f, 0.0f},
        .ParentTPoseSecondaryAxis = core::Vec3{1.0f, 0.0f, 0.0f},
        .ChildTPoseAxis = core::Vec3{0.0f, -1.0f, 0.0f},
        .ChildTPoseSecondaryAxis = core::Vec3{1.0f, 0.0f, 0.0f},
    },
    RagdollPartBlueprint{
        .Name = "RightUpperArm",
        .ParentPartIndex = 1,
        .Bone = asset::HumanoidBoneId::RightUpperArm,
        .FallbackBone = asset::HumanoidBoneId::RightUpperArm,
        .EndBone = asset::HumanoidBoneId::RightLowerArm,
        .DefaultStartModel = core::Vec3{-0.18f, 1.44f, 0.0f},
        .DefaultEndModel = core::Vec3{-0.46f, 1.44f, 0.0f},
        .MassFraction = 0.05f,
        .ConstraintKind = LimbConstraintKind::SwingTwist,
        .ParentTPoseAxis = core::Vec3{-ShoulderNeutralCos, ShoulderNeutralSin, 0.0f},
        .ParentTPoseSecondaryAxis = core::Vec3{0.0f, 0.0f, 1.0f},
        .ChildTPoseAxis = core::Vec3{-1.0f, 0.0f, 0.0f},
        .ChildTPoseSecondaryAxis = core::Vec3{0.0f, 0.0f, 1.0f},
    },
    RagdollPartBlueprint{
        .Name = "RightLowerArm",
        .ParentPartIndex = 5,
        .Bone = asset::HumanoidBoneId::RightLowerArm,
        .FallbackBone = asset::HumanoidBoneId::RightLowerArm,
        .EndBone = asset::HumanoidBoneId::RightHand,
        .DefaultStartModel = core::Vec3{-0.46f, 1.44f, 0.0f},
        .DefaultEndModel = core::Vec3{-0.72f, 1.44f, 0.0f},
        .MassFraction = 0.03f,
        .ConstraintKind = LimbConstraintKind::HingeRightElbow,
        .ParentTPoseAxis = core::Vec3{0.0f, 1.0f, 0.0f},
        .ParentTPoseSecondaryAxis = core::Vec3{-1.0f, 0.0f, 0.0f},
        .ChildTPoseAxis = core::Vec3{0.0f, 1.0f, 0.0f},
        .ChildTPoseSecondaryAxis = core::Vec3{-1.0f, 0.0f, 0.0f},
    },
    RagdollPartBlueprint{
        .Name = "LeftUpperLeg",
        .ParentPartIndex = 0,
        .Bone = asset::HumanoidBoneId::LeftUpperLeg,
        .FallbackBone = asset::HumanoidBoneId::LeftUpperLeg,
        .EndBone = asset::HumanoidBoneId::LeftLowerLeg,
        .DefaultStartModel = core::Vec3{0.10f, 0.92f, 0.0f},
        .DefaultEndModel = core::Vec3{0.10f, 0.50f, 0.0f},
        .MassFraction = 0.09f,
        .ConstraintKind = LimbConstraintKind::SwingTwist,
        .ParentTPoseAxis = core::Vec3{0.0f, -1.0f, 0.0f},
        .ParentTPoseSecondaryAxis = core::Vec3{0.0f, 0.0f, 1.0f},
        .ChildTPoseAxis = core::Vec3{0.0f, -1.0f, 0.0f},
        .ChildTPoseSecondaryAxis = core::Vec3{0.0f, 0.0f, 1.0f},
    },
    RagdollPartBlueprint{
        .Name = "LeftLowerLeg",
        .ParentPartIndex = 7,
        .Bone = asset::HumanoidBoneId::LeftLowerLeg,
        .FallbackBone = asset::HumanoidBoneId::LeftLowerLeg,
        .EndBone = asset::HumanoidBoneId::LeftFoot,
        .DefaultStartModel = core::Vec3{0.10f, 0.50f, 0.0f},
        .DefaultEndModel = core::Vec3{0.10f, 0.08f, 0.0f},
        .MassFraction = 0.06f,
        .ConstraintKind = LimbConstraintKind::HingeKnee,
        .ParentTPoseAxis = core::Vec3{1.0f, 0.0f, 0.0f},
        .ParentTPoseSecondaryAxis = core::Vec3{0.0f, -1.0f, 0.0f},
        .ChildTPoseAxis = core::Vec3{1.0f, 0.0f, 0.0f},
        .ChildTPoseSecondaryAxis = core::Vec3{0.0f, -1.0f, 0.0f},
    },
    RagdollPartBlueprint{
        .Name = "RightUpperLeg",
        .ParentPartIndex = 0,
        .Bone = asset::HumanoidBoneId::RightUpperLeg,
        .FallbackBone = asset::HumanoidBoneId::RightUpperLeg,
        .EndBone = asset::HumanoidBoneId::RightLowerLeg,
        .DefaultStartModel = core::Vec3{-0.10f, 0.92f, 0.0f},
        .DefaultEndModel = core::Vec3{-0.10f, 0.50f, 0.0f},
        .MassFraction = 0.09f,
        .ConstraintKind = LimbConstraintKind::SwingTwist,
        .ParentTPoseAxis = core::Vec3{0.0f, -1.0f, 0.0f},
        .ParentTPoseSecondaryAxis = core::Vec3{0.0f, 0.0f, 1.0f},
        .ChildTPoseAxis = core::Vec3{0.0f, -1.0f, 0.0f},
        .ChildTPoseSecondaryAxis = core::Vec3{0.0f, 0.0f, 1.0f},
    },
    RagdollPartBlueprint{
        .Name = "RightLowerLeg",
        .ParentPartIndex = 9,
        .Bone = asset::HumanoidBoneId::RightLowerLeg,
        .FallbackBone = asset::HumanoidBoneId::RightLowerLeg,
        .EndBone = asset::HumanoidBoneId::RightFoot,
        .DefaultStartModel = core::Vec3{-0.10f, 0.50f, 0.0f},
        .DefaultEndModel = core::Vec3{-0.10f, 0.08f, 0.0f},
        .MassFraction = 0.06f,
        .ConstraintKind = LimbConstraintKind::HingeKnee,
        .ParentTPoseAxis = core::Vec3{1.0f, 0.0f, 0.0f},
        .ParentTPoseSecondaryAxis = core::Vec3{0.0f, -1.0f, 0.0f},
        .ChildTPoseAxis = core::Vec3{1.0f, 0.0f, 0.0f},
        .ChildTPoseSecondaryAxis = core::Vec3{0.0f, -1.0f, 0.0f},
    },
}};

[[nodiscard]] f32 GetLimbRadius(const RagdollTuningParams& Tuning, usize PartIndex) noexcept {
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

[[nodiscard]] core::Quat ExtractMatrixRotation(const core::Mat4& Matrix) noexcept {
    core::Vec3 Column0{Matrix[0].x, Matrix[0].y, Matrix[0].z};
    core::Vec3 Column1{Matrix[1].x, Matrix[1].y, Matrix[1].z};
    core::Vec3 Column2{Matrix[2].x, Matrix[2].y, Matrix[2].z};
    const f32 Length0 = glm::length(Column0);
    const f32 Length1 = glm::length(Column1);
    const f32 Length2 = glm::length(Column2);
    if (Length0 <= 1e-5f || Length1 <= 1e-5f || Length2 <= 1e-5f) {
        return core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    Column0 /= Length0;
    Column1 /= Length1;
    Column2 /= Length2;
    const core::Mat3 RotationMatrix{Column0, Column1, Column2};
    return SafeNormalizeQuat(glm::quat_cast(RotationMatrix));
}

[[nodiscard]] core::Vec3 BuildOrthogonalUnitAxis(const core::Vec3& UnitPrimary, const core::Vec3& HintAxis) noexcept {
    core::Vec3 Candidate = HintAxis - UnitPrimary * glm::dot(HintAxis, UnitPrimary);
    f32 LengthSquared = glm::dot(Candidate, Candidate);
    if (LengthSquared <= 1e-6f) {
        const core::Vec3 Alt =
            (std::abs(UnitPrimary.y) < 0.9f) ? core::Vec3{0.0f, 1.0f, 0.0f} : core::Vec3{1.0f, 0.0f, 0.0f};
        Candidate = glm::cross(UnitPrimary, Alt);
        LengthSquared = glm::dot(Candidate, Candidate);
    }
    return (LengthSquared > 1e-8f) ? (Candidate / std::sqrt(LengthSquared)) : core::Vec3{0.0f, 1.0f, 0.0f};
}

}  // namespace

const char* RagdollStateToString(RagdollState State) noexcept {
    switch (State) {
        case RagdollState::Inactive:
            return "Inactive";
        case RagdollState::ActivePhysics:
            return "ActivePhysics";
        case RagdollState::RecoveringFront:
            return "RecoveringFront";
        case RagdollState::RecoveringBack:
            return "RecoveringBack";
        default:
            return "Unknown";
    }
}

const core::TypeDescriptor& RagdollTuningParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<RagdollTuningParams>(
            "RagdollTuningParams",
            "Declarative Jolt Ragdoll limb dimensions, SwingTwist/Hinge joint limits, and settle "
            "thresholds."
        )
            .Field("TotalMassKg", &RagdollTuningParams::TotalMassKg)
            .Field("LinearDamping", &RagdollTuningParams::LinearDamping)
            .Field("AngularDamping", &RagdollTuningParams::AngularDamping)
            .Field("Friction", &RagdollTuningParams::Friction)
            .Field("Restitution", &RagdollTuningParams::Restitution)
            .Field("JointMaxFrictionTorqueNm", &RagdollTuningParams::JointMaxFrictionTorqueNm)
            .Field("PelvisRadiusM", &RagdollTuningParams::PelvisRadiusM)
            .Field("TorsoRadiusM", &RagdollTuningParams::TorsoRadiusM)
            .Field("HeadRadiusM", &RagdollTuningParams::HeadRadiusM)
            .Field("UpperArmRadiusM", &RagdollTuningParams::UpperArmRadiusM)
            .Field("LowerArmRadiusM", &RagdollTuningParams::LowerArmRadiusM)
            .Field("UpperLegRadiusM", &RagdollTuningParams::UpperLegRadiusM)
            .Field("LowerLegRadiusM", &RagdollTuningParams::LowerLegRadiusM)
            .Field("SpineConeDeg", &RagdollTuningParams::SpineConeDeg)
            .Field("SpineTwistDeg", &RagdollTuningParams::SpineTwistDeg)
            .Field("NeckConeDeg", &RagdollTuningParams::NeckConeDeg)
            .Field("NeckTwistDeg", &RagdollTuningParams::NeckTwistDeg)
            .Field("ShoulderConeDeg", &RagdollTuningParams::ShoulderConeDeg)
            .Field("ShoulderTwistDeg", &RagdollTuningParams::ShoulderTwistDeg)
            .Field("ElbowMaxBendDeg", &RagdollTuningParams::ElbowMaxBendDeg)
            .Field("HipConeDeg", &RagdollTuningParams::HipConeDeg)
            .Field("HipTwistDeg", &RagdollTuningParams::HipTwistDeg)
            .Field("KneeMaxBendDeg", &RagdollTuningParams::KneeMaxBendDeg)
            .Field("HingeMinAngleDeg", &RagdollTuningParams::HingeMinAngleDeg)
            .Field("HingeFrictionScale", &RagdollTuningParams::HingeFrictionScale)
            .Field("TorsoImpulseFraction", &RagdollTuningParams::TorsoImpulseFraction)
            .Field("FallbackGroundOffsetM", &RagdollTuningParams::FallbackGroundOffsetM)
            .Field("MinActiveDurationSec", &RagdollTuningParams::MinActiveDurationSec)
            .Field("SettleLinearSpeedMps", &RagdollTuningParams::SettleLinearSpeedMps)
            .Field("SettleAngularSpeedRad", &RagdollTuningParams::SettleAngularSpeedRad)
            .Field("SettleRequiredDurationSec", &RagdollTuningParams::SettleRequiredDurationSec)
            .Field("GetUpDurationSec", &RagdollTuningParams::GetUpDurationSec)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& RagdollComponent::DescribeType() {
    constexpr core::FieldFlags TelemetryFlags = core::FieldFlags::Inspectable;
    constexpr core::FieldFlags CommandFlags = core::FieldFlags::Inspectable | core::FieldFlags::LiveTunable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<RagdollComponent>(
            "Ragdoll",
            "Humanoid Jolt Ragdoll physical simulation, requested activation, and get-up recovery."
        )
            .Field("Enabled", &RagdollComponent::Enabled)
            .Field("TuningProfile", &RagdollComponent::TuningProfile)
            .Field("AutoRecoverWhenSettled", &RagdollComponent::AutoRecoverWhenSettled)
            .Field("TriggerRequested", &RagdollComponent::TriggerRequested, CommandFlags)
            .Field("RecoverRequested", &RagdollComponent::RecoverRequested, CommandFlags)
            .Field("PendingImpulseNs", &RagdollComponent::PendingImpulseNs, CommandFlags)
            .EnumField("State", &RagdollComponent::State, GetRagdollStateEnumEntries(), TelemetryFlags)
            .Field("ActiveTimerSec", &RagdollComponent::ActiveTimerSec, TelemetryFlags)
            .Field("SettledTimerSec", &RagdollComponent::SettledTimerSec, TelemetryFlags)
            .Field("RecoveryTimerSec", &RagdollComponent::RecoveryTimerSec, TelemetryFlags)
            .Field("MaxLimbLinearSpeedMps", &RagdollComponent::MaxLimbLinearSpeedMps, TelemetryFlags)
            .Field("CurrentBoundsRadiusM", &RagdollComponent::CurrentBoundsRadiusM, TelemetryFlags)
            .Build();
    return Descriptor;
}

bool RagdollTuningTraits::Validate(const Params& Candidate, std::string& OutError) {
    if (Candidate.TotalMassKg < 10.0f || Candidate.PelvisRadiusM < 0.03f || Candidate.TorsoRadiusM < 0.03f ||
        Candidate.HeadRadiusM < 0.03f || Candidate.UpperArmRadiusM < 0.02f || Candidate.LowerArmRadiusM < 0.02f ||
        Candidate.UpperLegRadiusM < 0.02f || Candidate.LowerLegRadiusM < 0.02f ||
        Candidate.SettleLinearSpeedMps <= 0.0f || Candidate.GetUpDurationSec <= 0.0f) {
        OutError = "ragdoll_tuning constraints violated";
        return false;
    }
    return true;
}

void DestroyTrackedRagdoll(JoltSimulationState& Sim, world::EntityId Entity) {
    if (!Entity.IsValid()) {
        return;
    }
    const auto Found = Sim.RagdollsByEntity.find(Entity.Pack64());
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
    std::vector<u64> Keys;
    Keys.reserve(Sim.RagdollsByEntity.size());
    for (const auto& [Key, _] : Sim.RagdollsByEntity) {
        Keys.push_back(Key);
    }
    std::ranges::sort(Keys);
    for (const u64 Key : Keys) {
        DestroyTrackedRagdoll(Sim, world::EntityId::Unpack64(Key));
    }
    Sim.NextRagdollGroupId = 1u;
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
bool PhysicsWorld::ActivateRagdoll(
    world::World& TargetWorld,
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
    auto* Ragdoll = TargetWorld.TryGet<RagdollComponent>(Entity);
    if (Ragdoll != nullptr && !Ragdoll->Enabled) {
        return false;
    }

    JoltSimulationState& Sim = *Impl->Sim;
    DestroyTrackedRagdoll(Sim, Entity);

    const std::string ProfileName = (Ragdoll != nullptr) ? Ragdoll->TuningProfile : "default";
    const RagdollTuningParams& Tuning = Impl->RagdollTuning.GetProfile(ProfileName);
    const core::WorldPosition64 EntityOrigin = Transform->Position;
    const core::Quat EntityRotation = SafeNormalizeQuat(Transform->Rotation);
    const core::Vec3 AbsoluteScale = glm::max(glm::abs(Transform->Scale), core::Vec3{0.01f});

    // Suspend CharacterVirtual cleanly when Ragdoll takes over physics ownership.
    if (auto* Character = TargetWorld.TryGet<CharacterControllerComponent>(Entity)) {
        Character->ExternalControlActive = false;
        Character->State = CharacterMovementState::Ragdoll;
        Character->StateTimerSec = 0.0f;
        Character->IsGrounded = false;
        Character->Velocity = InheritedVelocity;
        SetTrackedCharacterPresence(Sim, Entity, false);
    }

    auto Record = std::make_unique<TrackedRagdollRecord>();
    Record->Entity = Entity;
    Record->GroupId = Sim.NextRagdollGroupId++;
    Record->ProfileName = ProfileName;
    Record->ActiveTuning = Tuning;
    Record->AppliedTuningRevision = Impl->RagdollTuning.GetRevision();
    Record->ReferenceHipsHeightM = (Avatar != nullptr && Avatar->ReferenceHipsHeightM > 0.15f)
        ? (Avatar->ReferenceHipsHeightM * AbsoluteScale.y)
        : (0.94f * AbsoluteScale.y);

    JPH::Ref<JPH::Skeleton> JoltSkeleton = new JPH::Skeleton();
    for (usize Index = 0; Index < RagdollLimbCount; ++Index) {
        (void)JoltSkeleton->AddJoint(RagdollBlueprints[Index].Name, RagdollBlueprints[Index].ParentPartIndex);
    }
    JoltSkeleton->CalculateParentJointIndices();

    JPH::Ref<JPH::GroupFilterTable> GroupFilter = new JPH::GroupFilterTable(static_cast<JPH::uint>(RagdollLimbCount));
    for (usize Index = 0; Index < RagdollLimbCount; ++Index) {
        const i32 ParentIndex = RagdollBlueprints[Index].ParentPartIndex;
        if (ParentIndex >= 0) {
            GroupFilter->DisableCollision(
                static_cast<JPH::CollisionGroup::SubGroupID>(Index),
                static_cast<JPH::CollisionGroup::SubGroupID>(ParentIndex)
            );
        }
    }
    // Disable overlapping torso/pelvis/thigh/shoulder pairs so adjacent limbs never bind.
    GroupFilter->DisableCollision(0u, 2u);
    GroupFilter->DisableCollision(7u, 9u);
    GroupFilter->DisableCollision(3u, 0u);
    GroupFilter->DisableCollision(5u, 0u);
    GroupFilter->DisableCollision(3u, 5u);

    struct ResolvedLimbFrame {
        i32 SkeletonJointIndex = -1;
        core::WorldPosition64 StartWorld{};
        core::WorldPosition64 EndWorld{};
        core::Quat WorldRotation{1.0f, 0.0f, 0.0f, 0.0f};
        core::Quat CharacterFromTPoseWorldRotation{1.0f, 0.0f, 0.0f, 0.0f};
    };
    std::array<ResolvedLimbFrame, RagdollLimbCount> Frames{};

    const auto ResolveBoneJointAndTPose =
        [&](asset::HumanoidBoneId Primary, asset::HumanoidBoneId Fallback, core::Quat& OutTPoseRotation) -> i32 {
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
    };

    if (Avatar != nullptr && Avatar->FindJointIndex(asset::HumanoidBoneId::Hips) >= 0) {
        Record->HipsTPoseModelRotation =
            SafeNormalizeQuat(Avatar->Bones[static_cast<usize>(asset::HumanoidBoneId::Hips)].TPoseModelRotation);
    } else {
        Record->HipsTPoseModelRotation = core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }

    for (usize Index = 0; Index < RagdollLimbCount; ++Index) {
        const RagdollPartBlueprint& BroadPhase = RagdollBlueprints[Index];
        core::Quat TPoseModelRotation{1.0f, 0.0f, 0.0f, 0.0f};
        core::Quat UnusedEndTPose{1.0f, 0.0f, 0.0f, 0.0f};
        const i32 JointIndex = ResolveBoneJointAndTPose(BroadPhase.Bone, BroadPhase.FallbackBone, TPoseModelRotation);
        const i32 EndJointIndex = ResolveBoneJointAndTPose(BroadPhase.EndBone, BroadPhase.EndBone, UnusedEndTPose);
        Record->LimbTPoseModelRotations[Index] = TPoseModelRotation;

        core::Vec3 StartModel = BroadPhase.DefaultStartModel * AbsoluteScale;
        core::Quat ModelRotation = TPoseModelRotation;
        if (JointIndex >= 0) {
            const core::Mat4& Matrix = ModelSpaceMatrices[static_cast<usize>(JointIndex)];
            StartModel = core::Vec3{Matrix[3].x, Matrix[3].y, Matrix[3].z} * AbsoluteScale;
            ModelRotation = ExtractMatrixRotation(Matrix);
        }
        const core::Quat CanonicalDeltaModelRotation =
            SafeNormalizeQuat(ModelRotation * glm::inverse(TPoseModelRotation));

        core::Vec3 EndModel = BroadPhase.DefaultEndModel * AbsoluteScale;
        if (Index == 2u && JointIndex >= 0) {
            // Extend head capsule toward crown along canonical character +Y (compensated for rig bone roll).
            EndModel = StartModel + (CanonicalDeltaModelRotation * core::Vec3{0.0f, 0.21f * AbsoluteScale.y, 0.0f});
        } else if (EndJointIndex >= 0 && EndJointIndex != JointIndex) {
            const core::Mat4& EndMatrix = ModelSpaceMatrices[static_cast<usize>(EndJointIndex)];
            EndModel = core::Vec3{EndMatrix[3].x, EndMatrix[3].y, EndMatrix[3].z} * AbsoluteScale;
        } else if (JointIndex >= 0) {
            const core::Vec3 DefaultSpan = (BroadPhase.DefaultEndModel - BroadPhase.DefaultStartModel) * AbsoluteScale;
            EndModel = StartModel + (CanonicalDeltaModelRotation * DefaultSpan);
        }

        Frames[Index] = ResolvedLimbFrame{
            .SkeletonJointIndex = JointIndex,
            .StartWorld = EntityOrigin.Translated(EntityRotation * StartModel),
            .EndWorld = EntityOrigin.Translated(EntityRotation * EndModel),
            .WorldRotation = SafeNormalizeQuat(EntityRotation * ModelRotation),
            .CharacterFromTPoseWorldRotation = SafeNormalizeQuat(EntityRotation * CanonicalDeltaModelRotation),
        };
        Record->LimbPoses[Index] = RagdollLimbPose{
            .Bone = BroadPhase.Bone,
            .SkeletonJointIndex = JointIndex,
            .WorldPosition = Frames[Index].StartWorld,
            .WorldRotation = Frames[Index].WorldRotation,
        };
    }

    JPH::Ref<JPH::RagdollSettings> Settings = new JPH::RagdollSettings();
    Settings->mSkeleton = JoltSkeleton;
    Settings->mParts.resize(RagdollLimbCount);

    const u64 EntityKey = Entity.Pack64();

    for (usize Index = 0; Index < RagdollLimbCount; ++Index) {
        const RagdollPartBlueprint& BroadPhase = RagdollBlueprints[Index];
        const ResolvedLimbFrame& Frame = Frames[Index];
        const core::DVec3 WorldSegmentD = Frame.EndWorld.OffsetFrom(Frame.StartWorld);
        const core::Vec3 WorldSegment{
            static_cast<f32>(WorldSegmentD.x),
            static_cast<f32>(WorldSegmentD.y),
            static_cast<f32>(WorldSegmentD.z)
        };
        const core::Vec3 LocalSegment = glm::inverse(Frame.WorldRotation) * WorldSegment;
        const f32 Radius = GetLimbRadius(Tuning, Index) * std::max(AbsoluteScale.x, AbsoluteScale.z);

        JPH::RagdollSettings::Part& Part = Settings->mParts[Index];
        Part.SetShape(BuildLimbSegmentShape(Sim, LocalSegment, Radius));
        Part.mPosition = ToJoltRVec3(Frame.StartWorld);
        Part.mRotation = ToJoltQuat(Frame.WorldRotation);
        Part.mMotionType = JPH::EMotionType::Dynamic;
        Part.mMotionQuality = JPH::EMotionQuality::LinearCast;
        Part.mObjectLayer = ToObjectLayer(PhysicsLayer::Ragdoll);
        Part.mUserData = EntityKey;
        Part.mFriction = Tuning.Friction;
        Part.mRestitution = std::clamp(Tuning.Restitution, 0.0f, 1.0f);
        Part.mLinearDamping = std::max(0.0f, Tuning.LinearDamping);
        Part.mAngularDamping = std::max(0.0f, Tuning.AngularDamping);
        Part.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
        Part.mMassPropertiesOverride.mMass = std::max(0.5f, Tuning.TotalMassKg * BroadPhase.MassFraction);
        Part.mCollisionGroup =
            JPH::CollisionGroup(GroupFilter, Record->GroupId, static_cast<JPH::CollisionGroup::SubGroupID>(Index));

        if (BroadPhase.ParentPartIndex >= 0) {
            const ResolvedLimbFrame& ParentFrame = Frames[static_cast<usize>(BroadPhase.ParentPartIndex)];
            const core::Quat ParentBasis = ParentFrame.CharacterFromTPoseWorldRotation;
            const core::Quat ChildBasis = Frame.CharacterFromTPoseWorldRotation;

            const core::Vec3 Axis1 = glm::normalize(ParentBasis * BroadPhase.ParentTPoseAxis);
            const core::Vec3 Sec1 = BuildOrthogonalUnitAxis(Axis1, ParentBasis * BroadPhase.ParentTPoseSecondaryAxis);
            const core::Vec3 Axis2 = glm::normalize(ChildBasis * BroadPhase.ChildTPoseAxis);
            const core::Vec3 Sec2 = BuildOrthogonalUnitAxis(Axis2, ChildBasis * BroadPhase.ChildTPoseSecondaryAxis);

            if (BroadPhase.ConstraintKind == LimbConstraintKind::SwingTwist) {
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
                const f32 ConeRad =
                    core::ToRadians(std::clamp(ConeDeg, core::Degrees{5.0f}, core::Degrees{120.0f})).Value;
                const f32 TwistRad =
                    core::ToRadians(std::clamp(TwistDeg, core::Degrees{2.0f}, core::Degrees{90.0f})).Value;
                St->mNormalHalfConeAngle = ConeRad;
                St->mPlaneHalfConeAngle = ConeRad;
                St->mTwistMinAngle = -TwistRad;
                St->mTwistMaxAngle = TwistRad;
                St->mMaxFrictionTorque = std::max(0.0f, Tuning.JointMaxFrictionTorqueNm);
                Part.mToParent = St;
            } else {
                JPH::Ref<JPH::HingeConstraintSettings> Hinge = new JPH::HingeConstraintSettings();
                Hinge->mSpace = JPH::EConstraintSpace::WorldSpace;
                Hinge->mPoint1 = ToJoltRVec3(Frame.StartWorld);
                Hinge->mPoint2 = ToJoltRVec3(Frame.StartWorld);

                core::Degrees MaxBendDeg = Tuning.KneeMaxBendDeg;
                if (BroadPhase.ConstraintKind == LimbConstraintKind::HingeLeftElbow ||
                    BroadPhase.ConstraintKind == LimbConstraintKind::HingeRightElbow) {
                    MaxBendDeg = Tuning.ElbowMaxBendDeg;
                }
                Hinge->mHingeAxis1 = ToJoltVec3(Axis1);
                Hinge->mHingeAxis2 = ToJoltVec3(Axis2);
                Hinge->mNormalAxis1 = ToJoltVec3(Sec1);
                Hinge->mNormalAxis2 = ToJoltVec3(Sec2);
                Hinge->mLimitsMin =
                    core::ToRadians(std::clamp(Tuning.HingeMinAngleDeg, core::Degrees{-20.0f}, core::Degrees{0.0f}))
                        .Value;
                Hinge->mLimitsMax =
                    core::ToRadians(std::clamp(MaxBendDeg, core::Degrees{15.0f}, core::Degrees{160.0f})).Value;
                Hinge->mMaxFrictionTorque =
                    std::max(0.0f, Tuning.JointMaxFrictionTorqueNm * std::clamp(Tuning.HingeFrictionScale, 0.0f, 2.0f));
                // Elbows and knees take hard hits on landing: more position solver steps than the world default keep
                // them from bending backwards past the limit for a tick.
                Hinge->mNumPositionStepsOverride = 16;
                Part.mToParent = Hinge;
            }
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
        const f32 TorsoFraction = std::clamp(Tuning.TorsoImpulseFraction, 0.0f, 1.0f);
        const f32 LimbTotalFraction = 1.0f - TorsoFraction;
        JPH::BodyInterface& BodyInterface = Sim.JoltSystem.GetBodyInterface();
        const JPH::Vec3 TorsoImpulse = ToJoltVec3(InitialImpulseNs * (0.5f * TorsoFraction));
        if (Instance->GetBodyCount() >= 2u) {
            BodyInterface.AddImpulse(Instance->GetBodyID(0), TorsoImpulse);
            BodyInterface.AddImpulse(Instance->GetBodyID(1), TorsoImpulse);
        }
        const JPH::Vec3 PerLimbImpulse =
            ToJoltVec3(InitialImpulseNs * (LimbTotalFraction / static_cast<f32>(RagdollLimbCount)));
        Instance->AddImpulse(PerLimbImpulse);
    }

    Record->Settings = std::move(Settings);
    Record->RagdollInstance = std::move(Instance);
    Sim.RagdollsByEntity.emplace(EntityKey, std::move(Record));

    if (Ragdoll != nullptr) {
        Ragdoll->State = RagdollState::ActivePhysics;
        Ragdoll->TriggerRequested = false;
        Ragdoll->RecoverRequested = false;
        Ragdoll->PendingImpulseNs = core::Vec3{0.0f, 0.0f, 0.0f};
        Ragdoll->ActiveTimerSec = 0.0f;
        Ragdoll->SettledTimerSec = 0.0f;
        Ragdoll->RecoveryTimerSec = 0.0f;
        Ragdoll->MaxLimbLinearSpeedMps = glm::length(InheritedVelocity);
    }
    return true;
}

bool PhysicsWorld::DeactivateRagdollToRecovery(world::World& TargetWorld, world::EntityId Entity) {
    if (!IsInitialized() || !TargetWorld.IsAlive(Entity)) {
        return false;
    }
    JoltSimulationState& Sim = *Impl->Sim;
    const auto Found = Sim.RagdollsByEntity.find(Entity.Pack64());
    if (Found == Sim.RagdollsByEntity.end() || Found->second == nullptr || Found->second->RagdollInstance == nullptr) {
        return false;
    }

    const TrackedRagdollRecord& Record = *Found->second;
    const core::WorldPosition64 PelvisPosition = Record.LimbPoses[0].WorldPosition;
    const core::Quat PelvisRotation = Record.LimbPoses[0].WorldRotation;
    const core::WorldPosition64 ChestPosition = Record.LimbPoses[1].WorldPosition;

    // Convert raw pelvis joint rotation into canonical character space (+Z forward) via T-pose
    // calibration so prone/supine classification is invariant to rig bone roll or VRM 180Y root!
    const core::Quat PelvisCanonicalRotation =
        SafeNormalizeQuat(PelvisRotation * glm::inverse(Record.HipsTPoseModelRotation));
    const core::Vec3 PelvisForwardWorld = PelvisCanonicalRotation * core::Vec3{0.0f, 0.0f, 1.0f};
    const bool IsProneFaceDown = (PelvisForwardWorld.y < 0.0f);

    // Derive upright facing yaw from spine direction (or pelvis forward when vertical).
    const core::DVec3 SpineDelta = ChestPosition.OffsetFrom(PelvisPosition);
    core::Vec2 FacingXz{static_cast<f32>(SpineDelta.x), static_cast<f32>(SpineDelta.z)};
    if (!IsProneFaceDown) {
        FacingXz = -FacingXz;
    }
    if (glm::dot(FacingXz, FacingXz) <= 1e-4f) {
        FacingXz = core::Vec2{PelvisForwardWorld.x, PelvisForwardWorld.z};
    }
    const f32 UprightYaw = (glm::dot(FacingXz, FacingXz) > 1e-6f) ? std::atan2(FacingXz.x, FacingXz.y) : 0.0f;
    const core::Quat UprightRotation = glm::angleAxis(UprightYaw, core::Vec3{0.0f, 1.0f, 0.0f});

    // Snap upright root to supporting floor beneath settled pelvis.
    const f64 GroundFallbackOffset = static_cast<f64>(std::max(0.0f, Record.ActiveTuning.FallbackGroundOffsetM));
    core::WorldPosition64 GroundOrigin{PelvisPosition.X, PelvisPosition.Y - GroundFallbackOffset, PelvisPosition.Z};
    RaycastQuery FloorRay{};
    FloorRay.Origin = PelvisPosition.Translated(core::Vec3{0.0f, 0.85f, 0.0f});
    FloorRay.Direction = core::Vec3{0.0f, -1.0f, 0.0f};
    FloorRay.MaxDistance = 2.60;
    FloorRay.LayerMask = LayerBit(PhysicsLayer::StaticWorld) | LayerBit(PhysicsLayer::DynamicProp) |
        LayerBit(PhysicsLayer::VehicleChassis);
    FloorRay.IgnoreEntity1 = Entity;
    const RaycastHit FloorHit = RaycastClosest(FloorRay);
    if (FloorHit.Hit) {
        GroundOrigin = FloorHit.Position;
    }

    const f32 GetUpDuration = std::max(0.10f, Record.ActiveTuning.GetUpDurationSec);

    DestroyTrackedRagdoll(Sim, Entity);

    if (auto* Transform = TargetWorld.TryGet<world::TransformComponent>(Entity)) {
        Transform->Position = GroundOrigin;
        Transform->Rotation = UprightRotation;
    }

    if (auto* Ragdoll = TargetWorld.TryGet<RagdollComponent>(Entity)) {
        Ragdoll->State = IsProneFaceDown ? RagdollState::RecoveringFront : RagdollState::RecoveringBack;
        Ragdoll->RecoverRequested = false;
        Ragdoll->SettledTimerSec = 0.0f;
        Ragdoll->RecoveryTimerSec = 0.0f;
        Ragdoll->MaxLimbLinearSpeedMps = 0.0f;
        Ragdoll->CurrentBoundsRadiusM = RagdollDefaultBoundsRadiusM;
    }

    if (auto* Character = TargetWorld.TryGet<CharacterControllerComponent>(Entity)) {
        Character->State = CharacterMovementState::RecoveringFromRagdoll;
        Character->StateTimerSec = 0.0f;
        Character->RecoveryDurationSec = GetUpDuration;
        Character->Velocity = core::Vec3{0.0f, 0.0f, 0.0f};
        Character->HorizontalSpeedMps = 0.0f;
        TeleportTrackedCharacter(Sim, Entity, GroundOrigin, UprightRotation);
        SetTrackedCharacterPresence(Sim, Entity, true);
    }

    return true;
}

std::span<const RagdollLimbPose> PhysicsWorld::FindRagdollLimbPoses(world::EntityId Entity) const noexcept {
    if (!IsInitialized() || !Entity.IsValid()) {
        return {};
    }
    const auto Found = Impl->Sim->RagdollsByEntity.find(Entity.Pack64());
    if (Found == Impl->Sim->RagdollsByEntity.end() || Found->second == nullptr) {
        return {};
    }
    return Found->second->LimbPoses;
}

void SyncRagdollsFromWorld(
    PhysicsWorld& Physics,
    PhysicsWorld::ImplState& State,
    JoltSimulationState& Sim,
    world::World& TargetWorld,
    f64 FixedDeltaSec
) {
    const auto DeltaSec = static_cast<f32>(std::max(0.0, FixedDeltaSec));
    std::vector<u64> StaleKeys;
    for (const auto& [Key, _] : Sim.RagdollsByEntity) {
        const world::EntityId Entity = world::EntityId::Unpack64(Key);
        const auto* Ragdoll = TargetWorld.TryGet<RagdollComponent>(Entity);
        if (!TargetWorld.IsAlive(Entity) || Ragdoll == nullptr || !Ragdoll->Enabled) {
            StaleKeys.push_back(Key);
        }
    }
    std::ranges::sort(StaleKeys);
    for (const u64 Key : StaleKeys) {
        const world::EntityId Entity = world::EntityId::Unpack64(Key);
        DestroyTrackedRagdoll(Sim, Entity);
        if (TargetWorld.IsAlive(Entity)) {
            if (auto* MutableRagdoll = TargetWorld.TryGet<RagdollComponent>(Entity)) {
                MutableRagdoll->State = RagdollState::Inactive;
                MutableRagdoll->ActiveTimerSec = 0.0f;
                MutableRagdoll->SettledTimerSec = 0.0f;
                MutableRagdoll->RecoveryTimerSec = 0.0f;
                MutableRagdoll->MaxLimbLinearSpeedMps = 0.0f;
                MutableRagdoll->CurrentBoundsRadiusM = RagdollDefaultBoundsRadiusM;
            }
            if (auto* Character = TargetWorld.TryGet<CharacterControllerComponent>(Entity); Character != nullptr &&
                (Character->State == CharacterMovementState::Ragdoll ||
                 Character->State == CharacterMovementState::RecoveringFromRagdoll)) {
                Character->State = CharacterMovementState::Grounded;
                Character->StateTimerSec = 0.0f;
                Character->Velocity = core::Vec3{0.0f, 0.0f, 0.0f};
                Character->HorizontalSpeedMps = 0.0f;
                if (const auto* Transform = TargetWorld.TryGet<world::TransformComponent>(Entity)) {
                    TeleportTrackedCharacter(Sim, Entity, Transform->Position, SafeNormalizeQuat(Transform->Rotation));
                }
                SetTrackedCharacterPresence(Sim, Entity, true);
            }
        }
    }

    const u64 StoreRevision = State.RagdollTuning.GetRevision();
    TargetWorld.EachDeterministic<RagdollComponent>([&](world::EntityId Entity, RagdollComponent& Ragdoll) {
        if (!Ragdoll.Enabled) {
            if (Ragdoll.State != RagdollState::Inactive) {
                Ragdoll.State = RagdollState::Inactive;
                Ragdoll.ActiveTimerSec = 0.0f;
                Ragdoll.SettledTimerSec = 0.0f;
                Ragdoll.RecoveryTimerSec = 0.0f;
                if (auto* Character = TargetWorld.TryGet<CharacterControllerComponent>(Entity);
                    Character != nullptr && Character->State == CharacterMovementState::RecoveringFromRagdoll) {
                    Character->State = CharacterMovementState::Grounded;
                    Character->StateTimerSec = 0.0f;
                    SetTrackedCharacterPresence(Sim, Entity, true);
                }
            }
            return;
        }
        const auto ActiveIt = Sim.RagdollsByEntity.find(Entity.Pack64());
        if (ActiveIt != Sim.RagdollsByEntity.end() && ActiveIt->second != nullptr) {
            TrackedRagdollRecord& Record = *ActiveIt->second;
            if (Record.AppliedTuningRevision != StoreRevision || Record.ProfileName != Ragdoll.TuningProfile) {
                Record.ProfileName = Ragdoll.TuningProfile;
                Record.ActiveTuning = State.RagdollTuning.GetProfile(Record.ProfileName);
                Record.AppliedTuningRevision = StoreRevision;
                if (Record.RagdollInstance != nullptr) {
                    const RagdollTuningParams& T = Record.ActiveTuning;
                    JPH::Ragdoll& Instance = *Record.RagdollInstance;
                    for (usize Index = 0; Index < std::min(RagdollLimbCount, Instance.GetBodyCount()); ++Index) {
                        const JPH::BodyID BodyId = Instance.GetBodyID(static_cast<int>(Index));
                        JPH::BodyLockWrite Lock(Sim.JoltSystem.GetBodyLockInterface(), BodyId);
                        if (Lock.Succeeded()) {
                            JPH::Body& Body = Lock.GetBody();
                            Body.SetFriction(T.Friction);
                            Body.SetRestitution(std::clamp(T.Restitution, 0.0f, 1.0f));
                            if (JPH::MotionProperties* Mp = Body.GetMotionProperties()) {
                                Mp->SetLinearDamping(std::max(0.0f, T.LinearDamping));
                                Mp->SetAngularDamping(std::max(0.0f, T.AngularDamping));
                                const f32 LimbMass =
                                    std::max(0.5f, T.TotalMassKg * RagdollBlueprints[Index].MassFraction);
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
            if (glm::dot(Ragdoll.PendingImpulseNs, Ragdoll.PendingImpulseNs) > 1e-6f) {
                Physics.AddImpulse(Entity, Ragdoll.PendingImpulseNs);
                Ragdoll.PendingImpulseNs = core::Vec3{0.0f, 0.0f, 0.0f};
            }
            if (Ragdoll.RecoverRequested) {
                Ragdoll.RecoverRequested = false;
                (void)Physics.DeactivateRagdollToRecovery(TargetWorld, Entity);
            }
        } else if (Ragdoll.IsRecovering() && DeltaSec > 0.0f) {
            Ragdoll.ActiveTimerSec = std::max(0.0f, Ragdoll.ActiveTimerSec - DeltaSec);
            Ragdoll.RecoveryTimerSec += DeltaSec;
            const f32 GetUpDuration =
                std::max(0.10f, State.RagdollTuning.GetProfile(Ragdoll.TuningProfile).GetUpDurationSec);
            if (Ragdoll.RecoveryTimerSec >= GetUpDuration) {
                Ragdoll.State = RagdollState::Inactive;
                Ragdoll.RecoveryTimerSec = 0.0f;
                if (auto* Character = TargetWorld.TryGet<CharacterControllerComponent>(Entity);
                    Character != nullptr && Character->State == CharacterMovementState::RecoveringFromRagdoll) {
                    Character->State = CharacterMovementState::Grounded;
                    Character->StateTimerSec = 0.0f;
                }
            }
        }
    });
}

void SyncRagdollsToWorld(
    PhysicsWorld& Physics,
    PhysicsWorld::ImplState& /*State*/,
    JoltSimulationState& Sim,
    world::World& TargetWorld,
    f64 FixedDeltaSec
) {
    if (Sim.RagdollsByEntity.empty()) {
        return;
    }

    const auto DeltaSec = static_cast<f32>(std::max(0.0, FixedDeltaSec));
    const JPH::BodyInterface& BodyInterface = Sim.JoltSystem.GetBodyInterface();

    std::vector<u64> SortedKeys;
    SortedKeys.reserve(Sim.RagdollsByEntity.size());
    for (const auto& [Key, _] : Sim.RagdollsByEntity) {
        SortedKeys.push_back(Key);
    }
    std::ranges::sort(SortedKeys);

    std::vector<world::EntityId> PendingRecoveries;

    for (const u64 Key : SortedKeys) {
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
            const JPH::BodyID BodyId = Instance.GetBodyID(static_cast<int>(Index));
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

        // Keep ECS Transform upright under the ragdoll pelvis so CameraRig, LOD, and frustum
        // culling follow the tumbling ragdoll without wild camera roll/pitch!
        const f64 GroundFallbackOffset = static_cast<f64>(std::max(0.0f, Record.ActiveTuning.FallbackGroundOffsetM));
        core::WorldPosition64 GroundedOrigin{
            PelvisPosition.X,
            PelvisPosition.Y - GroundFallbackOffset,
            PelvisPosition.Z
        };
        RaycastQuery FloorRay{};
        FloorRay.Origin = PelvisPosition.Translated(core::Vec3{0.0f, 0.75f, 0.0f});
        FloorRay.Direction = core::Vec3{0.0f, -1.0f, 0.0f};
        FloorRay.MaxDistance = 2.00;
        FloorRay.LayerMask = LayerBit(PhysicsLayer::StaticWorld) | LayerBit(PhysicsLayer::DynamicProp) |
            LayerBit(PhysicsLayer::VehicleChassis);
        FloorRay.IgnoreEntity1 = Record.Entity;
        const RaycastHit FloorHit = Physics.RaycastClosest(FloorRay);
        if (FloorHit.Hit) {
            GroundedOrigin = FloorHit.Position;
        }

        const core::Quat PelvisRotation = Record.LimbPoses[0].WorldRotation;
        const core::Quat PelvisCanonicalRotation =
            SafeNormalizeQuat(PelvisRotation * glm::inverse(Record.HipsTPoseModelRotation));
        const core::Vec3 PelvisForward = PelvisCanonicalRotation * core::Vec3{0.0f, 0.0f, 1.0f};
        const core::DVec3 SpineDelta = ChestPosition.OffsetFrom(PelvisPosition);
        core::Vec2 FacingXz{static_cast<f32>(SpineDelta.x), static_cast<f32>(SpineDelta.z)};
        if (PelvisForward.y >= 0.0f) {
            FacingXz = -FacingXz;
        }
        if (glm::dot(FacingXz, FacingXz) <= 1e-4f) {
            FacingXz = core::Vec2{PelvisForward.x, PelvisForward.z};
        }

        if (auto* Transform = TargetWorld.TryGet<world::TransformComponent>(Record.Entity)) {
            Transform->Position = GroundedOrigin;
            if (glm::dot(FacingXz, FacingXz) > 1e-6f) {
                const f32 Yaw = std::atan2(FacingXz.x, FacingXz.y);
                Transform->Rotation = glm::angleAxis(Yaw, core::Vec3{0.0f, 1.0f, 0.0f});
            }
        }

        // Compute dynamic world bounding sphere radius around Transform.Position so frustum culling
        // never clips splayed ragdoll limbs: the farthest limb origin (at least 1.2 m) plus 0.45 m for the limb's
        // own extent.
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

        if (auto* Character = TargetWorld.TryGet<CharacterControllerComponent>(Record.Entity)) {
            const JPH::BodyID PelvisBody = Instance.GetBodyID(0);
            Character->Velocity = PelvisBody.IsInvalid() ? core::Vec3{0.0f, 0.0f, 0.0f}
                                                         : FromJoltVec3(BodyInterface.GetLinearVelocity(PelvisBody));
            Character->HorizontalSpeedMps = 0.0f;
            Character->IsGrounded = FloorHit.Hit;
        }

        if (auto* Ragdoll = TargetWorld.TryGet<RagdollComponent>(Record.Entity)) {
            Ragdoll->State = RagdollState::ActivePhysics;
            Ragdoll->ActiveTimerSec += DeltaSec;
            Ragdoll->MaxLimbLinearSpeedMps = MaxLinearSpeed;
            Ragdoll->CurrentBoundsRadiusM = DynamicBoundsRadius;

            const f32 SettleLinearThreshold = std::max(0.05f, Record.ActiveTuning.SettleLinearSpeedMps);
            const f32 SettleAngularThreshold = std::max(0.10f, Record.ActiveTuning.SettleAngularSpeedRad);
            const bool BelowThreshold =
                (MaxLinearSpeed <= SettleLinearThreshold && MaxAngularSpeed <= SettleAngularThreshold) ||
                !Instance.IsActive();

            if (BelowThreshold && FloorHit.Hit) {
                Ragdoll->SettledTimerSec += DeltaSec;
            } else {
                Ragdoll->SettledTimerSec = 0.0f;
            }

            const f32 MinActive = std::max(0.10f, Record.ActiveTuning.MinActiveDurationSec);
            const f32 SettleDuration = std::max(0.05f, Record.ActiveTuning.SettleRequiredDurationSec);
            if (Ragdoll->AutoRecoverWhenSettled && Ragdoll->ActiveTimerSec >= MinActive &&
                Ragdoll->SettledTimerSec >= SettleDuration) {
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
    const world::World& /*TargetWorld*/,
    world::DebugDrawBuffer& OutDebugDraw,
    const core::WorldPosition64& ViewOrigin,
    const PhysicsDebugDrawSettings& Settings
) {
    if (!Settings.DrawColliders || Sim.RagdollsByEntity.empty()) {
        return;
    }
    const f64 MaxDistanceSquared = Settings.MaxDistance * Settings.MaxDistance;

    std::vector<u64> SortedKeys;
    SortedKeys.reserve(Sim.RagdollsByEntity.size());
    for (const auto& [Key, _] : Sim.RagdollsByEntity) {
        SortedKeys.push_back(Key);
    }
    std::ranges::sort(SortedKeys);

    const core::Vec4 LimbColor{1.0f, 0.38f, 0.22f, 1.0f};
    for (const u64 Key : SortedKeys) {
        const TrackedRagdollRecord& Record = *Sim.RagdollsByEntity.at(Key);
        if (Record.LimbPoses[0].WorldPosition.DistanceSquaredTo(ViewOrigin) > MaxDistanceSquared) {
            continue;
        }
        for (usize Index = 0; Index < RagdollLimbCount; ++Index) {
            const f32 Rad = GetLimbRadius(Record.ActiveTuning, Index);
            OutDebugDraw.AddWireSphere(Record.LimbPoses[Index].WorldPosition, Rad, LimbColor, 8, true, 1);
            const i32 ParentIndex = RagdollBlueprints[Index].ParentPartIndex;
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

nlohmann::json InspectRagdolls(const JoltSimulationState& Sim, const world::World* OptionalWorld) {
    nlohmann::json Array = nlohmann::json::array();
    std::vector<u64> SortedKeys;
    SortedKeys.reserve(Sim.RagdollsByEntity.size());
    for (const auto& [Key, _] : Sim.RagdollsByEntity) {
        SortedKeys.push_back(Key);
    }
    std::ranges::sort(SortedKeys);

    for (const u64 Key : SortedKeys) {
        const TrackedRagdollRecord& Record = *Sim.RagdollsByEntity.at(Key);
        const char* StateString = "ActivePhysics";
        f32 ActiveSec = 0.0f;
        f32 SettledSec = 0.0f;
        if (OptionalWorld != nullptr) {
            if (const auto* Component = OptionalWorld->TryGet<RagdollComponent>(Record.Entity)) {
                StateString = RagdollStateToString(Component->State);
                ActiveSec = Component->ActiveTimerSec;
                SettledSec = Component->SettledTimerSec;
            }
        }
        Array.push_back({
            {"entity_index", Record.Entity.Index},
            {"profile", Record.ProfileName},
            {"group_id", Record.GroupId},
            {"state", StateString},
            {"active_timer_sec", ActiveSec},
            {"settled_timer_sec", SettledSec},
        });
    }
    return Array;
}

}  // namespace plana::physics

template class plana::world::ProfileTuningStore<plana::physics::RagdollTuningTraits>;

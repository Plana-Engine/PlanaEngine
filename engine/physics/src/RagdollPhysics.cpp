#include <algorithm>
#include <cmath>
#include <format>
#include <nlohmann/json.hpp>
#include <utility>

#include "PhysicsWorldInternal.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"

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

[[nodiscard]] core::Quat RotationFromUnitY(const core::Vec3& TargetUnitDir) noexcept {
    const f32 DotY = std::clamp(TargetUnitDir.y, -1.0f, 1.0f);
    if (DotY > 0.9999f) {
        return core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    if (DotY < -0.9999f) {
        return glm::angleAxis(glm::pi<f32>(), core::Vec3{1.0f, 0.0f, 0.0f});
    }
    const core::Vec3 Axis = glm::normalize(glm::cross(core::Vec3{0.0f, 1.0f, 0.0f}, TargetUnitDir));
    return SafeNormalizeQuat(glm::angleAxis(std::acos(DotY), Axis));
}

[[nodiscard]] JPH::RefConst<JPH::Shape> BuildLimbSegmentShape(
    JoltSimulationState& Sim,
    const core::Vec3& SegmentLocalVec,
    f32 Radius
) {
    const f32 SafeRadius = std::max(0.025f, Radius);
    const f32 SegLen = glm::length(SegmentLocalVec);
    const core::Vec3 UnitDir = (SegLen > 1e-4f) ? (SegmentLocalVec / SegLen) : core::Vec3{0.0f, 1.0f, 0.0f};
    const core::Vec3 MidLocal = SegmentLocalVec * 0.5f;
    const f32 HalfCylHeight = std::max(0.008f, 0.5f * (SegLen - 2.0f * SafeRadius));

    const SurfacePhysicsMaterial* CharMat = Sim.JoltMaterials[static_cast<usize>(SurfaceType::Character)].GetPtr();
    JPH::CapsuleShapeSettings CapSettings(HalfCylHeight, SafeRadius, CharMat);
    auto CapRes = CapSettings.Create();
    PLANA_VERIFY(CapRes.IsValid(), "Failed to build Jolt Ragdoll CapsuleShape");

    const core::Quat AxisRot = RotationFromUnitY(UnitDir);
    JPH::RotatedTranslatedShapeSettings OffsetSettings(ToJoltVec3(MidLocal), ToJoltQuat(AxisRot), CapRes.Get());
    auto OffsetRes = OffsetSettings.Create();
    if (OffsetRes.IsValid()) {
        return OffsetRes.Get();
    }
    return CapRes.Get();
}

[[nodiscard]] core::Quat ExtractMatrixRotation(const core::Mat4& Mat) noexcept {
    core::Vec3 Col0{Mat[0].x, Mat[0].y, Mat[0].z};
    core::Vec3 Col1{Mat[1].x, Mat[1].y, Mat[1].z};
    core::Vec3 Col2{Mat[2].x, Mat[2].y, Mat[2].z};
    const f32 Len0 = glm::length(Col0);
    const f32 Len1 = glm::length(Col1);
    const f32 Len2 = glm::length(Col2);
    if (Len0 <= 1e-5f || Len1 <= 1e-5f || Len2 <= 1e-5f) {
        return core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    Col0 /= Len0;
    Col1 /= Len1;
    Col2 /= Len2;
    const core::Mat3 RotMat{Col0, Col1, Col2};
    return SafeNormalizeQuat(glm::quat_cast(RotMat));
}

[[nodiscard]] core::Vec3 BuildOrthogonalUnitAxis(const core::Vec3& UnitPrimary, const core::Vec3& HintAxis) noexcept {
    core::Vec3 Candidate = HintAxis - UnitPrimary * glm::dot(HintAxis, UnitPrimary);
    f32 LenSq = glm::dot(Candidate, Candidate);
    if (LenSq <= 1e-6f) {
        const core::Vec3 Alt =
            (std::abs(UnitPrimary.y) < 0.9f) ? core::Vec3{0.0f, 1.0f, 0.0f} : core::Vec3{1.0f, 0.0f, 0.0f};
        Candidate = glm::cross(UnitPrimary, Alt);
        LenSq = glm::dot(Candidate, Candidate);
    }
    return (LenSq > 1e-8f) ? (Candidate / std::sqrt(LenSq)) : core::Vec3{0.0f, 1.0f, 0.0f};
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
            .Field("TotalMassKg", "TotalMassKg", &RagdollTuningParams::TotalMassKg)
            .Field("LinearDamping", "LinearDamping", &RagdollTuningParams::LinearDamping)
            .Field("AngularDamping", "AngularDamping", &RagdollTuningParams::AngularDamping)
            .Field("Friction", "Friction", &RagdollTuningParams::Friction)
            .Field("Restitution", "Restitution", &RagdollTuningParams::Restitution)
            .Field(
                "JointMaxFrictionTorqueNm",
                "JointMaxFrictionTorqueNm",
                &RagdollTuningParams::JointMaxFrictionTorqueNm
            )
            .Field("PelvisRadiusM", "PelvisRadiusM", &RagdollTuningParams::PelvisRadiusM)
            .Field("TorsoRadiusM", "TorsoRadiusM", &RagdollTuningParams::TorsoRadiusM)
            .Field("HeadRadiusM", "HeadRadiusM", &RagdollTuningParams::HeadRadiusM)
            .Field("UpperArmRadiusM", "UpperArmRadiusM", &RagdollTuningParams::UpperArmRadiusM)
            .Field("LowerArmRadiusM", "LowerArmRadiusM", &RagdollTuningParams::LowerArmRadiusM)
            .Field("UpperLegRadiusM", "UpperLegRadiusM", &RagdollTuningParams::UpperLegRadiusM)
            .Field("LowerLegRadiusM", "LowerLegRadiusM", &RagdollTuningParams::LowerLegRadiusM)
            .Field("SpineConeDeg", "SpineConeDeg", &RagdollTuningParams::SpineConeDeg)
            .Field("SpineTwistDeg", "SpineTwistDeg", &RagdollTuningParams::SpineTwistDeg)
            .Field("NeckConeDeg", "NeckConeDeg", &RagdollTuningParams::NeckConeDeg)
            .Field("NeckTwistDeg", "NeckTwistDeg", &RagdollTuningParams::NeckTwistDeg)
            .Field("ShoulderConeDeg", "ShoulderConeDeg", &RagdollTuningParams::ShoulderConeDeg)
            .Field("ShoulderTwistDeg", "ShoulderTwistDeg", &RagdollTuningParams::ShoulderTwistDeg)
            .Field("ElbowMaxBendDeg", "ElbowMaxBendDeg", &RagdollTuningParams::ElbowMaxBendDeg)
            .Field("HipConeDeg", "HipConeDeg", &RagdollTuningParams::HipConeDeg)
            .Field("HipTwistDeg", "HipTwistDeg", &RagdollTuningParams::HipTwistDeg)
            .Field("KneeMaxBendDeg", "KneeMaxBendDeg", &RagdollTuningParams::KneeMaxBendDeg)
            .Field("HingeMinAngleDeg", "HingeMinAngleDeg", &RagdollTuningParams::HingeMinAngleDeg)
            .Field("HingeFrictionScale", "HingeFrictionScale", &RagdollTuningParams::HingeFrictionScale)
            .Field(
                "DefaultImpactSpeedThresholdMps",
                "DefaultImpactSpeedThresholdMps",
                &RagdollTuningParams::DefaultImpactSpeedThresholdMps
            )
            .Field(
                "DefaultImpactImpulseThresholdNs",
                "DefaultImpactImpulseThresholdNs",
                &RagdollTuningParams::DefaultImpactImpulseThresholdNs
            )
            .Field(
                "ImpactUpwardPopImpulseNs",
                "ImpactUpwardPopImpulseNs",
                &RagdollTuningParams::ImpactUpwardPopImpulseNs
            )
            .Field("TorsoImpulseFraction", "TorsoImpulseFraction", &RagdollTuningParams::TorsoImpulseFraction)
            .Field("FallbackGroundOffsetM", "FallbackGroundOffsetM", &RagdollTuningParams::FallbackGroundOffsetM)
            .Field("HighImpactLaunchScale", "HighImpactLaunchScale", &RagdollTuningParams::HighImpactLaunchScale)
            .Field("HighImpactUpwardScale", "HighImpactUpwardScale", &RagdollTuningParams::HighImpactUpwardScale)
            .Field("MinActiveDurationSec", "MinActiveDurationSec", &RagdollTuningParams::MinActiveDurationSec)
            .Field("SettleLinearSpeedMps", "SettleLinearSpeedMps", &RagdollTuningParams::SettleLinearSpeedMps)
            .Field("SettleAngularSpeedRad", "SettleAngularSpeedRad", &RagdollTuningParams::SettleAngularSpeedRad)
            .Field(
                "SettleRequiredDurationSec",
                "SettleRequiredDurationSec",
                &RagdollTuningParams::SettleRequiredDurationSec
            )
            .Field("GetUpDurationSec", "GetUpDurationSec", &RagdollTuningParams::GetUpDurationSec)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& RagdollComponent::DescribeType() {
    constexpr core::FieldFlags TelemetryFlags = core::FieldFlags::Inspectable;
    constexpr core::FieldFlags CommandFlags = core::FieldFlags::Inspectable | core::FieldFlags::LiveTunable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<RagdollComponent>(
            "Ragdoll",
            "Humanoid Jolt Ragdoll physical simulation, impact auto-trigger, and get-up recovery."
        )
            .Field("enabled", "Enabled", &RagdollComponent::Enabled)
            .Field("tuning_profile", "TuningProfile", &RagdollComponent::TuningProfile)
            .Field("auto_trigger_on_high_impact", "AutoTriggerOnHighImpact", &RagdollComponent::AutoTriggerOnHighImpact)
            .Field("auto_recover_when_settled", "AutoRecoverWhenSettled", &RagdollComponent::AutoRecoverWhenSettled)
            .Field("trigger_requested", "TriggerRequested", &RagdollComponent::TriggerRequested, CommandFlags)
            .Field("recover_requested", "RecoverRequested", &RagdollComponent::RecoverRequested, CommandFlags)
            .Field("pending_impulse_ns", "PendingImpulseNs", &RagdollComponent::PendingImpulseNs, CommandFlags)
            .EnumField("state", "State", &RagdollComponent::State, GetRagdollStateEnumEntries(), TelemetryFlags)
            .Field("active_timer_sec", "ActiveTimerSec", &RagdollComponent::ActiveTimerSec, TelemetryFlags)
            .Field("settled_timer_sec", "SettledTimerSec", &RagdollComponent::SettledTimerSec, TelemetryFlags)
            .Field("recovery_timer_sec", "RecoveryTimerSec", &RagdollComponent::RecoveryTimerSec, TelemetryFlags)
            .Field(
                "max_limb_linear_speed_mps",
                "MaxLimbLinearSpeedMps",
                &RagdollComponent::MaxLimbLinearSpeedMps,
                TelemetryFlags
            )
            .Field(
                "current_bounds_radius_m",
                "CurrentBoundsRadiusM",
                &RagdollComponent::CurrentBoundsRadiusM,
                TelemetryFlags
            )
            .Build();
    return Descriptor;
}

RagdollTuningStore::RagdollTuningStore() {
    ResetDefaults();
}

void RagdollTuningStore::ResetDefaults() {
    DefaultProfileName = "default";
    Profiles.clear();
    FallbackProfile = RagdollTuningParams{};
    Profiles.emplace("default", FallbackProfile);
    ++Revision;
}

const RagdollTuningParams& RagdollTuningStore::GetProfile(std::string_view ProfileName) const {
    if (!ProfileName.empty()) {
        const auto Found = Profiles.find(std::string(ProfileName));
        if (Found != Profiles.end()) {
            return Found->second;
        }
    }
    const auto DefIt = Profiles.find(DefaultProfileName);
    if (DefIt != Profiles.end()) {
        return DefIt->second;
    }
    return FallbackProfile;
}

bool RagdollTuningStore::HasProfile(std::string_view ProfileName) const {
    return Profiles.find(std::string(ProfileName)) != Profiles.end();
}

void RagdollTuningStore::SetProfile(std::string ProfileName, const RagdollTuningParams& Params) {
    Profiles[std::move(ProfileName)] = Params;
    ++Revision;
}

nlohmann::json RagdollTuningStore::ToJson() const {
    std::vector<std::string> SortedNames;
    SortedNames.reserve(Profiles.size());
    for (const auto& [Name, _] : Profiles) {
        SortedNames.push_back(Name);
    }
    std::ranges::sort(SortedNames);

    nlohmann::json ProfilesJson = nlohmann::json::object();
    for (const std::string& Name : SortedNames) {
        ProfilesJson[Name] = RagdollTuningParams::DescribeType().SerializeToJson(&Profiles.at(Name));
    }
    return nlohmann::json{
        {"schema_version", 1},
        {"default_profile", DefaultProfileName},
        {"profiles", std::move(ProfilesJson)},
    };
}

bool RagdollTuningStore::LoadFromJson(const nlohmann::json& RootJson, std::string& OutError) {
    if (!RootJson.is_object()) {
        OutError = "ragdoll_tuning root must be a JSON object";
        return false;
    }
    RagdollTuningStore Staged = *this;
    Staged.Profiles.clear();
    if (!Staged.PatchFromJson(RootJson, OutError)) {
        return false;
    }
    if (Staged.Profiles.empty()) {
        OutError = "ragdoll_tuning must contain at least one profile";
        return false;
    }
    *this = std::move(Staged);
    ++Revision;
    return true;
}

bool RagdollTuningStore::PatchFromJson(const nlohmann::json& PatchJson, std::string& OutError) {
    if (!PatchJson.is_object()) {
        OutError = "ragdoll_tuning patch must be a JSON object";
        return false;
    }

    std::string NextDefault = DefaultProfileName;
    auto NextProfiles = Profiles;

    const bool HasEnvelope =
        PatchJson.contains("profiles") || PatchJson.contains("default_profile") || PatchJson.contains("schema_version");

    const auto ValidateParams = [&](const RagdollTuningParams& P) -> bool {
        if (P.TotalMassKg < 10.0f || P.PelvisRadiusM < 0.03f || P.TorsoRadiusM < 0.03f || P.HeadRadiusM < 0.03f ||
            P.UpperArmRadiusM < 0.02f || P.LowerArmRadiusM < 0.02f || P.UpperLegRadiusM < 0.02f ||
            P.LowerLegRadiusM < 0.02f || P.SettleLinearSpeedMps <= 0.0f || P.GetUpDurationSec <= 0.0f) {
            OutError = "ragdoll_tuning constraints violated";
            return false;
        }
        return true;
    };

    if (HasEnvelope) {
        for (const auto& [Key, Val] : PatchJson.items()) {
            if (Key == "schema_version") {
                if (!Val.is_number_integer() || Val.get<i32>() != 1) {
                    OutError = "unsupported ragdoll_tuning schema_version";
                    return false;
                }
            } else if (Key == "default_profile") {
                if (!Val.is_string() || Val.get_ref<const std::string&>().empty()) {
                    OutError = "default_profile must be a non-empty string";
                    return false;
                }
                NextDefault = Val.get<std::string>();
            } else if (Key == "profiles") {
                if (!Val.is_object()) {
                    OutError = "'profiles' must be a JSON object";
                    return false;
                }
                for (const auto& [ProfName, ProfPatch] : Val.items()) {
                    RagdollTuningParams Base = FallbackProfile;
                    if (const auto Existing = NextProfiles.find(ProfName); Existing != NextProfiles.end()) {
                        Base = Existing->second;
                    }
                    if (!RagdollTuningParams::DescribeType().PatchFromJson(&Base, ProfPatch, OutError) ||
                        !ValidateParams(Base)) {
                        return false;
                    }
                    NextProfiles[ProfName] = Base;
                }
            } else {
                OutError = std::format("unknown ragdoll_tuning key '{}'", Key);
                return false;
            }
        }
    } else {
        RagdollTuningParams Base = GetProfile(NextDefault);
        if (!RagdollTuningParams::DescribeType().PatchFromJson(&Base, PatchJson, OutError) || !ValidateParams(Base)) {
            return false;
        }
        NextProfiles[NextDefault] = Base;
    }

    DefaultProfileName = std::move(NextDefault);
    Profiles = std::move(NextProfiles);
    if (const auto DefIt = Profiles.find(DefaultProfileName); DefIt != Profiles.end()) {
        FallbackProfile = DefIt->second;
    }
    ++Revision;
    return true;
}

bool RagdollTuningStore::LoadFromFile(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalOrPhysicalPath,
    std::string& OutError
) {
    std::string RawText;
    if (!Vfs.ReadText(LogicalOrPhysicalPath, RawText)) {
        OutError = std::format("failed reading '{}'", LogicalOrPhysicalPath);
        return false;
    }
    nlohmann::json Parsed;
    try {
        Parsed = nlohmann::json::parse(RawText);
    } catch (const std::exception& Ex) {
        OutError = std::format("JSON parse error in '{}': {}", LogicalOrPhysicalPath, Ex.what());
        return false;
    }
    return LoadFromJson(Parsed, OutError);
}

bool RagdollTuningStore::SaveToFile(
    platform::VirtualFileSystem& Vfs,
    std::string_view LogicalOrPhysicalPath,
    std::string& OutError
) const {
    const std::string Dump = core::ToCanonicalJsonText(ToJson());
    if (!Vfs.WriteTextAtomic(LogicalOrPhysicalPath, Dump)) {
        OutError = std::format("failed writing '{}'", LogicalOrPhysicalPath);
        return false;
    }
    return true;
}

nlohmann::json RagdollTuningStore::Inspect() const {
    return nlohmann::json{
        {"revision", Revision},
        {"default_profile", DefaultProfileName},
        {"profile_count", Profiles.size()},
        {"config", ToJson()},
    };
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
    const auto* Trans = TargetWorld.TryGet<world::TransformComponent>(Entity);
    if (Trans == nullptr) {
        return false;
    }
    auto* RagComp = TargetWorld.TryGet<RagdollComponent>(Entity);
    if (RagComp != nullptr && !RagComp->Enabled) {
        return false;
    }

    JoltSimulationState& Sim = *Impl->Sim;
    DestroyTrackedRagdoll(Sim, Entity);

    const std::string ProfileName = (RagComp != nullptr) ? RagComp->TuningProfile : "default";
    const RagdollTuningParams& Tuning = Impl->RagdollTuning.GetProfile(ProfileName);
    const core::WorldPos64 EntityOrigin = Trans->Position;
    const core::Quat EntityRot = SafeNormalizeQuat(Trans->Rotation);
    const core::Vec3 AbsScale = glm::max(glm::abs(Trans->Scale), core::Vec3{0.01f});

    // Suspend CharacterVirtual cleanly when Ragdoll takes over physics ownership.
    if (auto* Char = TargetWorld.TryGet<CharacterControllerComponent>(Entity)) {
        Char->ExternalControlActive = false;
        Char->State = CharacterMovementState::Ragdoll;
        Char->StateTimerSec = 0.0f;
        Char->IsGrounded = false;
        Char->Velocity = InheritedVelocity;
        SetTrackedCharacterPresence(Sim, Entity, false);
    }

    auto Rec = std::make_unique<TrackedRagdollRecord>();
    Rec->Entity = Entity;
    Rec->GroupId = Sim.NextRagdollGroupId++;
    Rec->ProfileName = ProfileName;
    Rec->ActiveTuning = Tuning;
    Rec->AppliedTuningRevision = Impl->RagdollTuning.GetRevision();
    Rec->ReferenceHipsHeightM = (Avatar != nullptr && Avatar->ReferenceHipsHeightM > 0.15f)
        ? (Avatar->ReferenceHipsHeightM * AbsScale.y)
        : (0.94f * AbsScale.y);

    JPH::Ref<JPH::Skeleton> JoltSkel = new JPH::Skeleton();
    for (usize Idx = 0; Idx < RagdollLimbCount; ++Idx) {
        (void)JoltSkel->AddJoint(RagdollBlueprints[Idx].Name, RagdollBlueprints[Idx].ParentPartIndex);
    }
    JoltSkel->CalculateParentJointIndices();

    JPH::Ref<JPH::GroupFilterTable> GroupFilter = new JPH::GroupFilterTable(static_cast<JPH::uint>(RagdollLimbCount));
    for (usize Idx = 0; Idx < RagdollLimbCount; ++Idx) {
        const i32 ParentIdx = RagdollBlueprints[Idx].ParentPartIndex;
        if (ParentIdx >= 0) {
            GroupFilter->DisableCollision(
                static_cast<JPH::CollisionGroup::SubGroupID>(Idx),
                static_cast<JPH::CollisionGroup::SubGroupID>(ParentIdx)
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
        i32 SkelJointIdx = -1;
        core::WorldPos64 StartWorld{};
        core::WorldPos64 EndWorld{};
        core::Quat WorldRot{1.0f, 0.0f, 0.0f, 0.0f};
        core::Quat CharFromTPoseWorldRot{1.0f, 0.0f, 0.0f, 0.0f};
    };
    std::array<ResolvedLimbFrame, RagdollLimbCount> Frames{};

    const auto ResolveBoneJointAndTPose =
        [&](asset::HumanoidBoneId Primary, asset::HumanoidBoneId Fallback, core::Quat& OutTPoseRot) -> i32 {
        OutTPoseRot = core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
        if (Avatar == nullptr) {
            return -1;
        }
        const i32 IdxA = Avatar->FindJointIndex(Primary);
        if (IdxA >= 0 && std::cmp_less(IdxA, ModelSpaceMatrices.size())) {
            if (static_cast<usize>(Primary) < Avatar->Bones.size()) {
                OutTPoseRot = SafeNormalizeQuat(Avatar->Bones[static_cast<usize>(Primary)].TPoseModelRotation);
            }
            return IdxA;
        }
        const i32 IdxB = Avatar->FindJointIndex(Fallback);
        if (IdxB >= 0 && std::cmp_less(IdxB, ModelSpaceMatrices.size())) {
            if (static_cast<usize>(Fallback) < Avatar->Bones.size()) {
                OutTPoseRot = SafeNormalizeQuat(Avatar->Bones[static_cast<usize>(Fallback)].TPoseModelRotation);
            }
            return IdxB;
        }
        return -1;
    };

    if (Avatar != nullptr && Avatar->FindJointIndex(asset::HumanoidBoneId::Hips) >= 0) {
        Rec->HipsTPoseModelRotation =
            SafeNormalizeQuat(Avatar->Bones[static_cast<usize>(asset::HumanoidBoneId::Hips)].TPoseModelRotation);
    } else {
        Rec->HipsTPoseModelRotation = core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }

    for (usize Idx = 0; Idx < RagdollLimbCount; ++Idx) {
        const RagdollPartBlueprint& Bp = RagdollBlueprints[Idx];
        core::Quat TPoseModelRot{1.0f, 0.0f, 0.0f, 0.0f};
        core::Quat UnusedEndTPose{1.0f, 0.0f, 0.0f, 0.0f};
        const i32 JointIdx = ResolveBoneJointAndTPose(Bp.Bone, Bp.FallbackBone, TPoseModelRot);
        const i32 EndJointIdx = ResolveBoneJointAndTPose(Bp.EndBone, Bp.EndBone, UnusedEndTPose);
        Rec->LimbTPoseModelRotations[Idx] = TPoseModelRot;

        core::Vec3 StartModel = Bp.DefaultStartModel * AbsScale;
        core::Quat ModelRot = TPoseModelRot;
        if (JointIdx >= 0) {
            const core::Mat4& Mat = ModelSpaceMatrices[static_cast<usize>(JointIdx)];
            StartModel = core::Vec3{Mat[3].x, Mat[3].y, Mat[3].z} * AbsScale;
            ModelRot = ExtractMatrixRotation(Mat);
        }
        const core::Quat CanonDeltaModelRot = SafeNormalizeQuat(ModelRot * glm::inverse(TPoseModelRot));

        core::Vec3 EndModel = Bp.DefaultEndModel * AbsScale;
        if (Idx == 2u && JointIdx >= 0) {
            // Extend head capsule toward crown along canonical character +Y (compensated for rig bone roll).
            EndModel = StartModel + (CanonDeltaModelRot * core::Vec3{0.0f, 0.21f * AbsScale.y, 0.0f});
        } else if (EndJointIdx >= 0 && EndJointIdx != JointIdx) {
            const core::Mat4& EndMat = ModelSpaceMatrices[static_cast<usize>(EndJointIdx)];
            EndModel = core::Vec3{EndMat[3].x, EndMat[3].y, EndMat[3].z} * AbsScale;
        } else if (JointIdx >= 0) {
            const core::Vec3 DefaultSpan = (Bp.DefaultEndModel - Bp.DefaultStartModel) * AbsScale;
            EndModel = StartModel + (CanonDeltaModelRot * DefaultSpan);
        }

        Frames[Idx] = ResolvedLimbFrame{
            .SkelJointIdx = JointIdx,
            .StartWorld = EntityOrigin.Translated(EntityRot * StartModel),
            .EndWorld = EntityOrigin.Translated(EntityRot * EndModel),
            .WorldRot = SafeNormalizeQuat(EntityRot * ModelRot),
            .CharFromTPoseWorldRot = SafeNormalizeQuat(EntityRot * CanonDeltaModelRot),
        };
        Rec->LimbPoses[Idx] = RagdollLimbPose{
            .Bone = Bp.Bone,
            .SkeletonJointIndex = JointIdx,
            .WorldPosition = Frames[Idx].StartWorld,
            .WorldRotation = Frames[Idx].WorldRot,
        };
    }

    JPH::Ref<JPH::RagdollSettings> Settings = new JPH::RagdollSettings();
    Settings->mSkeleton = JoltSkel;
    Settings->mParts.resize(RagdollLimbCount);

    const u64 EntityKey = Entity.Pack64();

    for (usize Idx = 0; Idx < RagdollLimbCount; ++Idx) {
        const RagdollPartBlueprint& Bp = RagdollBlueprints[Idx];
        const ResolvedLimbFrame& Frame = Frames[Idx];
        const core::DVec3 WorldSegD = Frame.EndWorld.OffsetFrom(Frame.StartWorld);
        const core::Vec3 WorldSeg{
            static_cast<f32>(WorldSegD.x),
            static_cast<f32>(WorldSegD.y),
            static_cast<f32>(WorldSegD.z)
        };
        const core::Vec3 LocalSeg = glm::inverse(Frame.WorldRot) * WorldSeg;
        const f32 Radius = GetLimbRadius(Tuning, Idx) * std::max(AbsScale.x, AbsScale.z);

        JPH::RagdollSettings::Part& Part = Settings->mParts[Idx];
        Part.SetShape(BuildLimbSegmentShape(Sim, LocalSeg, Radius));
        Part.mPosition = ToJoltRVec3(Frame.StartWorld);
        Part.mRotation = ToJoltQuat(Frame.WorldRot);
        Part.mMotionType = JPH::EMotionType::Dynamic;
        Part.mMotionQuality = JPH::EMotionQuality::LinearCast;
        Part.mObjectLayer = ToObjectLayer(PhysicsLayer::Ragdoll);
        Part.mUserData = EntityKey;
        Part.mFriction = Tuning.Friction;
        Part.mRestitution = std::clamp(Tuning.Restitution, 0.0f, 1.0f);
        Part.mLinearDamping = std::max(0.0f, Tuning.LinearDamping);
        Part.mAngularDamping = std::max(0.0f, Tuning.AngularDamping);
        Part.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
        Part.mMassPropertiesOverride.mMass = std::max(0.5f, Tuning.TotalMassKg * Bp.MassFraction);
        Part.mCollisionGroup =
            JPH::CollisionGroup(GroupFilter, Rec->GroupId, static_cast<JPH::CollisionGroup::SubGroupID>(Idx));

        if (Bp.ParentPartIndex >= 0) {
            const ResolvedLimbFrame& ParentFrame = Frames[static_cast<usize>(Bp.ParentPartIndex)];
            const core::Quat ParentBasis = ParentFrame.CharFromTPoseWorldRot;
            const core::Quat ChildBasis = Frame.CharFromTPoseWorldRot;

            const core::Vec3 Axis1 = glm::normalize(ParentBasis * Bp.ParentTPoseAxis);
            const core::Vec3 Sec1 = BuildOrthogonalUnitAxis(Axis1, ParentBasis * Bp.ParentTPoseSecondaryAxis);
            const core::Vec3 Axis2 = glm::normalize(ChildBasis * Bp.ChildTPoseAxis);
            const core::Vec3 Sec2 = BuildOrthogonalUnitAxis(Axis2, ChildBasis * Bp.ChildTPoseSecondaryAxis);

            if (Bp.ConstraintKind == LimbConstraintKind::SwingTwist) {
                f32 ConeDeg = Tuning.SpineConeDeg;
                f32 TwistDeg = Tuning.SpineTwistDeg;
                if (Idx == 2u) {
                    ConeDeg = Tuning.NeckConeDeg;
                    TwistDeg = Tuning.NeckTwistDeg;
                } else if (Idx == 3u || Idx == 5u) {
                    ConeDeg = Tuning.ShoulderConeDeg;
                    TwistDeg = Tuning.ShoulderTwistDeg;
                } else if (Idx == 7u || Idx == 9u) {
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
                St->mNormalHalfConeAngle = glm::radians(std::clamp(ConeDeg, 5.0f, 120.0f));
                St->mPlaneHalfConeAngle = glm::radians(std::clamp(ConeDeg, 5.0f, 120.0f));
                St->mTwistMinAngle = -glm::radians(std::clamp(TwistDeg, 2.0f, 90.0f));
                St->mTwistMaxAngle = glm::radians(std::clamp(TwistDeg, 2.0f, 90.0f));
                St->mMaxFrictionTorque = std::max(0.0f, Tuning.JointMaxFrictionTorqueNm);
                Part.mToParent = St;
            } else {
                JPH::Ref<JPH::HingeConstraintSettings> Hinge = new JPH::HingeConstraintSettings();
                Hinge->mSpace = JPH::EConstraintSpace::WorldSpace;
                Hinge->mPoint1 = ToJoltRVec3(Frame.StartWorld);
                Hinge->mPoint2 = ToJoltRVec3(Frame.StartWorld);

                f32 MaxBendDeg = Tuning.KneeMaxBendDeg;
                if (Bp.ConstraintKind == LimbConstraintKind::HingeLeftElbow ||
                    Bp.ConstraintKind == LimbConstraintKind::HingeRightElbow) {
                    MaxBendDeg = Tuning.ElbowMaxBendDeg;
                }
                Hinge->mHingeAxis1 = ToJoltVec3(Axis1);
                Hinge->mHingeAxis2 = ToJoltVec3(Axis2);
                Hinge->mNormalAxis1 = ToJoltVec3(Sec1);
                Hinge->mNormalAxis2 = ToJoltVec3(Sec2);
                Hinge->mLimitsMin = glm::radians(std::clamp(Tuning.HingeMinAngleDeg, -20.0f, 0.0f));
                Hinge->mLimitsMax = glm::radians(std::clamp(MaxBendDeg, 15.0f, 160.0f));
                Hinge->mMaxFrictionTorque =
                    std::max(0.0f, Tuning.JointMaxFrictionTorqueNm * std::clamp(Tuning.HingeFrictionScale, 0.0f, 2.0f));
                Part.mToParent = Hinge;
            }
        }
    }

    (void)Settings->Stabilize();
    Settings->CalculateBodyIndexToConstraintIndex();
    Settings->CalculateConstraintIndexToBodyIdxPair();

    JPH::Ref<JPH::Ragdoll> Instance = Settings->CreateRagdoll(Rec->GroupId, EntityKey, &Sim.JoltSystem);
    if (Instance == nullptr) {
        return false;
    }

    Instance->AddToPhysicsSystem(JPH::EActivation::Activate);
    Instance->SetLinearAndAngularVelocity(ToJoltVec3(InheritedVelocity), JPH::Vec3::sZero());
    if (glm::dot(InitialImpulseNs, InitialImpulseNs) > 1e-6f) {
        const f32 TorsoFrac = std::clamp(Tuning.TorsoImpulseFraction, 0.0f, 1.0f);
        const f32 LimbTotalFrac = 1.0f - TorsoFrac;
        JPH::BodyInterface& BodyIface = Sim.JoltSystem.GetBodyInterface();
        const JPH::Vec3 TorsoImp = ToJoltVec3(InitialImpulseNs * (0.5f * TorsoFrac));
        if (Instance->GetBodyCount() >= 2u) {
            BodyIface.AddImpulse(Instance->GetBodyID(0), TorsoImp);
            BodyIface.AddImpulse(Instance->GetBodyID(1), TorsoImp);
        }
        const JPH::Vec3 PerLimbImp =
            ToJoltVec3(InitialImpulseNs * (LimbTotalFrac / static_cast<f32>(RagdollLimbCount)));
        Instance->AddImpulse(PerLimbImp);
    }

    Rec->Settings = std::move(Settings);
    Rec->RagdollInstance = std::move(Instance);
    Sim.RagdollsByEntity.emplace(EntityKey, std::move(Rec));

    if (RagComp != nullptr) {
        RagComp->State = RagdollState::ActivePhysics;
        RagComp->TriggerRequested = false;
        RagComp->RecoverRequested = false;
        RagComp->PendingImpulseNs = core::Vec3{0.0f, 0.0f, 0.0f};
        RagComp->ActiveTimerSec = 0.0f;
        RagComp->SettledTimerSec = 0.0f;
        RagComp->RecoveryTimerSec = 0.0f;
        RagComp->MaxLimbLinearSpeedMps = glm::length(InheritedVelocity);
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

    const TrackedRagdollRecord& Rec = *Found->second;
    const core::WorldPos64 PelvisPos = Rec.LimbPoses[0].WorldPosition;
    const core::Quat PelvisRot = Rec.LimbPoses[0].WorldRotation;
    const core::WorldPos64 ChestPos = Rec.LimbPoses[1].WorldPosition;

    // Convert raw pelvis joint rotation into canonical character space (+Z forward) via T-pose
    // calibration so prone/supine classification is invariant to rig bone roll or VRM 180Y root!
    const core::Quat PelvisCanonicalRot = SafeNormalizeQuat(PelvisRot * glm::inverse(Rec.HipsTPoseModelRotation));
    const core::Vec3 PelvisForwardWorld = PelvisCanonicalRot * core::Vec3{0.0f, 0.0f, 1.0f};
    const bool IsProneFaceDown = (PelvisForwardWorld.y < 0.0f);

    // Derive upright facing yaw from spine direction (or pelvis forward when vertical).
    const core::DVec3 SpineDelta = ChestPos.OffsetFrom(PelvisPos);
    core::Vec2 FacingXz{static_cast<f32>(SpineDelta.x), static_cast<f32>(SpineDelta.z)};
    if (!IsProneFaceDown) {
        FacingXz = -FacingXz;
    }
    if (glm::dot(FacingXz, FacingXz) <= 1e-4f) {
        FacingXz = core::Vec2{PelvisForwardWorld.x, PelvisForwardWorld.z};
    }
    const f32 UprightYaw = (glm::dot(FacingXz, FacingXz) > 1e-6f) ? std::atan2(FacingXz.x, FacingXz.y) : 0.0f;
    const core::Quat UprightRot = glm::angleAxis(UprightYaw, core::Vec3{0.0f, 1.0f, 0.0f});

    // Snap upright root to supporting floor beneath settled pelvis.
    const f64 GroundFallbackOff = static_cast<f64>(std::max(0.0f, Rec.ActiveTuning.FallbackGroundOffsetM));
    core::WorldPos64 GroundOrigin{PelvisPos.X, PelvisPos.Y - GroundFallbackOff, PelvisPos.Z};
    RaycastQuery FloorRay{};
    FloorRay.Origin = PelvisPos.Translated(core::Vec3{0.0f, 0.85f, 0.0f});
    FloorRay.Direction = core::Vec3{0.0f, -1.0f, 0.0f};
    FloorRay.MaxDistance = 2.60;
    FloorRay.LayerMask = LayerBit(PhysicsLayer::StaticWorld) | LayerBit(PhysicsLayer::DynamicProp) |
        LayerBit(PhysicsLayer::VehicleChassis);
    FloorRay.IgnoreEntity1 = Entity;
    const RaycastHit FloorHit = RaycastClosest(FloorRay);
    if (FloorHit.Hit) {
        GroundOrigin = FloorHit.Position;
    }

    const f32 GetUpDur = std::max(0.10f, Rec.ActiveTuning.GetUpDurationSec);

    DestroyTrackedRagdoll(Sim, Entity);

    if (auto* Trans = TargetWorld.TryGet<world::TransformComponent>(Entity)) {
        Trans->Position = GroundOrigin;
        Trans->Rotation = UprightRot;
    }

    if (auto* RagComp = TargetWorld.TryGet<RagdollComponent>(Entity)) {
        RagComp->State = IsProneFaceDown ? RagdollState::RecoveringFront : RagdollState::RecoveringBack;
        RagComp->RecoverRequested = false;
        RagComp->SettledTimerSec = 0.0f;
        RagComp->RecoveryTimerSec = 0.0f;
        RagComp->MaxLimbLinearSpeedMps = 0.0f;
        RagComp->CurrentBoundsRadiusM = 1.25f;
    }

    if (auto* Char = TargetWorld.TryGet<CharacterControllerComponent>(Entity)) {
        Char->State = CharacterMovementState::RecoveringFromRagdoll;
        Char->StateTimerSec = 0.0f;
        Char->RecoveryDurationSec = GetUpDur;
        Char->Velocity = core::Vec3{0.0f, 0.0f, 0.0f};
        Char->HorizontalSpeedMps = 0.0f;
        TeleportTrackedCharacter(Sim, Entity, GroundOrigin, UprightRot);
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
    PhysicsWorld& PhysWorld,
    PhysicsWorld::ImplState& State,
    JoltSimulationState& Sim,
    world::World& TargetWorld,
    f64 FixedDeltaSeconds
) {
    const auto Dt = static_cast<f32>(std::max(0.0, FixedDeltaSeconds));
    std::vector<u64> StaleKeys;
    for (const auto& [Key, _] : Sim.RagdollsByEntity) {
        const world::EntityId Ent = world::EntityId::Unpack64(Key);
        const auto* Rag = TargetWorld.TryGet<RagdollComponent>(Ent);
        if (!TargetWorld.IsAlive(Ent) || Rag == nullptr || !Rag->Enabled) {
            StaleKeys.push_back(Key);
        }
    }
    std::ranges::sort(StaleKeys);
    for (const u64 Key : StaleKeys) {
        const world::EntityId Ent = world::EntityId::Unpack64(Key);
        DestroyTrackedRagdoll(Sim, Ent);
        if (TargetWorld.IsAlive(Ent)) {
            if (auto* RagMut = TargetWorld.TryGet<RagdollComponent>(Ent)) {
                RagMut->State = RagdollState::Inactive;
                RagMut->ActiveTimerSec = 0.0f;
                RagMut->SettledTimerSec = 0.0f;
                RagMut->RecoveryTimerSec = 0.0f;
                RagMut->MaxLimbLinearSpeedMps = 0.0f;
                RagMut->CurrentBoundsRadiusM = 1.25f;
            }
            if (auto* Char = TargetWorld.TryGet<CharacterControllerComponent>(Ent); Char != nullptr &&
                (Char->State == CharacterMovementState::Ragdoll ||
                 Char->State == CharacterMovementState::RecoveringFromRagdoll)) {
                Char->State = CharacterMovementState::Grounded;
                Char->StateTimerSec = 0.0f;
                Char->Velocity = core::Vec3{0.0f, 0.0f, 0.0f};
                Char->HorizontalSpeedMps = 0.0f;
                if (const auto* Trans = TargetWorld.TryGet<world::TransformComponent>(Ent)) {
                    TeleportTrackedCharacter(Sim, Ent, Trans->Position, SafeNormalizeQuat(Trans->Rotation));
                }
                SetTrackedCharacterPresence(Sim, Ent, true);
            }
        }
    }

    const u64 StoreRevision = State.RagdollTuning.GetRevision();
    TargetWorld.EachDeterministic<RagdollComponent>([&](world::EntityId Entity, RagdollComponent& RagComp) {
        if (!RagComp.Enabled) {
            if (RagComp.State != RagdollState::Inactive) {
                RagComp.State = RagdollState::Inactive;
                RagComp.ActiveTimerSec = 0.0f;
                RagComp.SettledTimerSec = 0.0f;
                RagComp.RecoveryTimerSec = 0.0f;
                if (auto* Char = TargetWorld.TryGet<CharacterControllerComponent>(Entity);
                    Char != nullptr && Char->State == CharacterMovementState::RecoveringFromRagdoll) {
                    Char->State = CharacterMovementState::Grounded;
                    Char->StateTimerSec = 0.0f;
                    SetTrackedCharacterPresence(Sim, Entity, true);
                }
            }
            return;
        }
        const auto ActiveIt = Sim.RagdollsByEntity.find(Entity.Pack64());
        if (ActiveIt != Sim.RagdollsByEntity.end() && ActiveIt->second != nullptr) {
            TrackedRagdollRecord& Rec = *ActiveIt->second;
            if (Rec.AppliedTuningRevision != StoreRevision || Rec.ProfileName != RagComp.TuningProfile) {
                Rec.ProfileName = RagComp.TuningProfile;
                Rec.ActiveTuning = State.RagdollTuning.GetProfile(Rec.ProfileName);
                Rec.AppliedTuningRevision = StoreRevision;
                if (Rec.RagdollInstance != nullptr) {
                    const RagdollTuningParams& T = Rec.ActiveTuning;
                    JPH::Ragdoll& Inst = *Rec.RagdollInstance;
                    for (usize Idx = 0; Idx < std::min(RagdollLimbCount, Inst.GetBodyCount()); ++Idx) {
                        const JPH::BodyID BodyId = Inst.GetBodyID(static_cast<int>(Idx));
                        JPH::BodyLockWrite Lock(Sim.JoltSystem.GetBodyLockInterface(), BodyId);
                        if (Lock.Succeeded()) {
                            JPH::Body& Body = Lock.GetBody();
                            Body.SetFriction(T.Friction);
                            Body.SetRestitution(std::clamp(T.Restitution, 0.0f, 1.0f));
                            if (JPH::MotionProperties* Mp = Body.GetMotionProperties()) {
                                Mp->SetLinearDamping(std::max(0.0f, T.LinearDamping));
                                Mp->SetAngularDamping(std::max(0.0f, T.AngularDamping));
                                const f32 LimbMass =
                                    std::max(0.5f, T.TotalMassKg * RagdollBlueprints[Idx].MassFraction);
                                if (Body.GetShape() != nullptr) {
                                    JPH::MassProperties MassProps = Body.GetShape()->GetMassProperties();
                                    MassProps.ScaleToMass(LimbMass);
                                    Mp->SetMassProperties(JPH::EAllowedDOFs::All, MassProps);
                                }
                            }
                        }
                    }
                    Inst.Activate();
                }
            }
            if (glm::dot(RagComp.PendingImpulseNs, RagComp.PendingImpulseNs) > 1e-6f) {
                PhysWorld.AddImpulse(Entity, RagComp.PendingImpulseNs);
                RagComp.PendingImpulseNs = core::Vec3{0.0f, 0.0f, 0.0f};
            }
            if (RagComp.RecoverRequested) {
                RagComp.RecoverRequested = false;
                (void)PhysWorld.DeactivateRagdollToRecovery(TargetWorld, Entity);
            }
        } else if (RagComp.IsRecovering() && Dt > 0.0f) {
            RagComp.ActiveTimerSec = std::max(0.0f, RagComp.ActiveTimerSec - Dt);
            RagComp.RecoveryTimerSec += Dt;
            const f32 GetUpDur =
                std::max(0.10f, State.RagdollTuning.GetProfile(RagComp.TuningProfile).GetUpDurationSec);
            if (RagComp.RecoveryTimerSec >= GetUpDur) {
                RagComp.State = RagdollState::Inactive;
                RagComp.RecoveryTimerSec = 0.0f;
                if (auto* Char = TargetWorld.TryGet<CharacterControllerComponent>(Entity);
                    Char != nullptr && Char->State == CharacterMovementState::RecoveringFromRagdoll) {
                    Char->State = CharacterMovementState::Grounded;
                    Char->StateTimerSec = 0.0f;
                }
            }
        }
    });
}

void SyncRagdollsToWorld(
    PhysicsWorld& PhysWorld,
    PhysicsWorld::ImplState& /*State*/,
    JoltSimulationState& Sim,
    world::World& TargetWorld,
    f64 FixedDeltaSeconds
) {
    if (Sim.RagdollsByEntity.empty()) {
        return;
    }

    const auto Dt = static_cast<f32>(std::max(0.0, FixedDeltaSeconds));
    const JPH::BodyInterface& BodyIface = Sim.JoltSystem.GetBodyInterface();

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
        TrackedRagdollRecord& Rec = *Found->second;
        if (!TargetWorld.IsAlive(Rec.Entity)) {
            continue;
        }

        JPH::Ragdoll& Instance = *Rec.RagdollInstance;
        f32 MaxLinSpeedSq = 0.0f;
        f32 MaxAngSpeedSq = 0.0f;

        for (usize Idx = 0; Idx < std::min(RagdollLimbCount, Instance.GetBodyCount()); ++Idx) {
            const JPH::BodyID BodyId = Instance.GetBodyID(static_cast<int>(Idx));
            if (BodyId.IsInvalid()) {
                continue;
            }
            JPH::RVec3 JoltPos{};
            JPH::Quat JoltRot{};
            BodyIface.GetPositionAndRotation(BodyId, JoltPos, JoltRot);
            Rec.LimbPoses[Idx].WorldPosition = FromJoltRVec3(JoltPos);
            Rec.LimbPoses[Idx].WorldRotation = FromJoltQuat(JoltRot);

            const core::Vec3 LinVel = FromJoltVec3(BodyIface.GetLinearVelocity(BodyId));
            const core::Vec3 AngVel = FromJoltVec3(BodyIface.GetAngularVelocity(BodyId));
            MaxLinSpeedSq = std::max(MaxLinSpeedSq, glm::dot(LinVel, LinVel));
            MaxAngSpeedSq = std::max(MaxAngSpeedSq, glm::dot(AngVel, AngVel));
        }

        const core::WorldPos64 PelvisPos = Rec.LimbPoses[0].WorldPosition;
        const core::WorldPos64 ChestPos = Rec.LimbPoses[1].WorldPosition;

        // Keep ECS Transform upright under the ragdoll pelvis so CameraRig, LOD, and frustum
        // culling follow the tumbling ragdoll without wild camera roll/pitch!
        const f64 GroundFallbackOff = static_cast<f64>(std::max(0.0f, Rec.ActiveTuning.FallbackGroundOffsetM));
        core::WorldPos64 GroundedOrigin{PelvisPos.X, PelvisPos.Y - GroundFallbackOff, PelvisPos.Z};
        RaycastQuery FloorRay{};
        FloorRay.Origin = PelvisPos.Translated(core::Vec3{0.0f, 0.75f, 0.0f});
        FloorRay.Direction = core::Vec3{0.0f, -1.0f, 0.0f};
        FloorRay.MaxDistance = 2.00;
        FloorRay.LayerMask = LayerBit(PhysicsLayer::StaticWorld) | LayerBit(PhysicsLayer::DynamicProp) |
            LayerBit(PhysicsLayer::VehicleChassis);
        FloorRay.IgnoreEntity1 = Rec.Entity;
        const RaycastHit FloorHit = PhysWorld.RaycastClosest(FloorRay);
        if (FloorHit.Hit) {
            GroundedOrigin = FloorHit.Position;
        }

        const core::Quat PelvisRot = Rec.LimbPoses[0].WorldRotation;
        const core::Quat PelvisCanonicalRot = SafeNormalizeQuat(PelvisRot * glm::inverse(Rec.HipsTPoseModelRotation));
        const core::Vec3 PelvisFwd = PelvisCanonicalRot * core::Vec3{0.0f, 0.0f, 1.0f};
        const core::DVec3 SpineDelta = ChestPos.OffsetFrom(PelvisPos);
        core::Vec2 FacingXz{static_cast<f32>(SpineDelta.x), static_cast<f32>(SpineDelta.z)};
        if (PelvisFwd.y >= 0.0f) {
            FacingXz = -FacingXz;
        }
        if (glm::dot(FacingXz, FacingXz) <= 1e-4f) {
            FacingXz = core::Vec2{PelvisFwd.x, PelvisFwd.z};
        }

        if (auto* Trans = TargetWorld.TryGet<world::TransformComponent>(Rec.Entity)) {
            Trans->Position = GroundedOrigin;
            if (glm::dot(FacingXz, FacingXz) > 1e-6f) {
                const f32 Yaw = std::atan2(FacingXz.x, FacingXz.y);
                Trans->Rotation = glm::angleAxis(Yaw, core::Vec3{0.0f, 1.0f, 0.0f});
            }
        }

        // Compute dynamic world bounding sphere radius around Trans.Position so frustum culling
        // never clips splayed ragdoll limbs.
        f32 MaxLimbDistSq = 1.44f;
        for (const RagdollLimbPose& Pose : Rec.LimbPoses) {
            MaxLimbDistSq =
                std::max(MaxLimbDistSq, static_cast<f32>(Pose.WorldPosition.DistanceSquaredTo(GroundedOrigin)));
        }
        const f32 DynamicBoundsRadius = std::sqrt(MaxLimbDistSq) + 0.45f;
        const f32 MaxLinSpeed = std::sqrt(MaxLinSpeedSq);
        const f32 MaxAngSpeed = std::sqrt(MaxAngSpeedSq);

        if (auto* Char = TargetWorld.TryGet<CharacterControllerComponent>(Rec.Entity)) {
            const JPH::BodyID PelvisBody = Instance.GetBodyID(0);
            Char->Velocity = PelvisBody.IsInvalid() ? core::Vec3{0.0f, 0.0f, 0.0f}
                                                    : FromJoltVec3(BodyIface.GetLinearVelocity(PelvisBody));
            Char->HorizontalSpeedMps = 0.0f;
            Char->IsGrounded = FloorHit.Hit;
        }

        if (auto* RagComp = TargetWorld.TryGet<RagdollComponent>(Rec.Entity)) {
            RagComp->State = RagdollState::ActivePhysics;
            RagComp->ActiveTimerSec += Dt;
            RagComp->MaxLimbLinearSpeedMps = MaxLinSpeed;
            RagComp->CurrentBoundsRadiusM = DynamicBoundsRadius;

            const f32 SettleLinThresh = std::max(0.05f, Rec.ActiveTuning.SettleLinearSpeedMps);
            const f32 SettleAngThresh = std::max(0.10f, Rec.ActiveTuning.SettleAngularSpeedRad);
            const bool BelowThreshold =
                (MaxLinSpeed <= SettleLinThresh && MaxAngSpeed <= SettleAngThresh) || !Instance.IsActive();

            if (BelowThreshold && FloorHit.Hit) {
                RagComp->SettledTimerSec += Dt;
            } else {
                RagComp->SettledTimerSec = 0.0f;
            }

            const f32 MinActive = std::max(0.10f, Rec.ActiveTuning.MinActiveDurationSec);
            const f32 SettleDur = std::max(0.05f, Rec.ActiveTuning.SettleRequiredDurationSec);
            if (RagComp->AutoRecoverWhenSettled && RagComp->ActiveTimerSec >= MinActive &&
                RagComp->SettledTimerSec >= SettleDur) {
                PendingRecoveries.push_back(Rec.Entity);
            }
        }
    }

    for (const world::EntityId Entity : PendingRecoveries) {
        (void)PhysWorld.DeactivateRagdollToRecovery(TargetWorld, Entity);
    }
}

void EmitRagdollDebugDraw(
    const JoltSimulationState& Sim,
    const world::World& /*TargetWorld*/,
    world::DebugDrawBuffer& OutDebugDraw,
    const core::WorldPos64& ViewOrigin,
    const PhysicsDebugDrawSettings& Settings
) {
    if (!Settings.DrawColliders || Sim.RagdollsByEntity.empty()) {
        return;
    }
    const f64 MaxDistSq = Settings.MaxDistance * Settings.MaxDistance;

    std::vector<u64> SortedKeys;
    SortedKeys.reserve(Sim.RagdollsByEntity.size());
    for (const auto& [Key, _] : Sim.RagdollsByEntity) {
        SortedKeys.push_back(Key);
    }
    std::ranges::sort(SortedKeys);

    const core::Vec4 LimbColor{1.0f, 0.38f, 0.22f, 1.0f};
    for (const u64 Key : SortedKeys) {
        const TrackedRagdollRecord& Rec = *Sim.RagdollsByEntity.at(Key);
        if (Rec.LimbPoses[0].WorldPosition.DistanceSquaredTo(ViewOrigin) > MaxDistSq) {
            continue;
        }
        for (usize Idx = 0; Idx < RagdollLimbCount; ++Idx) {
            const f32 Rad = GetLimbRadius(Rec.ActiveTuning, Idx);
            OutDebugDraw.AddWireSphere(Rec.LimbPoses[Idx].WorldPosition, Rad, LimbColor, 8, true, 1);
            const i32 ParentIdx = RagdollBlueprints[Idx].ParentPartIndex;
            if (ParentIdx >= 0) {
                OutDebugDraw.AddLine(
                    Rec.LimbPoses[static_cast<usize>(ParentIdx)].WorldPosition,
                    Rec.LimbPoses[Idx].WorldPosition,
                    LimbColor,
                    true,
                    1
                );
            }
        }
    }
}

nlohmann::json InspectRagdolls(const JoltSimulationState& Sim, const world::World* OptionalWorld) {
    nlohmann::json Arr = nlohmann::json::array();
    std::vector<u64> SortedKeys;
    SortedKeys.reserve(Sim.RagdollsByEntity.size());
    for (const auto& [Key, _] : Sim.RagdollsByEntity) {
        SortedKeys.push_back(Key);
    }
    std::ranges::sort(SortedKeys);

    for (const u64 Key : SortedKeys) {
        const TrackedRagdollRecord& Rec = *Sim.RagdollsByEntity.at(Key);
        const char* StateStr = "ActivePhysics";
        f32 ActiveSec = 0.0f;
        f32 SettledSec = 0.0f;
        if (OptionalWorld != nullptr) {
            if (const auto* Comp = OptionalWorld->TryGet<RagdollComponent>(Rec.Entity)) {
                StateStr = RagdollStateToString(Comp->State);
                ActiveSec = Comp->ActiveTimerSec;
                SettledSec = Comp->SettledTimerSec;
            }
        }
        Arr.push_back({
            {"entity_index", Rec.Entity.Index},
            {"profile", Rec.ProfileName},
            {"group_id", Rec.GroupId},
            {"state", StateStr},
            {"active_timer_sec", ActiveSec},
            {"settled_timer_sec", SettledSec},
        });
    }
    return Arr;
}

}  // namespace plana::physics

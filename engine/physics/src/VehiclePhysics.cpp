#include <algorithm>
#include <cmath>
#include <format>
#include <nlohmann/json.hpp>
#include <utility>

#include "PhysicsWorldInternal.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/physics/VehicleComponents.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/ProfileTuningStoreImpl.h"

namespace plana::physics {

namespace {

[[nodiscard]] std::span<const core::EnumEntry> GetVehicleDriveTypeEnumEntries() {
    static const std::array<core::EnumEntry, 3> Entries = {{
        {.Name = "RearWheelDrive", .Value = static_cast<i64>(VehicleDriveType::RearWheelDrive)},
        {.Name = "FrontWheelDrive", .Value = static_cast<i64>(VehicleDriveType::FrontWheelDrive)},
        {.Name = "AllWheelDrive", .Value = static_cast<i64>(VehicleDriveType::AllWheelDrive)},
    }};
    return Entries;
}

[[nodiscard]] nlohmann::json SerializeTuningProfile(const VehicleTuningParams& Params) {
    nlohmann::json Object = VehicleTuningParams::DescribeType().SerializeToJson(&Params);
    nlohmann::json Gears = nlohmann::json::array();
    for (const f32 Ratio : Params.ForwardGearRatios) {
        Gears.push_back(Ratio);
    }
    Object["forward_gear_ratios"] = std::move(Gears);
    return Object;
}

[[nodiscard]] bool PatchTuningProfile(
    VehicleTuningParams& InOutParams,
    const nlohmann::json& PatchJson,
    std::string& OutError
) {
    if (!PatchJson.is_object()) {
        OutError = "vehicle profile patch must be a JSON object";
        return false;
    }

    VehicleTuningParams Staged = InOutParams;
    nlohmann::json Filtered = PatchJson;
    if (Filtered.contains("forward_gear_ratios")) {
        const nlohmann::json& GearsJson = Filtered.at("forward_gear_ratios");
        if (!GearsJson.is_array() || GearsJson.empty() || GearsJson.size() > 12u) {
            OutError = "forward_gear_ratios must be an array of 1..12 positive numbers";
            return false;
        }
        std::vector<f32> ParsedGears;
        ParsedGears.reserve(GearsJson.size());
        for (const nlohmann::json& Item : GearsJson) {
            if (!Item.is_number()) {
                OutError = "ForwardGearRatios elements must be numeric";
                return false;
            }
            const f32 Value = Item.get<f32>();
            if (!std::isfinite(Value) || Value <= 0.05f) {
                OutError = "ForwardGearRatios elements must be finite and > 0.05";
                return false;
            }
            ParsedGears.push_back(Value);
        }
        Staged.ForwardGearRatios = std::move(ParsedGears);
        Filtered.erase("forward_gear_ratios");
    }

    if (!Filtered.empty()) {
        if (!VehicleTuningParams::DescribeType().PatchFromJson(&Staged, Filtered, OutError)) {
            return false;
        }
    }

    if (Staged.ChassisMassKg < 50.0f || Staged.WheelRadiusM < 0.08f || Staged.WheelWidthM < 0.04f ||
        Staged.MinEngineRpm < 100.0f || Staged.MaxEngineRpm <= Staged.MinEngineRpm ||
        Staged.ShiftUpRpm <= Staged.ShiftDownRpm || Staged.DifferentialRatio <= 0.05f ||
        Staged.SuspensionMaxLengthM <= Staged.SuspensionMinLengthM || Staged.FrontSpringFrequencyHz <= 0.05f ||
        Staged.RearSpringFrequencyHz <= 0.05f || Staged.FrontSpringDamping < 0.0f || Staged.RearSpringDamping < 0.0f) {
        OutError = "vehicle tuning constraints violated (mass/wheel/RPM/suspension bounds)";
        return false;
    }

    InOutParams = std::move(Staged);
    return true;
}

[[nodiscard]] JPH::RefConst<JPH::Shape> BuildVehicleChassisShape(
    JoltSimulationState& Sim,
    const VehicleTuningParams& Tuning,
    const core::Vec3& RawScale
) {
    const core::Vec3 AbsoluteScale{
        std::max(0.01f, std::abs(RawScale.x)),
        std::max(0.01f, std::abs(RawScale.y)),
        std::max(0.01f, std::abs(RawScale.z)),
    };
    const SurfacePhysicsMaterial* MetalMaterial = Sim.JoltMaterials[static_cast<usize>(SurfaceType::Metal)].GetPtr();

    const core::Vec3 HalfExtent = glm::max(Tuning.ChassisHalfExtents * AbsoluteScale, core::Vec3{0.10f});
    const f32 MinHalf = std::min({HalfExtent.x, HalfExtent.y, HalfExtent.z});
    const f32 ConvexRadius = std::min(0.05f, MinHalf * 0.35f);

    JPH::BoxShapeSettings BoxSettings(ToJoltVec3(HalfExtent), ConvexRadius, MetalMaterial);
    auto BoxResult = BoxSettings.Create();
    JPH::RefConst<JPH::Shape> Shape = BoxResult.Get();

    if (glm::dot(Tuning.ChassisShapeLocalOffset, Tuning.ChassisShapeLocalOffset) > 1e-8f) {
        JPH::RotatedTranslatedShapeSettings LocalOffsetSettings(
            ToJoltVec3(Tuning.ChassisShapeLocalOffset * AbsoluteScale),
            JPH::Quat::sIdentity(),
            Shape
        );
        auto OffsetResult = LocalOffsetSettings.Create();
        if (OffsetResult.IsValid()) {
            Shape = OffsetResult.Get();
        }
    }

    if (glm::dot(Tuning.CenterOfMassOffset, Tuning.CenterOfMassOffset) > 1e-8f) {
        JPH::OffsetCenterOfMassShapeSettings CenterOfMassSettings(
            ToJoltVec3(Tuning.CenterOfMassOffset * AbsoluteScale),
            Shape
        );
        auto CenterOfMassResult = CenterOfMassSettings.Create();
        if (CenterOfMassResult.IsValid()) {
            Shape = CenterOfMassResult.Get();
        }
    }

    return Shape;
}

void PopulateTireFrictionCurves(JPH::WheelSettingsWV& WheelSettings, f32 LongGrip, f32 LateralGrip) {
    WheelSettings.mLongitudinalFriction.Clear();
    WheelSettings.mLongitudinalFriction.Reserve(4);
    WheelSettings.mLongitudinalFriction.AddPoint(0.0f, 0.0f);
    WheelSettings.mLongitudinalFriction.AddPoint(0.06f, 1.15f * LongGrip);
    WheelSettings.mLongitudinalFriction.AddPoint(0.20f, 1.00f * LongGrip);
    WheelSettings.mLongitudinalFriction.AddPoint(1.00f, 0.82f * LongGrip);

    WheelSettings.mLateralFriction.Clear();
    WheelSettings.mLateralFriction.Reserve(4);
    WheelSettings.mLateralFriction.AddPoint(0.0f, 0.0f);
    WheelSettings.mLateralFriction.AddPoint(3.0f, 1.15f * LateralGrip);
    WheelSettings.mLateralFriction.AddPoint(14.0f, 1.02f * LateralGrip);
    WheelSettings.mLateralFriction.AddPoint(45.0f, 0.88f * LateralGrip);
}

}  // namespace

const core::TypeDescriptor& VehicleTuningParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<VehicleTuningParams>(
            "VehicleTuningParams",
            "Declarative 4-wheel Jolt vehicle physics & drift tuning profile."
        )
            .EnumField("DriveType", &VehicleTuningParams::DriveType, GetVehicleDriveTypeEnumEntries())
            .Field("ChassisMassKg", &VehicleTuningParams::ChassisMassKg)
            .Field("ChassisHalfExtents", &VehicleTuningParams::ChassisHalfExtents)
            .Field("ChassisShapeLocalOffset", &VehicleTuningParams::ChassisShapeLocalOffset)
            .Field("CenterOfMassOffset", &VehicleTuningParams::CenterOfMassOffset)
            .Field("MaxPitchRollAngleDeg", &VehicleTuningParams::MaxPitchRollAngleDeg)
            .Field("LinearDamping", &VehicleTuningParams::LinearDamping)
            .Field("AngularDamping", &VehicleTuningParams::AngularDamping)
            .Field("AeroDragCoefficient", &VehicleTuningParams::AeroDragCoefficient)
            .Field("AeroDownforceCoefficient", &VehicleTuningParams::AeroDownforceCoefficient)
            .Field("MaxEngineTorqueNm", &VehicleTuningParams::MaxEngineTorqueNm)
            .Field("MinEngineRpm", &VehicleTuningParams::MinEngineRpm)
            .Field("MaxEngineRpm", &VehicleTuningParams::MaxEngineRpm)
            .Field("EngineInertia", &VehicleTuningParams::EngineInertia)
            .Field("EngineDamping", &VehicleTuningParams::EngineDamping)
            .Field("ShiftUpRpm", &VehicleTuningParams::ShiftUpRpm)
            .Field("ShiftDownRpm", &VehicleTuningParams::ShiftDownRpm)
            .Field("ClutchStrength", &VehicleTuningParams::ClutchStrength)
            .Field("GearSwitchTimeSec", &VehicleTuningParams::GearSwitchTimeSec)
            .Field("ClutchReleaseTimeSec", &VehicleTuningParams::ClutchReleaseTimeSec)
            .Field("GearSwitchLatencySec", &VehicleTuningParams::GearSwitchLatencySec)
            .Field("ReverseTransitionSpeedMps", &VehicleTuningParams::ReverseTransitionSpeedMps)
            .Field("DifferentialRatio", &VehicleTuningParams::DifferentialRatio)
            .Field("LimitedSlipRatio", &VehicleTuningParams::LimitedSlipRatio)
            .Field("AllWheelFrontTorqueSplit", &VehicleTuningParams::AllWheelFrontTorqueSplit)
            .Field("ReverseGearRatio", &VehicleTuningParams::ReverseGearRatio)
            .Field("MaxSteerAngleDeg", &VehicleTuningParams::MaxSteerAngleDeg)
            .Field("HighSpeedSteerAngleDeg", &VehicleTuningParams::HighSpeedSteerAngleDeg)
            .Field("HighSpeedSteerThresholdKmh", &VehicleTuningParams::HighSpeedSteerThresholdKmh)
            .Field("SteerRateDegPerSec", &VehicleTuningParams::SteerRateDegPerSec)
            .Field("SteerReturnRateDegPerSec", &VehicleTuningParams::SteerReturnRateDegPerSec)
            .Field("WheelBaseHalfZ", &VehicleTuningParams::WheelBaseHalfZ)
            .Field("TrackHalfWidthX", &VehicleTuningParams::TrackHalfWidthX)
            .Field("WheelMountHeightY", &VehicleTuningParams::WheelMountHeightY)
            .Field("WheelRadiusM", &VehicleTuningParams::WheelRadiusM)
            .Field("WheelWidthM", &VehicleTuningParams::WheelWidthM)
            .Field("WheelMassKg", &VehicleTuningParams::WheelMassKg)
            .Field("SuspensionMinLengthM", &VehicleTuningParams::SuspensionMinLengthM)
            .Field("SuspensionMaxLengthM", &VehicleTuningParams::SuspensionMaxLengthM)
            .Field("SuspensionPreloadM", &VehicleTuningParams::SuspensionPreloadM)
            .Field("FrontSpringFrequencyHz", &VehicleTuningParams::FrontSpringFrequencyHz)
            .Field("FrontSpringDamping", &VehicleTuningParams::FrontSpringDamping)
            .Field("RearSpringFrequencyHz", &VehicleTuningParams::RearSpringFrequencyHz)
            .Field("RearSpringDamping", &VehicleTuningParams::RearSpringDamping)
            .Field("FrontAntiRollStiffness", &VehicleTuningParams::FrontAntiRollStiffness)
            .Field("RearAntiRollStiffness", &VehicleTuningParams::RearAntiRollStiffness)
            .Field("FrontBrakeTorqueNm", &VehicleTuningParams::FrontBrakeTorqueNm)
            .Field("RearBrakeTorqueNm", &VehicleTuningParams::RearBrakeTorqueNm)
            .Field("HandbrakeTorqueNm", &VehicleTuningParams::HandbrakeTorqueNm)
            .Field("FrontLongitudinalGrip", &VehicleTuningParams::FrontLongitudinalGrip)
            .Field("RearLongitudinalGrip", &VehicleTuningParams::RearLongitudinalGrip)
            .Field("FrontLateralGrip", &VehicleTuningParams::FrontLateralGrip)
            .Field("RearLateralGrip", &VehicleTuningParams::RearLateralGrip)
            .Field("HandbrakeRearLateralGripMultiplier", &VehicleTuningParams::HandbrakeRearLateralGripMultiplier)
            .Field("DriftSlipAngleThresholdDeg", &VehicleTuningParams::DriftSlipAngleThresholdDeg)
            .Field("DriftMinSpeedKmh", &VehicleTuningParams::DriftMinSpeedKmh)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& VehicleComponent::DescribeType() {
    constexpr core::FieldFlags TelemetryFlags = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<VehicleComponent>("Vehicle", "4-wheel Jolt vehicle physics constraint & wheel telemetry.")
            .Field("Enabled", &VehicleComponent::Enabled)
            .Field("TuningProfile", &VehicleComponent::TuningProfile)
            .Field("ThrottleInput", &VehicleComponent::ThrottleInput)
            .Field("BrakeInput", &VehicleComponent::BrakeInput)
            .Field("SteerInput", &VehicleComponent::SteerInput)
            .Field("HandbrakeInput", &VehicleComponent::HandbrakeInput)
            .Field("ParkingBrakeEngaged", &VehicleComponent::ParkingBrakeEngaged)
            .Field("ForwardSpeedMps", &VehicleComponent::ForwardSpeedMps, TelemetryFlags)
            .Field("SpeedKmh", &VehicleComponent::SpeedKmh, TelemetryFlags)
            .Field("EngineRpm", &VehicleComponent::EngineRpm, TelemetryFlags)
            .Field("CurrentGear", &VehicleComponent::CurrentGear, TelemetryFlags)
            .Field("CurrentSteerAngleDeg", &VehicleComponent::CurrentSteerAngleDeg, TelemetryFlags)
            .Field("GroundedWheelCount", &VehicleComponent::GroundedWheelCount, TelemetryFlags)
            .Field("IsDrifting", &VehicleComponent::IsDrifting, TelemetryFlags)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& VehicleWheelVisualComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<VehicleWheelVisualComponent>(
            "VehicleWheelVisual",
            "Synchronizes a visual wheel mesh entity with a simulated Jolt wheel."
        )
            .Field(
                "Vehicle",
                &VehicleWheelVisualComponent::Vehicle,
                core::FieldFlags::Default,
                "UUID of the Vehicle entity whose wheel this entity shows"
            )
            .Field("WheelIndex", &VehicleWheelVisualComponent::WheelIndex)
            .Field("ModelRightAxis", &VehicleWheelVisualComponent::ModelRightAxis)
            .Field("ModelUpAxis", &VehicleWheelVisualComponent::ModelUpAxis)
            .Build();
    return Descriptor;
}

bool VehicleTuningTraits::Validate(const Params& Candidate, std::string& OutError) {
    // Constraints are enforced by PatchProfile, which also owns the non-reflected fields.
    (void)Candidate;
    (void)OutError;
    return true;
}

nlohmann::json VehicleTuningTraits::SerializeProfile(const Params& Profile) {
    return SerializeTuningProfile(Profile);
}

bool VehicleTuningTraits::PatchProfile(Params& InOutProfile, const nlohmann::json& Patch, std::string& OutError) {
    return PatchTuningProfile(InOutProfile, Patch, OutError);
}

namespace {

// Brake input (0..1, of each wheel's max brake torque) while throttle and brake are both held (launch hold).
constexpr f32 LaunchHoldBrakeScale = 0.65f;
// Brake input on all wheels while the parking brake holds a stopped vehicle (the handbrake is also full on).
constexpr f32 ParkedBrakeCommand = 0.5f;

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
bool ConfigureVehicleConstraintOnBody(
    PhysicsWorld::ImplState& State,
    JoltSimulationState& Sim,
    TrackedVehicleRecord& Record,
    const VehicleTuningParams& Tuning,
    const core::Vec3& WorldScale,
    f32 PreserveRpm,
    i32 PreserveGear,
    const std::array<f32, 4>& PreserveSpinAngles,
    const std::array<f32, 4>& PreserveAngularVelocities
) {
    if (Record.Constraint != nullptr) {
        Sim.JoltSystem.RemoveStepListener(Record.Constraint.GetPtr());
        Sim.JoltSystem.RemoveConstraint(Record.Constraint.GetPtr());
        Record.Constraint = nullptr;
        Record.Controller = nullptr;
    }

    JPH::BodyInterface& BodyInterface = Sim.JoltSystem.GetBodyInterface();
    const JPH::RefConst<JPH::Shape> ChassisShape = BuildVehicleChassisShape(Sim, Tuning, WorldScale);
    BodyInterface.SetShape(Record.ChassisBodyId, ChassisShape, false, JPH::EActivation::Activate);
    BodyInterface.SetFriction(Record.ChassisBodyId, State.Surfaces.Get(SurfaceType::Metal).Friction);
    BodyInterface.SetRestitution(Record.ChassisBodyId, State.Surfaces.Get(SurfaceType::Metal).Restitution);

    {
        JPH::BodyLockWrite Lock(Sim.JoltSystem.GetBodyLockInterface(), Record.ChassisBodyId);
        if (!Lock.Succeeded()) {
            return false;
        }
        JPH::Body& ChassisBody = Lock.GetBody();
        JPH::MassProperties MassProps = ChassisShape->GetMassProperties();
        MassProps.ScaleToMass(std::max(50.0f, Tuning.ChassisMassKg));
        ChassisBody.GetMotionProperties()->SetMassProperties(JPH::EAllowedDOFs::All, MassProps);
        ChassisBody.GetMotionProperties()->SetLinearDamping(std::max(0.0f, Tuning.LinearDamping));
        ChassisBody.GetMotionProperties()->SetAngularDamping(std::max(0.0f, Tuning.AngularDamping));

        JPH::VehicleConstraintSettings VehicleSettings;
        VehicleSettings.mUp = JPH::Vec3(0.0f, 1.0f, 0.0f);
        VehicleSettings.mForward = JPH::Vec3(0.0f, 0.0f, 1.0f);
        VehicleSettings.mMaxPitchRollAngle =
            core::ToRadians(std::clamp(Tuning.MaxPitchRollAngleDeg, core::Degrees{15.0f}, core::Degrees{179.0f})).Value;

        const f32 MaxSteerRad =
            core::ToRadians(std::clamp(Tuning.MaxSteerAngleDeg, core::Degrees{1.0f}, core::Degrees{75.0f})).Value;
        const f32 WheelInertia = std::max(0.05f, 0.5f * Tuning.WheelMassKg * Tuning.WheelRadiusM * Tuning.WheelRadiusM);

        // 4 wheels: 0=FrontRight (-X,+Z), 1=FrontLeft (+X,+Z), 2=RearRight (-X,-Z), 3=RearLeft (+X,-Z); local -X
        // is the vehicle's right. Jolt's differential and anti-roll bar "left/right" below only pair the two wheels
        // of an axle (even split), so which of the pair is called left does not matter.
        const std::array<JPH::Vec3, 4> WheelMounts = {{
            JPH::Vec3(-Tuning.TrackHalfWidthX, Tuning.WheelMountHeightY, Tuning.WheelBaseHalfZ),
            JPH::Vec3(Tuning.TrackHalfWidthX, Tuning.WheelMountHeightY, Tuning.WheelBaseHalfZ),
            JPH::Vec3(-Tuning.TrackHalfWidthX, Tuning.WheelMountHeightY, -Tuning.WheelBaseHalfZ),
            JPH::Vec3(Tuning.TrackHalfWidthX, Tuning.WheelMountHeightY, -Tuning.WheelBaseHalfZ),
        }};

        VehicleSettings.mWheels.resize(4);
        for (usize Index = 0; Index < 4u; ++Index) {
            const bool IsFront = (Index < 2u);
            auto* Ws = new JPH::WheelSettingsWV();
            Ws->mPosition = WheelMounts[Index];
            Ws->mSuspensionDirection = JPH::Vec3(0.0f, -1.0f, 0.0f);
            Ws->mSteeringAxis = JPH::Vec3(0.0f, 1.0f, 0.0f);
            Ws->mWheelUp = JPH::Vec3(0.0f, 1.0f, 0.0f);
            Ws->mWheelForward = JPH::Vec3(0.0f, 0.0f, 1.0f);
            Ws->mSuspensionMinLength = std::max(0.02f, Tuning.SuspensionMinLengthM);
            Ws->mSuspensionMaxLength = std::max(Ws->mSuspensionMinLength + 0.02f, Tuning.SuspensionMaxLengthM);
            Ws->mSuspensionPreloadLength = std::max(0.0f, Tuning.SuspensionPreloadM);
            Ws->mSuspensionSpring.mMode = JPH::ESpringMode::FrequencyAndDamping;
            Ws->mSuspensionSpring.mFrequency =
                std::max(0.05f, IsFront ? Tuning.FrontSpringFrequencyHz : Tuning.RearSpringFrequencyHz);
            Ws->mSuspensionSpring.mDamping =
                std::max(0.0f, IsFront ? Tuning.FrontSpringDamping : Tuning.RearSpringDamping);
            Ws->mRadius = std::max(0.08f, Tuning.WheelRadiusM);
            Ws->mWidth = std::max(0.04f, Tuning.WheelWidthM);
            Ws->mInertia = WheelInertia;
            Ws->mAngularDamping = 0.20f;
            Ws->mMaxSteerAngle = IsFront ? MaxSteerRad : 0.0f;
            Ws->mMaxBrakeTorque = std::max(0.0f, IsFront ? Tuning.FrontBrakeTorqueNm : Tuning.RearBrakeTorqueNm);
            Ws->mMaxHandBrakeTorque = IsFront ? 0.0f : std::max(0.0f, Tuning.HandbrakeTorqueNm);

            PopulateTireFrictionCurves(
                *Ws,
                IsFront ? Tuning.FrontLongitudinalGrip : Tuning.RearLongitudinalGrip,
                IsFront ? Tuning.FrontLateralGrip : Tuning.RearLateralGrip
            );

            VehicleSettings.mWheels[Index] = Ws;
        }

        auto* ControllerSettings = new JPH::WheeledVehicleControllerSettings();
        ControllerSettings->mEngine.mMaxTorque = std::max(10.0f, Tuning.MaxEngineTorqueNm);
        ControllerSettings->mEngine.mMinRPM = std::max(100.0f, Tuning.MinEngineRpm);
        ControllerSettings->mEngine.mMaxRPM =
            std::max(ControllerSettings->mEngine.mMinRPM + 200.0f, Tuning.MaxEngineRpm);
        ControllerSettings->mEngine.mInertia = std::max(0.05f, Tuning.EngineInertia);
        ControllerSettings->mEngine.mAngularDamping = std::max(0.0f, Tuning.EngineDamping);
        ControllerSettings->mEngine.mNormalizedTorque.Clear();
        ControllerSettings->mEngine.mNormalizedTorque.AddPoint(0.0f, 0.86f);
        ControllerSettings->mEngine.mNormalizedTorque.AddPoint(0.30f, 0.98f);
        ControllerSettings->mEngine.mNormalizedTorque.AddPoint(0.65f, 1.00f);
        ControllerSettings->mEngine.mNormalizedTorque.AddPoint(1.00f, 0.86f);

        ControllerSettings->mTransmission.mMode = JPH::ETransmissionMode::Auto;
        ControllerSettings->mTransmission.mGearRatios.clear();
        for (const f32 Gear : Tuning.ForwardGearRatios) {
            if (std::isfinite(Gear) && Gear > 0.05f) {
                ControllerSettings->mTransmission.mGearRatios.push_back(Gear);
            }
        }
        if (ControllerSettings->mTransmission.mGearRatios.empty()) {
            ControllerSettings->mTransmission.mGearRatios.push_back(2.66f);
        }
        ControllerSettings->mTransmission.mReverseGearRatios = {std::min(-0.2f, Tuning.ReverseGearRatio)};
        ControllerSettings->mTransmission.mSwitchTime = std::max(0.0f, Tuning.GearSwitchTimeSec);
        ControllerSettings->mTransmission.mClutchReleaseTime = std::max(0.0f, Tuning.ClutchReleaseTimeSec);
        ControllerSettings->mTransmission.mSwitchLatency = std::max(0.0f, Tuning.GearSwitchLatencySec);
        ControllerSettings->mTransmission.mShiftDownRPM =
            std::max(ControllerSettings->mEngine.mMinRPM, Tuning.ShiftDownRpm);
        ControllerSettings->mTransmission.mShiftUpRPM =
            std::max(ControllerSettings->mTransmission.mShiftDownRPM + 100.0f, Tuning.ShiftUpRpm);
        ControllerSettings->mTransmission.mClutchStrength = std::max(1.0f, Tuning.ClutchStrength);
        ControllerSettings->mDifferentialLimitedSlipRatio = std::max(1.05f, Tuning.LimitedSlipRatio);

        const f32 SafeDiffRatio = std::max(0.05f, Tuning.DifferentialRatio);
        if (Tuning.DriveType == VehicleDriveType::FrontWheelDrive) {
            JPH::VehicleDifferentialSettings Diff{};
            Diff.mLeftWheel = 0;
            Diff.mRightWheel = 1;
            Diff.mDifferentialRatio = SafeDiffRatio;
            Diff.mLimitedSlipRatio = std::max(1.05f, Tuning.LimitedSlipRatio);
            Diff.mEngineTorqueRatio = 1.0f;
            ControllerSettings->mDifferentials.push_back(Diff);
        } else if (Tuning.DriveType == VehicleDriveType::AllWheelDrive) {
            const f32 FrontSplit = std::clamp(Tuning.AllWheelFrontTorqueSplit, 0.1f, 0.9f);
            JPH::VehicleDifferentialSettings FrontDiff{};
            FrontDiff.mLeftWheel = 0;
            FrontDiff.mRightWheel = 1;
            FrontDiff.mDifferentialRatio = SafeDiffRatio;
            FrontDiff.mLimitedSlipRatio = std::max(1.05f, Tuning.LimitedSlipRatio);
            FrontDiff.mEngineTorqueRatio = FrontSplit;

            JPH::VehicleDifferentialSettings RearDiff{};
            RearDiff.mLeftWheel = 2;
            RearDiff.mRightWheel = 3;
            RearDiff.mDifferentialRatio = SafeDiffRatio;
            RearDiff.mLimitedSlipRatio = std::max(1.05f, Tuning.LimitedSlipRatio);
            RearDiff.mEngineTorqueRatio = 1.0f - FrontSplit;

            ControllerSettings->mDifferentials.push_back(FrontDiff);
            ControllerSettings->mDifferentials.push_back(RearDiff);
        } else {
            JPH::VehicleDifferentialSettings RearDiff{};
            RearDiff.mLeftWheel = 2;
            RearDiff.mRightWheel = 3;
            RearDiff.mDifferentialRatio = SafeDiffRatio;
            RearDiff.mLimitedSlipRatio = std::max(1.05f, Tuning.LimitedSlipRatio);
            RearDiff.mEngineTorqueRatio = 1.0f;
            ControllerSettings->mDifferentials.push_back(RearDiff);
        }

        const auto MaxForwardGear = static_cast<i32>(ControllerSettings->mTransmission.mGearRatios.size());
        const auto MaxReverseGear = static_cast<i32>(ControllerSettings->mTransmission.mReverseGearRatios.size());

        VehicleSettings.mController = ControllerSettings;

        if (Tuning.FrontAntiRollStiffness > 0.0f) {
            JPH::VehicleAntiRollBar FrontAntiRollBar{};
            FrontAntiRollBar.mLeftWheel = 0;
            FrontAntiRollBar.mRightWheel = 1;
            FrontAntiRollBar.mStiffness = Tuning.FrontAntiRollStiffness;
            VehicleSettings.mAntiRollBars.push_back(FrontAntiRollBar);
        }
        if (Tuning.RearAntiRollStiffness > 0.0f) {
            JPH::VehicleAntiRollBar RearAntiRollBar{};
            RearAntiRollBar.mLeftWheel = 2;
            RearAntiRollBar.mRightWheel = 3;
            RearAntiRollBar.mStiffness = Tuning.RearAntiRollStiffness;
            VehicleSettings.mAntiRollBars.push_back(RearAntiRollBar);
        }

        Record.CollisionTester =
            new JPH::VehicleCollisionTesterCastCylinder(ToObjectLayer(PhysicsLayer::VehicleChassis), 0.12f);
        Record.CollisionTester->SetObjectLayerFilter(&Record.WheelLayerFilter);

        Record.Constraint = new JPH::VehicleConstraint(ChassisBody, VehicleSettings);
        Record.Constraint->SetVehicleCollisionTester(Record.CollisionTester.GetPtr());
        Record.Controller = static_cast<JPH::WheeledVehicleController*>(Record.Constraint->GetController());

        PhysicsWorld::ImplState* StatePtr = &State;
        JoltSimulationState* SimPtr = &Sim;
        TrackedVehicleRecord* RecordPtr = &Record;
        Record.Constraint->SetCombineFriction([StatePtr, SimPtr, RecordPtr](
                                                  JPH::uint WheelIndex,
                                                  float& IoLongFriction,
                                                  float& IoLateralFriction,
                                                  const JPH::Body& GroundBody,
                                                  const JPH::SubShapeID& SubShapeId
                                              ) {
            const SurfaceType GroundSurf = SimPtr->ResolveSubShapeSurface(GroundBody, SubShapeId);
            if (WheelIndex < 4u) {
                RecordPtr->WheelSurfaces[WheelIndex] = GroundSurf;
            }
            const f32 SurfaceGrip = StatePtr->Surfaces.Get(GroundSurf).TireGripMultiplier;
            IoLongFriction *= SurfaceGrip;
            IoLateralFriction *= SurfaceGrip;

            if (RecordPtr->HandbrakeActive && WheelIndex >= 2u) {
                IoLateralFriction *= RecordPtr->ActiveTuning.HandbrakeRearLateralGripMultiplier;
            }
        });

        if (Record.Controller != nullptr) {
            Record.Controller->GetEngine().SetCurrentRPM(
                std::clamp(PreserveRpm, ControllerSettings->mEngine.mMinRPM, ControllerSettings->mEngine.mMaxRPM)
            );
            const i32 ClampedGear = std::clamp(PreserveGear, -MaxReverseGear, MaxForwardGear);
            if (ClampedGear != 0) {
                Record.Controller->GetTransmission().Set(ClampedGear, 1.0f);
            }
        }
        for (u32 WheelIndex = 0; WheelIndex < 4u; ++WheelIndex) {
            if (JPH::Wheel* WheelPtr = Record.Constraint->GetWheel(WheelIndex)) {
                WheelPtr->SetRotationAngle(PreserveSpinAngles[WheelIndex]);
                WheelPtr->SetAngularVelocity(PreserveAngularVelocities[WheelIndex]);
            }
        }
    }

    Sim.JoltSystem.AddConstraint(Record.Constraint.GetPtr());
    Sim.JoltSystem.AddStepListener(Record.Constraint.GetPtr());

    Record.ActiveTuning = Tuning;
    Record.AppliedTuningRevision = State.VehicleTuning.GetRevision();
    return true;
}

}  // namespace

void DestroyTrackedVehicle(JoltSimulationState& Sim, world::EntityId Entity) {
    if (!Entity.IsValid()) {
        return;
    }
    const u64 Key = Entity.Pack64();
    const auto Found = Sim.VehiclesByEntity.find(Key);
    if (Found == Sim.VehiclesByEntity.end()) {
        return;
    }

    TrackedVehicleRecord& Record = *Found->second;
    if (Record.Constraint != nullptr) {
        Sim.JoltSystem.RemoveStepListener(Record.Constraint.GetPtr());
        Sim.JoltSystem.RemoveConstraint(Record.Constraint.GetPtr());
        Record.Constraint = nullptr;
        Record.Controller = nullptr;
    }
    if (!Record.ChassisBodyId.IsInvalid()) {
        JPH::BodyInterface& BodyInterface = Sim.JoltSystem.GetBodyInterface();
        BodyInterface.RemoveBody(Record.ChassisBodyId);
        BodyInterface.DestroyBody(Record.ChassisBodyId);
    }
    Sim.BodiesByEntity.erase(Key);
    Sim.VehiclesByEntity.erase(Found);
}

void DestroyAllTrackedVehicles(JoltSimulationState& Sim) {
    std::vector<u64> Keys;
    Keys.reserve(Sim.VehiclesByEntity.size());
    for (const auto& [Key, _] : Sim.VehiclesByEntity) {
        Keys.push_back(Key);
    }
    std::ranges::sort(Keys);
    for (const u64 Key : Keys) {
        DestroyTrackedVehicle(Sim, world::EntityId::Unpack64(Key));
    }
}

void SyncVehiclesFromWorld(
    PhysicsWorld::ImplState& State,
    JoltSimulationState& Sim,
    world::World& TargetWorld,
    f64 /*FixedDeltaSec*/
) {
    PLANA_PROFILE_SCOPE("PhysicsWorld::SyncVehiclesFromWorld");

    JPH::BodyInterface& BodyInterface = Sim.JoltSystem.GetBodyInterface();

    std::vector<u64> StaleKeys;
    for (const auto& [Key, _] : Sim.VehiclesByEntity) {
        const world::EntityId Entity = world::EntityId::Unpack64(Key);
        const auto* Transform = TargetWorld.TryGet<world::TransformComponent>(Entity);
        const auto* Vehicle = TargetWorld.TryGet<VehicleComponent>(Entity);
        if (!TargetWorld.IsAlive(Entity) || Transform == nullptr || Vehicle == nullptr || !Vehicle->Enabled) {
            StaleKeys.push_back(Key);
        }
    }
    std::ranges::sort(StaleKeys);
    for (const u64 Key : StaleKeys) {
        DestroyTrackedVehicle(Sim, world::EntityId::Unpack64(Key));
    }

    TargetWorld.EachDeterministic<world::TransformComponent, VehicleComponent>(
        [&](world::EntityId Entity, const world::TransformComponent& Transform, const VehicleComponent& Vehicle) {
            if (!Vehicle.Enabled) {
                return;
            }
            const u64 Key = Entity.Pack64();
            const VehicleTuningParams& Tuning = State.VehicleTuning.GetProfile(Vehicle.TuningProfile);

            auto ExistingVehicleIt = Sim.VehiclesByEntity.find(Key);
            if (ExistingVehicleIt == Sim.VehiclesByEntity.end()) {
                // VehicleChassis takes authoritative ownership over CharacterInner /
                // StandaloneCollider.
                DestroyTrackedCharacter(Sim, Entity, &TargetWorld);
                if (const auto OldBodyIt = Sim.BodiesByEntity.find(Key); OldBodyIt != Sim.BodiesByEntity.end()) {
                    if (OldBodyIt->second.Owner == BodyOwnerKind::StandaloneCollider &&
                        !OldBodyIt->second.BodyId.IsInvalid()) {
                        BodyInterface.RemoveBody(OldBodyIt->second.BodyId);
                        BodyInterface.DestroyBody(OldBodyIt->second.BodyId);
                    }
                    Sim.BodiesByEntity.erase(OldBodyIt);
                }

                JPH::RefConst<JPH::Shape> ChassisShape = BuildVehicleChassisShape(Sim, Tuning, Transform.Scale);

                JPH::BodyCreationSettings BodySettings(
                    ChassisShape,
                    ToJoltRVec3(Transform.Position),
                    ToJoltQuat(Transform.Rotation),
                    JPH::EMotionType::Dynamic,
                    ToObjectLayer(PhysicsLayer::VehicleChassis)
                );
                BodySettings.mUserData = Key;
                BodySettings.mFriction = State.Surfaces.Get(SurfaceType::Metal).Friction;
                BodySettings.mRestitution = State.Surfaces.Get(SurfaceType::Metal).Restitution;
                BodySettings.mLinearDamping = std::max(0.0f, Tuning.LinearDamping);
                BodySettings.mAngularDamping = std::max(0.0f, Tuning.AngularDamping);
                BodySettings.mMotionQuality = JPH::EMotionQuality::LinearCast;
                BodySettings.mAllowSleeping = true;
                BodySettings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
                BodySettings.mMassPropertiesOverride.mMass = std::max(50.0f, Tuning.ChassisMassKg);

                if (const auto* RigidBody = TargetWorld.TryGet<RigidBodyComponent>(Entity)) {
                    BodySettings.mLinearVelocity = ToJoltVec3(RigidBody->LinearVelocity);
                    BodySettings.mAngularVelocity = ToJoltVec3(RigidBody->AngularVelocityRad);
                }

                const JPH::BodyID ChassisId = BodyInterface.CreateAndAddBody(BodySettings, JPH::EActivation::Activate);
                if (ChassisId.IsInvalid()) {
                    return;
                }

                auto NewRecord = std::make_unique<TrackedVehicleRecord>();
                NewRecord->Entity = Entity;
                NewRecord->ChassisBodyId = ChassisId;
                NewRecord->ProfileName = Vehicle.TuningProfile;
                NewRecord->LastPosition = Transform.Position;
                NewRecord->LastRotation = SafeNormalizeQuat(Transform.Rotation);
                NewRecord->LastScale = Transform.Scale;

                // A rebuilt record resumes the drivetrain and wheels from the carried component state (a fresh scene
                // starts with the defaults: idle RPM, neutral, wheels at rest).
                std::array<f32, 4> CarriedAngles{0.0f, 0.0f, 0.0f, 0.0f};
                std::array<f32, 4> CarriedAngularVelocity{0.0f, 0.0f, 0.0f, 0.0f};
                for (usize Index = 0; Index < 4u; ++Index) {
                    CarriedAngles[Index] = Vehicle.Wheels[Index].SpinAngleRad;
                    CarriedAngularVelocity[Index] = Vehicle.Wheels[Index].AngularVelocityRad;
                }
                const f32 CarriedRpm = std::clamp(
                    Vehicle.EngineRpm,
                    Tuning.MinEngineRpm,
                    std::max(Tuning.MinEngineRpm, Tuning.MaxEngineRpm)
                );
                if (!ConfigureVehicleConstraintOnBody(
                        State,
                        Sim,
                        *NewRecord,
                        Tuning,
                        Transform.Scale,
                        CarriedRpm,
                        Vehicle.CurrentGear,
                        CarriedAngles,
                        CarriedAngularVelocity
                    )) {
                    BodyInterface.RemoveBody(ChassisId);
                    BodyInterface.DestroyBody(ChassisId);
                    return;
                }

                Sim.BodiesByEntity.emplace(
                    Key,
                    TrackedBodyRecord{
                        .Entity = Entity,
                        .BodyId = ChassisId,
                        .MotionKind = BodyMotionKind::Dynamic,
                        .Layer = PhysicsLayer::VehicleChassis,
                        .Surface = SurfaceType::Metal,
                        .Owner = BodyOwnerKind::VehicleChassis,
                        .LastPosition = Transform.Position,
                        .LastRotation = SafeNormalizeQuat(Transform.Rotation),
                        .LastScale = Transform.Scale,
                    }
                );
                Sim.VehiclesByEntity.emplace(Key, std::move(NewRecord));
                return;
            }

            TrackedVehicleRecord& Record = *ExistingVehicleIt->second;

            const core::Vec3 ScaleDiff = Transform.Scale - Record.LastScale;
            const bool ScaleChanged = glm::dot(ScaleDiff, ScaleDiff) > 1e-8f;

            // Zero-restart Live Tuning rebuild if profile, tuning revision, or scale changed!
            if (Record.AppliedTuningRevision != State.VehicleTuning.GetRevision() ||
                Record.ProfileName != Vehicle.TuningProfile || ScaleChanged) {
                f32 PreviousRpm = Tuning.MinEngineRpm;
                i32 PreviousGear = 0;
                std::array<f32, 4> PreviousAngles{0.0f, 0.0f, 0.0f, 0.0f};
                std::array<f32, 4> PreviousAngularVelocity{0.0f, 0.0f, 0.0f, 0.0f};
                if (Record.Controller != nullptr) {
                    PreviousRpm = Record.Controller->GetEngine().GetCurrentRPM();
                    PreviousGear = Record.Controller->GetTransmission().GetCurrentGear();
                }
                if (Record.Constraint != nullptr) {
                    for (u32 Index = 0; Index < 4u; ++Index) {
                        if (const JPH::Wheel* WPtr = Record.Constraint->GetWheel(Index)) {
                            PreviousAngles[Index] = WPtr->GetRotationAngle();
                            PreviousAngularVelocity[Index] = WPtr->GetAngularVelocity();
                        }
                    }
                }
                Record.ProfileName = Vehicle.TuningProfile;
                Record.LastScale = Transform.Scale;
                ConfigureVehicleConstraintOnBody(
                    State,
                    Sim,
                    Record,
                    Tuning,
                    Transform.Scale,
                    PreviousRpm,
                    PreviousGear,
                    PreviousAngles,
                    PreviousAngularVelocity
                );
            }

            // Apply explicit ECS transform teleports (e.g. DevTools gizmo or scene reload).
            const core::Quat SafeRotation = SafeNormalizeQuat(Transform.Rotation);
            const bool Teleported = (Transform.Position.DistanceSquaredTo(Record.LastPosition) > 1e-8) ||
                (std::abs(glm::dot(SafeRotation, SafeNormalizeQuat(Record.LastRotation))) < 0.99999f);
            if (Teleported) {
                BodyInterface.SetPositionAndRotation(
                    Record.ChassisBodyId,
                    ToJoltRVec3(Transform.Position),
                    ToJoltQuat(SafeRotation),
                    JPH::EActivation::Activate
                );
                Record.LastPosition = Transform.Position;
                Record.LastRotation = SafeRotation;
                if (auto BodyIt = Sim.BodiesByEntity.find(Key); BodyIt != Sim.BodiesByEntity.end()) {
                    BodyIt->second.LastPosition = Transform.Position;
                    BodyIt->second.LastRotation = SafeRotation;
                }
            }
        }
    );
}

void StepVehiclesPreUpdate(
    PhysicsWorld::ImplState& /*State*/,
    JoltSimulationState& Sim,
    world::World& TargetWorld,
    f64 FixedDeltaSec
) {
    if (Sim.VehiclesByEntity.empty() || FixedDeltaSec <= 0.0) {
        return;
    }

    JPH::BodyInterface& BodyInterface = Sim.JoltSystem.GetBodyInterface();
    const auto DeltaSec = static_cast<f32>(FixedDeltaSec);

    std::vector<u64> SortedKeys;
    SortedKeys.reserve(Sim.VehiclesByEntity.size());
    for (const auto& [Key, _] : Sim.VehiclesByEntity) {
        SortedKeys.push_back(Key);
    }
    std::ranges::sort(SortedKeys);

    for (const u64 Key : SortedKeys) {
        TrackedVehicleRecord& Record = *Sim.VehiclesByEntity.at(Key);
        auto* Vehicle = TargetWorld.TryGet<VehicleComponent>(Record.Entity);
        if (Vehicle == nullptr || !Vehicle->Enabled || Record.Controller == nullptr) {
            continue;
        }

        const VehicleTuningParams& Tuning = Record.ActiveTuning;
        const JPH::Quat ChassisRotation = BodyInterface.GetRotation(Record.ChassisBodyId);
        const JPH::Vec3 LinearVelocity = BodyInterface.GetLinearVelocity(Record.ChassisBodyId);
        const JPH::Vec3 WorldForward = ChassisRotation * JPH::Vec3(0.0f, 0.0f, 1.0f);
        const JPH::Vec3 WorldUp = ChassisRotation * JPH::Vec3(0.0f, 1.0f, 0.0f);

        const f32 ForwardMps = LinearVelocity.Dot(WorldForward);
        const f32 SpeedMps = LinearVelocity.Length();
        const f32 SpeedKmh = SpeedMps * 3.6f;

        // Speed-sensitive steering limit & fast self-centering / counter-steer smoothing.
        const f32 SpeedRatio = (Tuning.HighSpeedSteerThresholdKmh > 1.0f)
            ? std::clamp(SpeedKmh / Tuning.HighSpeedSteerThresholdKmh, 0.0f, 1.0f)
            : 0.0f;
        const f32 HighSpeedScale = std::clamp(
            Tuning.HighSpeedSteerAngleDeg.Value / std::max(1.0f, Tuning.MaxSteerAngleDeg.Value),
            0.10f,
            1.0f
        );
        const f32 EffectiveSteerScale = glm::mix(1.0f, HighSpeedScale, SpeedRatio);
        Vehicle->EffectiveSteerScale = EffectiveSteerScale;
        const f32 DesiredSteer = std::clamp(Vehicle->SteerInput, -1.0f, 1.0f) * EffectiveSteerScale;
        const bool IsReturningOrCounterSteering =
            (std::abs(DesiredSteer) < 0.02f) || (DesiredSteer * Vehicle->CurrentSteerInput < 0.0f);
        const f32 EffectiveRateDegPerSec = IsReturningOrCounterSteering
            ? std::max(Tuning.SteerRateDegPerSec, Tuning.SteerReturnRateDegPerSec)
            : Tuning.SteerRateDegPerSec;
        const f32 MaxSteerStep = (EffectiveRateDegPerSec / std::max(1.0f, Tuning.MaxSteerAngleDeg.Value)) * DeltaSec;
        // CurrentSteerInput is the carried smoothing state (runtime only), not just telemetry.
        const f32 SteerDelta = std::clamp(DesiredSteer - Vehicle->CurrentSteerInput, -MaxSteerStep, MaxSteerStep);
        Vehicle->CurrentSteerInput = std::clamp(Vehicle->CurrentSteerInput + SteerDelta, -1.0f, 1.0f);

        const f32 RawThrottle = std::clamp(Vehicle->ThrottleInput, 0.0f, 1.0f);
        const f32 RawBrake = std::clamp(Vehicle->BrakeInput, 0.0f, 1.0f);
        const f32 ReverseThresholdMps = std::max(0.2f, Tuning.ReverseTransitionSpeedMps);

        f32 ForwardCommand = 0.0f;
        f32 BrakeCommand = 0.0f;
        f32 HandbrakeCommand = Vehicle->HandbrakeInput ? 1.0f : 0.0f;

        if (RawThrottle > 0.01f && RawBrake <= 0.01f) {
            Vehicle->ParkingBrakeEngaged = false;
            if (ForwardMps < -ReverseThresholdMps) {
                BrakeCommand = RawThrottle;
            } else {
                ForwardCommand = RawThrottle;
            }
        } else if (RawBrake > 0.01f && RawThrottle <= 0.01f) {
            Vehicle->ParkingBrakeEngaged = false;
            if (ForwardMps > ReverseThresholdMps || Vehicle->HandbrakeInput) {
                BrakeCommand = RawBrake;
            } else {
                ForwardCommand = -RawBrake;
            }
        } else if (RawThrottle > 0.01f && RawBrake > 0.01f) {
            // Burnout / launch hold: throttle against the brakes (all four wheels, eased so the driven wheels
            // can still spin).
            ForwardCommand = RawThrottle;
            BrakeCommand = RawBrake * LaunchHoldBrakeScale;
        } else if (Vehicle->ParkingBrakeEngaged) {
            BrakeCommand = ParkedBrakeCommand;
            HandbrakeCommand = 1.0f;
        }

        // Zero-delay forward <-> reverse gear engagement when transitioning near standstill.
        const i32 CurrentGear = Record.Controller->GetTransmission().GetCurrentGear();
        if (ForwardCommand > 0.01f && CurrentGear <= 0) {
            Record.Controller->GetTransmission().Set(1, 1.0f);
        } else if (ForwardCommand < -0.01f && CurrentGear >= 0) {
            Record.Controller->GetTransmission().Set(-1, 1.0f);
        }

        Record.HandbrakeActive = Vehicle->HandbrakeInput;
        Record.Controller->SetDriverInput(ForwardCommand, Vehicle->CurrentSteerInput, BrakeCommand, HandbrakeCommand);

        const bool HasActiveDriverInput = RawThrottle > 0.005f || RawBrake > 0.005f || Vehicle->HandbrakeInput ||
            std::abs(Vehicle->SteerInput) > 0.005f;
        if (HasActiveDriverInput) {
            BodyInterface.ActivateBody(Record.ChassisBodyId);
        }

        // Apply aerodynamic drag and speed-squared downforce when moving.
        if (SpeedMps > 0.25f) {
            const f32 SpeedSquared = SpeedMps * SpeedMps;
            const JPH::Vec3 DragForce =
                -(LinearVelocity / SpeedMps) * (0.5f * Tuning.AeroDragCoefficient * SpeedSquared);
            const JPH::Vec3 DownForce = -WorldUp * (Tuning.AeroDownforceCoefficient * SpeedSquared);
            BodyInterface.AddForce(Record.ChassisBodyId, DragForce + DownForce, JPH::EActivation::DontActivate);
        }
    }
}

void SyncVehiclesToWorld(PhysicsWorld::ImplState& /*State*/, JoltSimulationState& Sim, world::World& TargetWorld) {
    const JPH::BodyInterface& BodyInterface = Sim.JoltSystem.GetBodyInterface();

    std::vector<u64> SortedKeys;
    SortedKeys.reserve(Sim.VehiclesByEntity.size());
    for (const auto& [Key, _] : Sim.VehiclesByEntity) {
        SortedKeys.push_back(Key);
    }
    std::ranges::sort(SortedKeys);

    for (const u64 Key : SortedKeys) {
        TrackedVehicleRecord& Record = *Sim.VehiclesByEntity.at(Key);
        const world::EntityId Entity = Record.Entity;
        if (!TargetWorld.IsAlive(Entity)) {
            continue;
        }

        JPH::RVec3 JoltPosition{};
        JPH::Quat JoltRotation{};
        BodyInterface.GetPositionAndRotation(Record.ChassisBodyId, JoltPosition, JoltRotation);
        const core::WorldPosition64 NewPosition = FromJoltRVec3(JoltPosition);
        const core::Quat NewRotation = FromJoltQuat(JoltRotation);
        const core::Vec3 LinearVelocity = FromJoltVec3(BodyInterface.GetLinearVelocity(Record.ChassisBodyId));
        const core::Vec3 AngularVelocity = FromJoltVec3(BodyInterface.GetAngularVelocity(Record.ChassisBodyId));

        if (auto* Transform = TargetWorld.TryGet<world::TransformComponent>(Entity)) {
            Transform->Position = NewPosition;
            Transform->Rotation = NewRotation;
        }
        if (auto* RigidBody = TargetWorld.TryGet<RigidBodyComponent>(Entity)) {
            RigidBody->LinearVelocity = LinearVelocity;
            RigidBody->AngularVelocityRad = AngularVelocity;
        }

        Record.LastPosition = NewPosition;
        Record.LastRotation = NewRotation;
        if (auto BodyIt = Sim.BodiesByEntity.find(Key); BodyIt != Sim.BodiesByEntity.end()) {
            BodyIt->second.LastPosition = NewPosition;
            BodyIt->second.LastRotation = NewRotation;
            BodyIt->second.LastLinearVelocity = LinearVelocity;
            BodyIt->second.LastAngularVelocity = AngularVelocity;
        }

        if (auto* Vehicle = TargetWorld.TryGet<VehicleComponent>(Entity)) {
            const core::Vec3 WorldForward = NewRotation * core::Vec3{0.0f, 0.0f, 1.0f};
            Vehicle->ForwardSpeedMps = glm::dot(LinearVelocity, WorldForward);
            Vehicle->SpeedKmh = glm::length(LinearVelocity) * 3.6f;

            if (Record.Controller != nullptr) {
                Vehicle->EngineRpm = Record.Controller->GetEngine().GetCurrentRPM();
                Vehicle->CurrentGear = Record.Controller->GetTransmission().GetCurrentGear();
            }

            u32 GroundedCount = 0;
            f32 MaxRearSlipDeg = 0.0f;
            SurfaceType DomSurf = SurfaceType::Asphalt;

            if (Record.Constraint != nullptr) {
                for (u32 Index = 0; Index < 4u; ++Index) {
                    const auto* WheelPtr = static_cast<const JPH::WheelWV*>(Record.Constraint->GetWheel(Index));
                    VehicleWheelTelemetry& Telemetry = Vehicle->Wheels[Index];
                    if (WheelPtr == nullptr) {
                        Telemetry = VehicleWheelTelemetry{};
                        continue;
                    }
                    Telemetry.Grounded = WheelPtr->HasContact();
                    Telemetry.ContactSurface = Telemetry.Grounded ? Record.WheelSurfaces[Index] : SurfaceType::Default;
                    Telemetry.SuspensionLengthM = WheelPtr->GetSuspensionLength();
                    Telemetry.SteerAngleRad = WheelPtr->GetSteerAngle();
                    Telemetry.SpinAngleRad = WheelPtr->GetRotationAngle();
                    Telemetry.AngularVelocityRad = WheelPtr->GetAngularVelocity();
                    Telemetry.LongitudinalSlip = WheelPtr->mLongitudinalSlip;
                    Telemetry.LateralSlipDeg = glm::degrees(std::abs(WheelPtr->mLateralSlip));

                    if (Index == 0u) {
                        Vehicle->CurrentSteerAngleDeg = core::ToDegrees(core::Radians{Telemetry.SteerAngleRad});
                    }
                    if (Telemetry.Grounded) {
                        ++GroundedCount;
                        DomSurf = Telemetry.ContactSurface;
                        if (Index >= 2u) {
                            MaxRearSlipDeg = std::max(MaxRearSlipDeg, Telemetry.LateralSlipDeg);
                        }
                    }
                }
            }

            Vehicle->GroundedWheelCount = GroundedCount;
            Vehicle->DominantSurface = DomSurf;
            Vehicle->IsDrifting = (GroundedCount >= 2u) &&
                (Vehicle->SpeedKmh >= Record.ActiveTuning.DriftMinSpeedKmh) &&
                (core::Degrees{MaxRearSlipDeg} >= Record.ActiveTuning.DriftSlipAngleThresholdDeg);
        }
    }

    // Synchronize visual wheel entities to their parent chassis in deterministic EntityId order.
    TargetWorld.EachDeterministic<world::TransformComponent, VehicleWheelVisualComponent>(
        [&](world::EntityId /*WheelEntity*/,
            world::TransformComponent& WheelTransform,
            VehicleWheelVisualComponent& WheelVisual) {
            const world::EntityId VehicleEntity = TargetWorld.Resolve(WheelVisual.Vehicle);
            if (!VehicleEntity.IsValid() || WheelVisual.WheelIndex >= 4u) {
                return;
            }
            const auto RecordIt = Sim.VehiclesByEntity.find(VehicleEntity.Pack64());
            if (RecordIt == Sim.VehiclesByEntity.end() || RecordIt->second->Constraint == nullptr) {
                return;
            }

            const TrackedVehicleRecord& Record = *RecordIt->second;
            JPH::Vec3 RightAxis = ToJoltVec3(WheelVisual.ModelRightAxis);
            if (RightAxis.LengthSq() <= 1e-6f) {
                RightAxis = JPH::Vec3::sAxisX();
            } else {
                RightAxis = RightAxis.Normalized();
            }
            JPH::Vec3 UpAxis = ToJoltVec3(WheelVisual.ModelUpAxis);
            UpAxis -= RightAxis * UpAxis.Dot(RightAxis);
            if (UpAxis.LengthSq() <= 1e-6f) {
                const JPH::Vec3 Fallback =
                    (std::abs(RightAxis.GetY()) < 0.9f) ? JPH::Vec3::sAxisY() : JPH::Vec3::sAxisZ();
                UpAxis = (Fallback - RightAxis * Fallback.Dot(RightAxis)).Normalized();
            } else {
                UpAxis = UpAxis.Normalized();
            }

            const JPH::Mat44 LocalWheelMatrix =
                Record.Constraint->GetWheelLocalTransform(WheelVisual.WheelIndex, RightAxis, UpAxis);
            const core::Vec3 LocalPosition = FromJoltVec3(LocalWheelMatrix.GetTranslation());
            const core::Quat LocalRotation = FromJoltQuat(LocalWheelMatrix.GetQuaternion());

            WheelTransform.Position = Record.LastPosition.Translated(Record.LastRotation * LocalPosition);
            WheelTransform.Rotation = SafeNormalizeQuat(Record.LastRotation * LocalRotation);
        }
    );
}

void EmitVehicleDebugDraw(
    const JoltSimulationState& Sim,
    const world::World& TargetWorld,
    world::DebugDrawBuffer& OutDebugDraw,
    const core::WorldPosition64& ViewOrigin,
    const PhysicsDebugDrawSettings& Settings
) {
    if (!Settings.DrawColliders && !Settings.DrawConstraints) {
        return;
    }
    const f64 MaxDistanceSquared = Settings.MaxDistance * Settings.MaxDistance;

    std::vector<u64> SortedKeys;
    SortedKeys.reserve(Sim.VehiclesByEntity.size());
    for (const auto& [Key, _] : Sim.VehiclesByEntity) {
        SortedKeys.push_back(Key);
    }
    std::ranges::sort(SortedKeys);

    for (const u64 Key : SortedKeys) {
        const TrackedVehicleRecord& Record = *Sim.VehiclesByEntity.at(Key);
        if (Record.LastPosition.DistanceSquaredTo(ViewOrigin) > MaxDistanceSquared || Record.Constraint == nullptr) {
            continue;
        }
        const VehicleTuningParams& Tuning = Record.ActiveTuning;

        if (Settings.DrawColliders) {
            const core::WorldPosition64 BoxCenter =
                Record.LastPosition.Translated(Record.LastRotation * Tuning.ChassisShapeLocalOffset);
            OutDebugDraw.AddWireBox(
                BoxCenter,
                Tuning.ChassisHalfExtents,
                Record.LastRotation,
                core::Vec4{0.15f, 0.85f, 1.0f, 1.0f},
                true,
                1
            );
        }

        if (Settings.DrawConstraints || Settings.DrawColliders) {
            const auto* Vehicle = TargetWorld.TryGet<VehicleComponent>(Record.Entity);
            for (u32 Index = 0; Index < 4u; ++Index) {
                const JPH::Wheel* WheelPtr = Record.Constraint->GetWheel(Index);
                if (WheelPtr == nullptr) {
                    continue;
                }
                const core::Vec3 HardPointLocal = FromJoltVec3(WheelPtr->GetSettings()->mPosition);
                const core::Vec3 SuspensionDirectionLocal = FromJoltVec3(WheelPtr->GetSettings()->mSuspensionDirection);
                const core::WorldPosition64 HardPointWorld =
                    Record.LastPosition.Translated(Record.LastRotation * HardPointLocal);
                const core::WorldPosition64 HubWorld = HardPointWorld.Translated(
                    (Record.LastRotation * SuspensionDirectionLocal) * WheelPtr->GetSuspensionLength()
                );

                const bool Grounded = WheelPtr->HasContact();
                const core::Vec4 SuspensionColor =
                    Grounded ? core::Vec4{0.20f, 1.0f, 0.35f, 1.0f} : core::Vec4{1.0f, 0.30f, 0.25f, 1.0f};
                OutDebugDraw.AddLine(HardPointWorld, HubWorld, SuspensionColor, false, 1);

                const core::Vec4 WheelColor = (Vehicle != nullptr && Vehicle->IsDrifting && Index >= 2u)
                    ? core::Vec4{1.0f, 0.55f, 0.10f, 1.0f}
                    : core::Vec4{0.95f, 0.90f, 0.20f, 1.0f};
                OutDebugDraw.AddWireSphere(HubWorld, Tuning.WheelRadiusM, WheelColor, 12, true, 1);
            }
        }
    }
}

nlohmann::json InspectVehicles(const JoltSimulationState& Sim) {
    nlohmann::json Array = nlohmann::json::array();
    std::vector<u64> SortedKeys;
    SortedKeys.reserve(Sim.VehiclesByEntity.size());
    for (const auto& [Key, _] : Sim.VehiclesByEntity) {
        SortedKeys.push_back(Key);
    }
    std::ranges::sort(SortedKeys);

    for (const u64 Key : SortedKeys) {
        const TrackedVehicleRecord& Record = *Sim.VehiclesByEntity.at(Key);
        f32 Rpm = 0.0f;
        i32 Gear = 0;
        if (Record.Controller != nullptr) {
            Rpm = Record.Controller->GetEngine().GetCurrentRPM();
            Gear = Record.Controller->GetTransmission().GetCurrentGear();
        }
        Array.push_back({
            {"entity_index", Record.Entity.Index},
            {"profile", Record.ProfileName},
            {"rpm", Rpm},
            {"gear", Gear},
            {"handbrake", Record.HandbrakeActive},
        });
    }
    return Array;
}

}  // namespace plana::physics

template class plana::world::ProfileTuningStore<plana::physics::VehicleTuningTraits>;

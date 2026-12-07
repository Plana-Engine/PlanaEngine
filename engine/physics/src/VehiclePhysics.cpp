#include <algorithm>
#include <cmath>
#include <format>
#include <nlohmann/json.hpp>
#include <optional>
#include <utility>
#include <vector>

#include "PhysicsWorldInternal.h"
#include "PhysicsWriteKey.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/VehicleComponents.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/ProfileTuningStoreImpl.h"

namespace plana::physics {

namespace {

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
    // forward_gear_ratios is a list the reflection patch cannot express; every other key goes to the reflected fields.
    core::JsonObjectReader Reader(PatchJson, "vehicle profile patch", core::JsonObjectReader::UnknownKeys::Allow);
    std::optional<std::vector<f32>> Gears;
    Reader.Read("forward_gear_ratios", Gears);
    const auto TooLow = [](f32 Ratio) {
        return Ratio <= 0.05f;
    };
    if (Gears && (Gears->empty() || Gears->size() > 12u || std::ranges::any_of(*Gears, TooLow))) {
        Reader.Fail("forward_gear_ratios", "must be an array of 1..12 numbers, each > 0.05");
    }
    if (!Reader.Finish(OutError)) {
        return false;
    }

    VehicleTuningParams Staged = InOutParams;
    nlohmann::json Filtered = PatchJson;
    if (Gears) {
        Staged.ForwardGearRatios = std::move(*Gears);
        Filtered.erase("forward_gear_ratios");
    }

    if (!Filtered.empty()) {
        if (!VehicleTuningParams::DescribeType().PatchFromJson(&Staged, Filtered, OutError)) {
            return false;
        }
    }

    // Single-field bounds are the .Range / .AtLeast / .AtMost declarations; only relations between fields are here.
    if (Staged.MaxEngineRpm < Staged.MinEngineRpm + 200.0f) {
        OutError = "max_engine_rpm must be at least min_engine_rpm + 200";
        return false;
    }
    if (Staged.ShiftDownRpm < Staged.MinEngineRpm) {
        OutError = "shift_down_rpm must be at least min_engine_rpm";
        return false;
    }
    if (Staged.ShiftUpRpm < Staged.ShiftDownRpm + 100.0f) {
        OutError = "shift_up_rpm must be at least shift_down_rpm + 100";
        return false;
    }
    if (Staged.SuspensionMaxLengthM < Staged.SuspensionMinLengthM + 0.02f) {
        OutError = "suspension_max_length_m must be at least suspension_min_length_m + 0.02";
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
            .EnumField("DriveType", &VehicleTuningParams::DriveType)
            .Field("ChassisMassKg", &VehicleTuningParams::ChassisMassKg)
            .AtLeast(50.0)
            .Field("ChassisHalfExtents", &VehicleTuningParams::ChassisHalfExtents)
            .Field("ChassisShapeLocalOffset", &VehicleTuningParams::ChassisShapeLocalOffset)
            .Field("CenterOfMassOffset", &VehicleTuningParams::CenterOfMassOffset)
            .Field("MaxPitchRollAngleDeg", &VehicleTuningParams::MaxPitchRollAngleDeg)
            .Range(15.0, 179.0)
            .Field("LinearDamping", &VehicleTuningParams::LinearDamping)
            .AtLeast(0.0)
            .Field("AngularDamping", &VehicleTuningParams::AngularDamping)
            .AtLeast(0.0)
            .Field("AeroDragCoefficient", &VehicleTuningParams::AeroDragCoefficient)
            .Field("AeroDownforceCoefficient", &VehicleTuningParams::AeroDownforceCoefficient)
            .Field("MaxEngineTorqueNm", &VehicleTuningParams::MaxEngineTorqueNm)
            .AtLeast(10.0)
            .Field("MinEngineRpm", &VehicleTuningParams::MinEngineRpm)
            .AtLeast(100.0)
            .Field("MaxEngineRpm", &VehicleTuningParams::MaxEngineRpm)
            .Field("EngineInertia", &VehicleTuningParams::EngineInertia)
            .AtLeast(0.05)
            .Field("EngineDamping", &VehicleTuningParams::EngineDamping)
            .AtLeast(0.0)
            .Field("ShiftUpRpm", &VehicleTuningParams::ShiftUpRpm)
            .Field("ShiftDownRpm", &VehicleTuningParams::ShiftDownRpm)
            .Field("ClutchStrength", &VehicleTuningParams::ClutchStrength)
            .AtLeast(1.0)
            .Field("GearSwitchTimeSec", &VehicleTuningParams::GearSwitchTimeSec)
            .AtLeast(0.0)
            .Field("ClutchReleaseTimeSec", &VehicleTuningParams::ClutchReleaseTimeSec)
            .AtLeast(0.0)
            .Field("GearSwitchLatencySec", &VehicleTuningParams::GearSwitchLatencySec)
            .AtLeast(0.0)
            .Field("ReverseTransitionSpeedMps", &VehicleTuningParams::ReverseTransitionSpeedMps)
            .AtLeast(0.2)
            .Field("DifferentialRatio", &VehicleTuningParams::DifferentialRatio)
            .AtLeast(0.05)
            .Field("LimitedSlipRatio", &VehicleTuningParams::LimitedSlipRatio)
            .AtLeast(1.05)
            .Field("AllWheelFrontTorqueSplit", &VehicleTuningParams::AllWheelFrontTorqueSplit)
            .Range(0.1, 0.9)
            .Field("ReverseGearRatio", &VehicleTuningParams::ReverseGearRatio)
            .AtMost(-0.2)
            .Field("MaxSteerAngleDeg", &VehicleTuningParams::MaxSteerAngleDeg)
            .Range(1.0, 75.0)
            .Field("HighSpeedSteerAngleDeg", &VehicleTuningParams::HighSpeedSteerAngleDeg)
            .Field("HighSpeedSteerThresholdKmh", &VehicleTuningParams::HighSpeedSteerThresholdKmh)
            .Field("SteerRateDegPerSec", &VehicleTuningParams::SteerRateDegPerSec)
            .Field("SteerReturnRateDegPerSec", &VehicleTuningParams::SteerReturnRateDegPerSec)
            .Field("WheelBaseHalfZ", &VehicleTuningParams::WheelBaseHalfZ)
            .Field("TrackHalfWidthX", &VehicleTuningParams::TrackHalfWidthX)
            .Field("WheelMountHeightY", &VehicleTuningParams::WheelMountHeightY)
            .Field("WheelRadiusM", &VehicleTuningParams::WheelRadiusM)
            .AtLeast(0.08)
            .Field("WheelWidthM", &VehicleTuningParams::WheelWidthM)
            .AtLeast(0.04)
            .Field("WheelMassKg", &VehicleTuningParams::WheelMassKg)
            .Field("SuspensionMinLengthM", &VehicleTuningParams::SuspensionMinLengthM)
            .AtLeast(0.02)
            .Field("SuspensionMaxLengthM", &VehicleTuningParams::SuspensionMaxLengthM)
            .Field("SuspensionPreloadM", &VehicleTuningParams::SuspensionPreloadM)
            .AtLeast(0.0)
            .Field("FrontSpringFrequencyHz", &VehicleTuningParams::FrontSpringFrequencyHz)
            .AtLeast(0.05)
            .Field("FrontSpringDamping", &VehicleTuningParams::FrontSpringDamping)
            .AtLeast(0.0)
            .Field("RearSpringFrequencyHz", &VehicleTuningParams::RearSpringFrequencyHz)
            .AtLeast(0.05)
            .Field("RearSpringDamping", &VehicleTuningParams::RearSpringDamping)
            .AtLeast(0.0)
            .Field("FrontAntiRollStiffness", &VehicleTuningParams::FrontAntiRollStiffness)
            .Field("RearAntiRollStiffness", &VehicleTuningParams::RearAntiRollStiffness)
            .Field("FrontBrakeTorqueNm", &VehicleTuningParams::FrontBrakeTorqueNm)
            .AtLeast(0.0)
            .Field("RearBrakeTorqueNm", &VehicleTuningParams::RearBrakeTorqueNm)
            .AtLeast(0.0)
            .Field("HandbrakeTorqueNm", &VehicleTuningParams::HandbrakeTorqueNm)
            .AtLeast(0.0)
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
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<VehicleComponent>("Vehicle", "4-wheel Jolt vehicle physics constraint and driver inputs.")
            .MarkRootOnly()
            .Field("Enabled", &VehicleComponent::Enabled)
            .Field("TuningProfile", &VehicleComponent::TuningProfile)
            .Field("ThrottleInput", &VehicleComponent::ThrottleInput)
            .Field("BrakeInput", &VehicleComponent::BrakeInput)
            .Field("SteerInput", &VehicleComponent::SteerInput)
            .Field("HandbrakeInput", &VehicleComponent::HandbrakeInput)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& VehicleRuntimeComponent::DescribeType() {
    constexpr core::FieldFlags TelemetryFlags = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<VehicleRuntimeComponent>(
            "VehicleRuntime",
            "Vehicle simulation state (runtime only, added by physics): speed, engine, gear, steering, wheels"
        )
            .MarkRuntimeOnly()
            .Field("ForwardSpeedMps", &VehicleRuntimeComponent::ForwardSpeedMps, TelemetryFlags)
            .Field("SpeedKmh", &VehicleRuntimeComponent::SpeedKmh, TelemetryFlags)
            .Field("EngineRpm", &VehicleRuntimeComponent::EngineRpm, TelemetryFlags)
            .Field("CurrentGear", &VehicleRuntimeComponent::CurrentGear, TelemetryFlags)
            .Field("CurrentSteerAngleDeg", &VehicleRuntimeComponent::CurrentSteerAngleDeg, TelemetryFlags)
            .Field("GroundedWheelCount", &VehicleRuntimeComponent::GroundedWheelCount, TelemetryFlags)
            .Field("IsDrifting", &VehicleRuntimeComponent::IsDrifting, TelemetryFlags)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& VehicleWheelVisualComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<VehicleWheelVisualComponent>(
            "VehicleWheelVisual",
            "Synchronizes a visual wheel mesh entity with a simulated Jolt wheel."
        )
            .MarkRootOnly()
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
        MassProps.ScaleToMass(Tuning.ChassisMassKg);
        ChassisBody.GetMotionProperties()->SetMassProperties(JPH::EAllowedDOFs::All, MassProps);
        ChassisBody.GetMotionProperties()->SetLinearDamping(Tuning.LinearDamping);
        ChassisBody.GetMotionProperties()->SetAngularDamping(Tuning.AngularDamping);

        JPH::VehicleConstraintSettings VehicleSettings;
        VehicleSettings.mUp = JPH::Vec3(0.0f, 1.0f, 0.0f);
        VehicleSettings.mForward = JPH::Vec3(0.0f, 0.0f, 1.0f);
        VehicleSettings.mMaxPitchRollAngle = core::ToRadians(Tuning.MaxPitchRollAngleDeg).Value;

        const f32 MaxSteerRad = core::ToRadians(Tuning.MaxSteerAngleDeg).Value;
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
            Ws->mSuspensionMinLength = Tuning.SuspensionMinLengthM;
            Ws->mSuspensionMaxLength = Tuning.SuspensionMaxLengthM;
            Ws->mSuspensionPreloadLength = Tuning.SuspensionPreloadM;
            Ws->mSuspensionSpring.mMode = JPH::ESpringMode::FrequencyAndDamping;
            Ws->mSuspensionSpring.mFrequency = IsFront ? Tuning.FrontSpringFrequencyHz : Tuning.RearSpringFrequencyHz;
            Ws->mSuspensionSpring.mDamping = IsFront ? Tuning.FrontSpringDamping : Tuning.RearSpringDamping;
            Ws->mRadius = Tuning.WheelRadiusM;
            Ws->mWidth = Tuning.WheelWidthM;
            Ws->mInertia = WheelInertia;
            Ws->mAngularDamping = 0.20f;
            Ws->mMaxSteerAngle = IsFront ? MaxSteerRad : 0.0f;
            Ws->mMaxBrakeTorque = IsFront ? Tuning.FrontBrakeTorqueNm : Tuning.RearBrakeTorqueNm;
            Ws->mMaxHandBrakeTorque = IsFront ? 0.0f : Tuning.HandbrakeTorqueNm;

            PopulateTireFrictionCurves(
                *Ws,
                IsFront ? Tuning.FrontLongitudinalGrip : Tuning.RearLongitudinalGrip,
                IsFront ? Tuning.FrontLateralGrip : Tuning.RearLateralGrip
            );

            VehicleSettings.mWheels[Index] = Ws;
        }

        auto* ControllerSettings = new JPH::WheeledVehicleControllerSettings();
        ControllerSettings->mEngine.mMaxTorque = Tuning.MaxEngineTorqueNm;
        ControllerSettings->mEngine.mMinRPM = Tuning.MinEngineRpm;
        ControllerSettings->mEngine.mMaxRPM = Tuning.MaxEngineRpm;
        ControllerSettings->mEngine.mInertia = Tuning.EngineInertia;
        ControllerSettings->mEngine.mAngularDamping = Tuning.EngineDamping;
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
        ControllerSettings->mTransmission.mReverseGearRatios = {Tuning.ReverseGearRatio};
        ControllerSettings->mTransmission.mSwitchTime = Tuning.GearSwitchTimeSec;
        ControllerSettings->mTransmission.mClutchReleaseTime = Tuning.ClutchReleaseTimeSec;
        ControllerSettings->mTransmission.mSwitchLatency = Tuning.GearSwitchLatencySec;
        ControllerSettings->mTransmission.mShiftDownRPM = Tuning.ShiftDownRpm;
        ControllerSettings->mTransmission.mShiftUpRPM = Tuning.ShiftUpRpm;
        ControllerSettings->mTransmission.mClutchStrength = Tuning.ClutchStrength;
        ControllerSettings->mDifferentialLimitedSlipRatio = Tuning.LimitedSlipRatio;

        if (Tuning.DriveType == VehicleDriveType::FrontWheelDrive) {
            JPH::VehicleDifferentialSettings Diff{};
            Diff.mLeftWheel = 0;
            Diff.mRightWheel = 1;
            Diff.mDifferentialRatio = Tuning.DifferentialRatio;
            Diff.mLimitedSlipRatio = Tuning.LimitedSlipRatio;
            Diff.mEngineTorqueRatio = 1.0f;
            ControllerSettings->mDifferentials.push_back(Diff);
        } else if (Tuning.DriveType == VehicleDriveType::AllWheelDrive) {
            const f32 FrontSplit = Tuning.AllWheelFrontTorqueSplit;
            JPH::VehicleDifferentialSettings FrontDiff{};
            FrontDiff.mLeftWheel = 0;
            FrontDiff.mRightWheel = 1;
            FrontDiff.mDifferentialRatio = Tuning.DifferentialRatio;
            FrontDiff.mLimitedSlipRatio = Tuning.LimitedSlipRatio;
            FrontDiff.mEngineTorqueRatio = FrontSplit;

            JPH::VehicleDifferentialSettings RearDiff{};
            RearDiff.mLeftWheel = 2;
            RearDiff.mRightWheel = 3;
            RearDiff.mDifferentialRatio = Tuning.DifferentialRatio;
            RearDiff.mLimitedSlipRatio = Tuning.LimitedSlipRatio;
            RearDiff.mEngineTorqueRatio = 1.0f - FrontSplit;

            ControllerSettings->mDifferentials.push_back(FrontDiff);
            ControllerSettings->mDifferentials.push_back(RearDiff);
        } else {
            JPH::VehicleDifferentialSettings RearDiff{};
            RearDiff.mLeftWheel = 2;
            RearDiff.mRightWheel = 3;
            RearDiff.mDifferentialRatio = Tuning.DifferentialRatio;
            RearDiff.mLimitedSlipRatio = Tuning.LimitedSlipRatio;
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

    std::as_const(TargetWorld)
        .EachDeterministic<world::TransformComponent, VehicleComponent, VehicleRuntimeComponent>(
            [&](world::EntityId Entity,
                const world::TransformComponent& Transform,
                const VehicleComponent& Vehicle,
                const VehicleRuntimeComponent& VehicleRun) {
                if (!Vehicle.Enabled) {
                    return;
                }
                const u64 Key = Entity.Pack64();
                const VehicleTuningParams& Tuning = State.VehicleTuning.GetProfile(Vehicle.TuningProfile);

                auto ExistingVehicleIt = Sim.VehiclesByEntity.find(Key);
                if (ExistingVehicleIt == Sim.VehiclesByEntity.end()) {
                    // VehicleChassis takes authoritative ownership over CharacterInner /
                    // StandaloneCollider.
                    DestroyTrackedCharacter(Sim, Entity);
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
                    BodySettings.mLinearDamping = Tuning.LinearDamping;
                    BodySettings.mAngularDamping = Tuning.AngularDamping;
                    BodySettings.mMotionQuality = JPH::EMotionQuality::LinearCast;
                    BodySettings.mAllowSleeping = true;
                    BodySettings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
                    BodySettings.mMassPropertiesOverride.mMass = Tuning.ChassisMassKg;

                    if (const auto* RigidBody = TargetWorld.TryGet<RigidBodyComponent>(Entity)) {
                        BodySettings.mLinearVelocity = ToJoltVec3(RigidBody->LinearVelocity);
                        BodySettings.mAngularVelocity = ToJoltVec3(RigidBody->AngularVelocityRad);
                    }

                    const JPH::BodyID ChassisId =
                        BodyInterface.CreateAndAddBody(BodySettings, JPH::EActivation::Activate);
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

                    // A rebuilt record resumes the drivetrain and wheels from the carried component state (a fresh
                    // scene starts with the defaults: idle RPM, neutral, wheels at rest).
                    std::array<f32, 4> CarriedAngles{0.0f, 0.0f, 0.0f, 0.0f};
                    std::array<f32, 4> CarriedAngularVelocity{0.0f, 0.0f, 0.0f, 0.0f};
                    for (usize Index = 0; Index < 4u; ++Index) {
                        CarriedAngles[Index] = VehicleRun.Wheels[Index].SpinAngleRad;
                        CarriedAngularVelocity[Index] = VehicleRun.Wheels[Index].AngularVelocityRad;
                    }
                    const f32 CarriedRpm = std::clamp(VehicleRun.EngineRpm, Tuning.MinEngineRpm, Tuning.MaxEngineRpm);
                    if (!ConfigureVehicleConstraintOnBody(
                            State,
                            Sim,
                            *NewRecord,
                            Tuning,
                            Transform.Scale,
                            CarriedRpm,
                            VehicleRun.CurrentGear,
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
    for (const VehicleParkingBrakeRequest& Parking : TargetWorld.TakeRequests<VehicleParkingBrakeRequest>()) {
        const world::EntityId Vehicle = TargetWorld.Resolve(Parking.Target);
        if (auto* VehicleRun =
                TargetWorld.RuntimeOf<VehicleRuntimeComponent, VehicleComponent>(PhysicsWrite, Vehicle)) {
            VehicleRun->ParkingBrakeEngaged = Parking.Engaged;
        }
    }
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
        const auto* Vehicle = TargetWorld.TryGet<VehicleComponent>(Record.Entity);
        auto* VehicleRun =
            TargetWorld.RuntimeOf<VehicleRuntimeComponent, VehicleComponent>(PhysicsWrite, Record.Entity);
        if (Vehicle == nullptr || VehicleRun == nullptr || !Vehicle->Enabled || Record.Controller == nullptr) {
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
        const f32 HighSpeedScale =
            std::clamp(Tuning.HighSpeedSteerAngleDeg.Value / Tuning.MaxSteerAngleDeg.Value, 0.10f, 1.0f);
        const f32 EffectiveSteerScale = glm::mix(1.0f, HighSpeedScale, SpeedRatio);
        VehicleRun->EffectiveSteerScale = EffectiveSteerScale;
        const f32 DesiredSteer = std::clamp(Vehicle->SteerInput, -1.0f, 1.0f) * EffectiveSteerScale;
        const bool IsReturningOrCounterSteering =
            (std::abs(DesiredSteer) < 0.02f) || (DesiredSteer * VehicleRun->CurrentSteerInput < 0.0f);
        const f32 EffectiveRateDegPerSec = IsReturningOrCounterSteering
            ? std::max(Tuning.SteerRateDegPerSec, Tuning.SteerReturnRateDegPerSec)
            : Tuning.SteerRateDegPerSec;
        const f32 MaxSteerStep = (EffectiveRateDegPerSec / Tuning.MaxSteerAngleDeg.Value) * DeltaSec;
        // CurrentSteerInput is the carried smoothing state (runtime only), not just telemetry.
        const f32 SteerDelta = std::clamp(DesiredSteer - VehicleRun->CurrentSteerInput, -MaxSteerStep, MaxSteerStep);
        VehicleRun->CurrentSteerInput = std::clamp(VehicleRun->CurrentSteerInput + SteerDelta, -1.0f, 1.0f);

        const f32 RawThrottle = std::clamp(Vehicle->ThrottleInput, 0.0f, 1.0f);
        const f32 RawBrake = std::clamp(Vehicle->BrakeInput, 0.0f, 1.0f);
        const f32 ReverseThresholdMps = Tuning.ReverseTransitionSpeedMps;

        f32 ForwardCommand = 0.0f;
        f32 BrakeCommand = 0.0f;
        f32 HandbrakeCommand = Vehicle->HandbrakeInput ? 1.0f : 0.0f;

        if (RawThrottle > 0.01f && RawBrake <= 0.01f) {
            VehicleRun->ParkingBrakeEngaged = false;
            if (ForwardMps < -ReverseThresholdMps) {
                BrakeCommand = RawThrottle;
            } else {
                ForwardCommand = RawThrottle;
            }
        } else if (RawBrake > 0.01f && RawThrottle <= 0.01f) {
            VehicleRun->ParkingBrakeEngaged = false;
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
        } else if (VehicleRun->ParkingBrakeEngaged) {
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
        Record.Controller
            ->SetDriverInput(ForwardCommand, VehicleRun->CurrentSteerInput, BrakeCommand, HandbrakeCommand);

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

        if (auto* VehicleRun = TargetWorld.RuntimeOf<VehicleRuntimeComponent, VehicleComponent>(PhysicsWrite, Entity)) {
            const core::Vec3 WorldForward = NewRotation * core::Vec3{0.0f, 0.0f, 1.0f};
            VehicleRun->ForwardSpeedMps = glm::dot(LinearVelocity, WorldForward);
            VehicleRun->SpeedKmh = glm::length(LinearVelocity) * 3.6f;

            if (Record.Controller != nullptr) {
                VehicleRun->EngineRpm = Record.Controller->GetEngine().GetCurrentRPM();
                VehicleRun->CurrentGear = Record.Controller->GetTransmission().GetCurrentGear();
            }

            u32 GroundedCount = 0;
            f32 MaxRearSlipDeg = 0.0f;
            SurfaceType DomSurf = SurfaceType::Asphalt;

            if (Record.Constraint != nullptr) {
                for (u32 Index = 0; Index < 4u; ++Index) {
                    const auto* WheelPtr = static_cast<const JPH::WheelWV*>(Record.Constraint->GetWheel(Index));
                    VehicleWheelTelemetry& Telemetry = VehicleRun->Wheels[Index];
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
                        VehicleRun->CurrentSteerAngleDeg = core::ToDegrees(core::Radians{Telemetry.SteerAngleRad});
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

            VehicleRun->GroundedWheelCount = GroundedCount;
            VehicleRun->DominantSurface = DomSurf;
            VehicleRun->IsDrifting = (GroundedCount >= 2u) &&
                (VehicleRun->SpeedKmh >= Record.ActiveTuning.DriftMinSpeedKmh) &&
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
            const auto* VehicleRun = std::as_const(TargetWorld).TryGet<VehicleRuntimeComponent>(Record.Entity);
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

                const core::Vec4 WheelColor = (VehicleRun != nullptr && VehicleRun->IsDrifting && Index >= 2u)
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

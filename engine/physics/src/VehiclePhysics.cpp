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
    nlohmann::json Obj = VehicleTuningParams::DescribeType().SerializeToJson(&Params);
    nlohmann::json Gears = nlohmann::json::array();
    for (const f32 Ratio : Params.ForwardGearRatios) {
        Gears.push_back(Ratio);
    }
    Obj["ForwardGearRatios"] = std::move(Gears);
    return Obj;
}

[[nodiscard]] bool PatchTuningProfile(VehicleTuningParams& InOutParams,
                                      const nlohmann::json& PatchJson, std::string& OutError) {
    if (!PatchJson.is_object()) {
        OutError = "vehicle profile patch must be a JSON object";
        return false;
    }

    VehicleTuningParams Staged = InOutParams;
    nlohmann::json Filtered = PatchJson;
    if (Filtered.contains("ForwardGearRatios")) {
        const nlohmann::json& GearsJson = Filtered.at("ForwardGearRatios");
        if (!GearsJson.is_array() || GearsJson.empty() || GearsJson.size() > 12u) {
            OutError = "ForwardGearRatios must be an array of 1..12 positive numbers";
            return false;
        }
        std::vector<f32> ParsedGears;
        ParsedGears.reserve(GearsJson.size());
        for (const nlohmann::json& Item : GearsJson) {
            if (!Item.is_number()) {
                OutError = "ForwardGearRatios elements must be numeric";
                return false;
            }
            const f32 Val = Item.get<f32>();
            if (!std::isfinite(Val) || Val <= 0.05f) {
                OutError = "ForwardGearRatios elements must be finite and > 0.05";
                return false;
            }
            ParsedGears.push_back(Val);
        }
        Staged.ForwardGearRatios = std::move(ParsedGears);
        Filtered.erase("ForwardGearRatios");
    }

    if (!Filtered.empty()) {
        if (!VehicleTuningParams::DescribeType().PatchFromJson(&Staged, Filtered, OutError)) {
            return false;
        }
    }

    if (Staged.ChassisMassKg < 50.0f || Staged.WheelRadiusM < 0.08f || Staged.WheelWidthM < 0.04f ||
        Staged.MinEngineRpm < 100.0f || Staged.MaxEngineRpm <= Staged.MinEngineRpm ||
        Staged.ShiftUpRpm <= Staged.ShiftDownRpm || Staged.DifferentialRatio <= 0.05f ||
        Staged.SuspensionMaxLengthM <= Staged.SuspensionMinLengthM ||
        Staged.FrontSpringFrequencyHz <= 0.05f || Staged.RearSpringFrequencyHz <= 0.05f ||
        Staged.FrontSpringDamping < 0.0f || Staged.RearSpringDamping < 0.0f ||
        Staged.TopSpeedKmh < 5.0f || Staged.ReverseTopSpeedKmh < 2.0f) {
        OutError = "vehicle tuning constraints violated (mass/wheel/RPM/suspension/speed bounds)";
        return false;
    }

    InOutParams = std::move(Staged);
    return true;
}

[[nodiscard]] JPH::RefConst<JPH::Shape> BuildVehicleChassisShape(JoltSimulationState& Sim,
                                                                 const VehicleTuningParams& Tuning,
                                                                 const core::Vec3& RawScale) {
    const core::Vec3 AbsScale{
        std::max(0.01f, std::abs(RawScale.x)),
        std::max(0.01f, std::abs(RawScale.y)),
        std::max(0.01f, std::abs(RawScale.z)),
    };
    const SurfacePhysicsMaterial* MetalMat =
        Sim.JoltMaterials[static_cast<usize>(SurfaceType::Metal)].GetPtr();

    const core::Vec3 HalfExt = glm::max(Tuning.ChassisHalfExtents * AbsScale, core::Vec3{0.10f});
    const f32 MinHalf = std::min({HalfExt.x, HalfExt.y, HalfExt.z});
    const f32 ConvexRadius = std::min(0.05f, MinHalf * 0.35f);

    JPH::BoxShapeSettings BoxSettings(ToJoltVec3(HalfExt), ConvexRadius, MetalMat);
    auto BoxRes = BoxSettings.Create();
    JPH::RefConst<JPH::Shape> Shape = BoxRes.Get();

    if (glm::dot(Tuning.ChassisShapeLocalOffset, Tuning.ChassisShapeLocalOffset) > 1e-8f) {
        JPH::RotatedTranslatedShapeSettings LocalOffsetSettings(
            ToJoltVec3(Tuning.ChassisShapeLocalOffset * AbsScale), JPH::Quat::sIdentity(), Shape);
        auto OffsetRes = LocalOffsetSettings.Create();
        if (OffsetRes.IsValid()) {
            Shape = OffsetRes.Get();
        }
    }

    if (glm::dot(Tuning.CenterOfMassOffset, Tuning.CenterOfMassOffset) > 1e-8f) {
        JPH::OffsetCenterOfMassShapeSettings ComSettings(
            ToJoltVec3(Tuning.CenterOfMassOffset * AbsScale), Shape);
        auto ComRes = ComSettings.Create();
        if (ComRes.IsValid()) {
            Shape = ComRes.Get();
        }
    }

    return Shape;
}

void PopulateTireFrictionCurves(JPH::WheelSettingsWV& WheelSettings, f32 LongGrip, f32 LatGrip) {
    WheelSettings.mLongitudinalFriction.Clear();
    WheelSettings.mLongitudinalFriction.Reserve(4);
    WheelSettings.mLongitudinalFriction.AddPoint(0.0f, 0.0f);
    WheelSettings.mLongitudinalFriction.AddPoint(0.06f, 1.15f * LongGrip);
    WheelSettings.mLongitudinalFriction.AddPoint(0.20f, 1.00f * LongGrip);
    WheelSettings.mLongitudinalFriction.AddPoint(1.00f, 0.82f * LongGrip);

    WheelSettings.mLateralFriction.Clear();
    WheelSettings.mLateralFriction.Reserve(4);
    WheelSettings.mLateralFriction.AddPoint(0.0f, 0.0f);
    WheelSettings.mLateralFriction.AddPoint(3.0f, 1.15f * LatGrip);
    WheelSettings.mLateralFriction.AddPoint(14.0f, 1.02f * LatGrip);
    WheelSettings.mLateralFriction.AddPoint(45.0f, 0.88f * LatGrip);
}

}  // namespace

const core::TypeDescriptor& VehicleTuningParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<VehicleTuningParams>(
            "VehicleTuningParams",
            "Declarative 4-wheel Jolt vehicle physics & drift tuning profile.")
            .EnumField("DriveType", "DriveType", &VehicleTuningParams::DriveType,
                       GetVehicleDriveTypeEnumEntries())
            .Field("ChassisMassKg", "ChassisMassKg", &VehicleTuningParams::ChassisMassKg)
            .Field("ChassisHalfExtents", "ChassisHalfExtents",
                   &VehicleTuningParams::ChassisHalfExtents)
            .Field("ChassisShapeLocalOffset", "ChassisShapeLocalOffset",
                   &VehicleTuningParams::ChassisShapeLocalOffset)
            .Field("CenterOfMassOffset", "CenterOfMassOffset",
                   &VehicleTuningParams::CenterOfMassOffset)
            .Field("MaxPitchRollAngleDeg", "MaxPitchRollAngleDeg",
                   &VehicleTuningParams::MaxPitchRollAngleDeg)
            .Field("LinearDamping", "LinearDamping", &VehicleTuningParams::LinearDamping)
            .Field("AngularDamping", "AngularDamping", &VehicleTuningParams::AngularDamping)
            .Field("AeroDragCoeff", "AeroDragCoeff", &VehicleTuningParams::AeroDragCoeff)
            .Field("AeroDownforceCoeff", "AeroDownforceCoeff",
                   &VehicleTuningParams::AeroDownforceCoeff)
            .Field("MaxEngineTorqueNm", "MaxEngineTorqueNm",
                   &VehicleTuningParams::MaxEngineTorqueNm)
            .Field("MinEngineRpm", "MinEngineRpm", &VehicleTuningParams::MinEngineRpm)
            .Field("MaxEngineRpm", "MaxEngineRpm", &VehicleTuningParams::MaxEngineRpm)
            .Field("EngineInertia", "EngineInertia", &VehicleTuningParams::EngineInertia)
            .Field("EngineDamping", "EngineDamping", &VehicleTuningParams::EngineDamping)
            .Field("ShiftUpRpm", "ShiftUpRpm", &VehicleTuningParams::ShiftUpRpm)
            .Field("ShiftDownRpm", "ShiftDownRpm", &VehicleTuningParams::ShiftDownRpm)
            .Field("ClutchStrength", "ClutchStrength", &VehicleTuningParams::ClutchStrength)
            .Field("GearSwitchTimeSec", "GearSwitchTimeSec",
                   &VehicleTuningParams::GearSwitchTimeSec)
            .Field("ClutchReleaseTimeSec", "ClutchReleaseTimeSec",
                   &VehicleTuningParams::ClutchReleaseTimeSec)
            .Field("GearSwitchLatencySec", "GearSwitchLatencySec",
                   &VehicleTuningParams::GearSwitchLatencySec)
            .Field("ReverseTransitionSpeedMps", "ReverseTransitionSpeedMps",
                   &VehicleTuningParams::ReverseTransitionSpeedMps)
            .Field("DifferentialRatio", "DifferentialRatio",
                   &VehicleTuningParams::DifferentialRatio)
            .Field("LimitedSlipRatio", "LimitedSlipRatio", &VehicleTuningParams::LimitedSlipRatio)
            .Field("AllWheelFrontTorqueSplit", "AllWheelFrontTorqueSplit",
                   &VehicleTuningParams::AllWheelFrontTorqueSplit)
            .Field("ReverseGearRatio", "ReverseGearRatio", &VehicleTuningParams::ReverseGearRatio)
            .Field("MaxSteerAngleDeg", "MaxSteerAngleDeg", &VehicleTuningParams::MaxSteerAngleDeg)
            .Field("HighSpeedSteerAngleDeg", "HighSpeedSteerAngleDeg",
                   &VehicleTuningParams::HighSpeedSteerAngleDeg)
            .Field("HighSpeedSteerThresholdKmh", "HighSpeedSteerThresholdKmh",
                   &VehicleTuningParams::HighSpeedSteerThresholdKmh)
            .Field("SteerRateDegPerSec", "SteerRateDegPerSec",
                   &VehicleTuningParams::SteerRateDegPerSec)
            .Field("SteerReturnRateDegPerSec", "SteerReturnRateDegPerSec",
                   &VehicleTuningParams::SteerReturnRateDegPerSec)
            .Field("WheelBaseHalfZ", "WheelBaseHalfZ", &VehicleTuningParams::WheelBaseHalfZ)
            .Field("TrackHalfWidthX", "TrackHalfWidthX", &VehicleTuningParams::TrackHalfWidthX)
            .Field("WheelMountHeightY", "WheelMountHeightY",
                   &VehicleTuningParams::WheelMountHeightY)
            .Field("WheelRadiusM", "WheelRadiusM", &VehicleTuningParams::WheelRadiusM)
            .Field("WheelWidthM", "WheelWidthM", &VehicleTuningParams::WheelWidthM)
            .Field("WheelMassKg", "WheelMassKg", &VehicleTuningParams::WheelMassKg)
            .Field("SuspensionMinLengthM", "SuspensionMinLengthM",
                   &VehicleTuningParams::SuspensionMinLengthM)
            .Field("SuspensionMaxLengthM", "SuspensionMaxLengthM",
                   &VehicleTuningParams::SuspensionMaxLengthM)
            .Field("SuspensionPreloadM", "SuspensionPreloadM",
                   &VehicleTuningParams::SuspensionPreloadM)
            .Field("FrontSpringFrequencyHz", "FrontSpringFrequencyHz",
                   &VehicleTuningParams::FrontSpringFrequencyHz)
            .Field("FrontSpringDamping", "FrontSpringDamping",
                   &VehicleTuningParams::FrontSpringDamping)
            .Field("RearSpringFrequencyHz", "RearSpringFrequencyHz",
                   &VehicleTuningParams::RearSpringFrequencyHz)
            .Field("RearSpringDamping", "RearSpringDamping",
                   &VehicleTuningParams::RearSpringDamping)
            .Field("FrontAntiRollStiffness", "FrontAntiRollStiffness",
                   &VehicleTuningParams::FrontAntiRollStiffness)
            .Field("RearAntiRollStiffness", "RearAntiRollStiffness",
                   &VehicleTuningParams::RearAntiRollStiffness)
            .Field("FrontBrakeTorqueNm", "FrontBrakeTorqueNm",
                   &VehicleTuningParams::FrontBrakeTorqueNm)
            .Field("RearBrakeTorqueNm", "RearBrakeTorqueNm",
                   &VehicleTuningParams::RearBrakeTorqueNm)
            .Field("HandbrakeTorqueNm", "HandbrakeTorqueNm",
                   &VehicleTuningParams::HandbrakeTorqueNm)
            .Field("ParkedBrakeTorqueNm", "ParkedBrakeTorqueNm",
                   &VehicleTuningParams::ParkedBrakeTorqueNm)
            .Field("FrontLongitudinalGrip", "FrontLongitudinalGrip",
                   &VehicleTuningParams::FrontLongitudinalGrip)
            .Field("RearLongitudinalGrip", "RearLongitudinalGrip",
                   &VehicleTuningParams::RearLongitudinalGrip)
            .Field("FrontLateralGrip", "FrontLateralGrip", &VehicleTuningParams::FrontLateralGrip)
            .Field("RearLateralGrip", "RearLateralGrip", &VehicleTuningParams::RearLateralGrip)
            .Field("HandbrakeRearLateralGripMultiplier", "HandbrakeRearLateralGripMultiplier",
                   &VehicleTuningParams::HandbrakeRearLateralGripMultiplier)
            .Field("DriftSlipAngleThresholdDeg", "DriftSlipAngleThresholdDeg",
                   &VehicleTuningParams::DriftSlipAngleThresholdDeg)
            .Field("DriftMinSpeedKmh", "DriftMinSpeedKmh", &VehicleTuningParams::DriftMinSpeedKmh)
            .Field("TopSpeedKmh", "TopSpeedKmh", &VehicleTuningParams::TopSpeedKmh)
            .Field("ReverseTopSpeedKmh", "ReverseTopSpeedKmh",
                   &VehicleTuningParams::ReverseTopSpeedKmh)
            .Field("ArcadeDriveAccelMps2", "ArcadeDriveAccelMps2",
                   &VehicleTuningParams::ArcadeDriveAccelMps2)
            .Field("ArcadeBrakeDecelMps2", "ArcadeBrakeDecelMps2",
                   &VehicleTuningParams::ArcadeBrakeDecelMps2)
            .Field("CoastDecelMps2", "CoastDecelMps2", &VehicleTuningParams::CoastDecelMps2)
            .Field("ArcadeTurnAssist", "ArcadeTurnAssist", &VehicleTuningParams::ArcadeTurnAssist)
            .Field("ArcadeLateralGripDamping", "ArcadeLateralGripDamping",
                   &VehicleTuningParams::ArcadeLateralGripDamping)
            .Field("YawStabilityDamping", "YawStabilityDamping",
                   &VehicleTuningParams::YawStabilityDamping)
            .Field("DriverSeatLocalOffset", "DriverSeatLocalOffset",
                   &VehicleTuningParams::DriverSeatLocalOffset)
            .Field("LeftExitLocalOffset", "LeftExitLocalOffset",
                   &VehicleTuningParams::LeftExitLocalOffset)
            .Field("RightExitLocalOffset", "RightExitLocalOffset",
                   &VehicleTuningParams::RightExitLocalOffset)
            .Field("TopExitLocalOffset", "TopExitLocalOffset",
                   &VehicleTuningParams::TopExitLocalOffset)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& VehicleComponent::DescribeType() {
    constexpr core::FieldFlags TelemetryFlags = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<VehicleComponent>(
            "Vehicle", "4-wheel Jolt vehicle controller & live handling telemetry.")
            .Field("enabled", "Enabled", &VehicleComponent::Enabled)
            .Field("tuning_profile", "TuningProfile", &VehicleComponent::TuningProfile)
            .Field("throttle_input", "ThrottleInput", &VehicleComponent::ThrottleInput)
            .Field("brake_input", "BrakeInput", &VehicleComponent::BrakeInput)
            .Field("steer_input", "SteerInput", &VehicleComponent::SteerInput)
            .Field("handbrake_input", "HandbrakeInput", &VehicleComponent::HandbrakeInput)
            .Field("parking_brake_engaged", "ParkingBrakeEngaged",
                   &VehicleComponent::ParkingBrakeEngaged)
            .Field("horn_active", "HornActive", &VehicleComponent::HornActive)
            .Field("forward_speed_mps", "ForwardSpeedMps", &VehicleComponent::ForwardSpeedMps,
                   TelemetryFlags)
            .Field("speed_kmh", "SpeedKmh", &VehicleComponent::SpeedKmh, TelemetryFlags)
            .Field("engine_rpm", "EngineRpm", &VehicleComponent::EngineRpm, TelemetryFlags)
            .Field("current_gear", "CurrentGear", &VehicleComponent::CurrentGear, TelemetryFlags)
            .Field("current_steer_angle_deg", "CurrentSteerAngleDeg",
                   &VehicleComponent::CurrentSteerAngleDeg, TelemetryFlags)
            .Field("grounded_wheel_count", "GroundedWheelCount",
                   &VehicleComponent::GroundedWheelCount, TelemetryFlags)
            .Field("is_drifting", "IsDrifting", &VehicleComponent::IsDrifting, TelemetryFlags)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& VehicleWheelVisualComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<VehicleWheelVisualComponent>(
            "VehicleWheelVisual",
            "Synchronizes a visual wheel mesh entity with a simulated Jolt wheel.")
            .Field("vehicle_entity_name", "VehicleEntityName",
                   &VehicleWheelVisualComponent::VehicleEntityName)
            .Field("wheel_index", "WheelIndex", &VehicleWheelVisualComponent::WheelIndex)
            .Field("model_right_axis", "ModelRightAxis",
                   &VehicleWheelVisualComponent::ModelRightAxis)
            .Field("model_up_axis", "ModelUpAxis", &VehicleWheelVisualComponent::ModelUpAxis)
            .Build();
    return Descriptor;
}

VehicleTuningStore::VehicleTuningStore() {
    ResetDefaults();
}

void VehicleTuningStore::ResetDefaults() {
    DefaultProfileName = "sports_coupe";
    Profiles.clear();

    VehicleTuningParams Coupe{};
    Profiles.emplace("sports_coupe", Coupe);

    VehicleTuningParams Suv{};
    Suv.DriveType = VehicleDriveType::AllWheelDrive;
    Suv.ChassisMassKg = 2050.0f;
    Suv.ChassisHalfExtents = core::Vec3{1.02f, 0.52f, 2.30f};
    Suv.ChassisShapeLocalOffset = core::Vec3{0.0f, 0.62f, 0.0f};
    Suv.CenterOfMassOffset = core::Vec3{0.0f, -0.34f, 0.02f};
    Suv.MaxEngineTorqueNm = 880.0f;
    Suv.MaxEngineRpm = 6200.0f;
    Suv.ShiftUpRpm = 4900.0f;
    Suv.ShiftDownRpm = 2000.0f;
    Suv.AllWheelFrontTorqueSplit = 0.45f;
    Suv.TrackHalfWidthX = 0.96f;
    Suv.WheelRadiusM = 0.42f;
    Suv.WheelWidthM = 0.30f;
    Suv.WheelMountHeightY = 0.48f;
    Suv.SuspensionMaxLengthM = 0.48f;
    Suv.FrontSpringFrequencyHz = 1.72f;
    Suv.RearSpringFrequencyHz = 1.66f;
    Suv.TopSpeedKmh = 138.0f;
    Suv.ReverseTopSpeedKmh = 42.0f;
    Suv.ArcadeDriveAccelMps2 = 7.8f;
    Suv.ArcadeBrakeDecelMps2 = 12.5f;
    Suv.CoastDecelMps2 = 4.6f;
    Profiles.emplace("offroad_suv", Suv);

    FallbackProfile = Coupe;
    ++Revision;
}

const VehicleTuningParams& VehicleTuningStore::GetProfile(std::string_view ProfileName) const {
    if (!ProfileName.empty()) {
        const auto Found = Profiles.find(std::string(ProfileName));
        if (Found != Profiles.end()) {
            return Found->second;
        }
    }
    const auto DefaultIt = Profiles.find(DefaultProfileName);
    if (DefaultIt != Profiles.end()) {
        return DefaultIt->second;
    }
    return FallbackProfile;
}

bool VehicleTuningStore::HasProfile(std::string_view ProfileName) const {
    return Profiles.find(std::string(ProfileName)) != Profiles.end();
}

void VehicleTuningStore::SetProfile(std::string ProfileName, const VehicleTuningParams& Params) {
    Profiles[std::move(ProfileName)] = Params;
    ++Revision;
}

nlohmann::json VehicleTuningStore::ToJson() const {
    std::vector<std::string> SortedNames;
    SortedNames.reserve(Profiles.size());
    for (const auto& [Name, _] : Profiles) {
        SortedNames.push_back(Name);
    }
    std::ranges::sort(SortedNames);

    nlohmann::json ProfilesJson = nlohmann::json::object();
    for (const std::string& Name : SortedNames) {
        ProfilesJson[Name] = SerializeTuningProfile(Profiles.at(Name));
    }

    return nlohmann::json{
        {"schema_version", 1},
        {"default_profile", DefaultProfileName},
        {"profiles", std::move(ProfilesJson)},
    };
}

bool VehicleTuningStore::LoadFromJson(const nlohmann::json& RootJson, std::string& OutError) {
    if (!RootJson.is_object()) {
        OutError = "vehicle_tuning root must be a JSON object";
        return false;
    }
    VehicleTuningStore Staged = *this;
    Staged.Profiles.clear();
    if (!Staged.PatchFromJson(RootJson, OutError)) {
        return false;
    }
    if (Staged.Profiles.empty()) {
        OutError = "vehicle_tuning must contain at least one profile";
        return false;
    }
    *this = std::move(Staged);
    ++Revision;
    return true;
}

bool VehicleTuningStore::PatchFromJson(const nlohmann::json& PatchJson, std::string& OutError) {
    if (!PatchJson.is_object()) {
        OutError = "vehicle_tuning patch must be a JSON object";
        return false;
    }

    std::string NextDefault = DefaultProfileName;
    auto NextProfiles = Profiles;

    const bool HasEnvelopeKeys = PatchJson.contains("profiles") ||
                                 PatchJson.contains("default_profile") ||
                                 PatchJson.contains("schema_version");

    if (HasEnvelopeKeys) {
        for (const auto& [Key, Val] : PatchJson.items()) {
            if (Key == "schema_version") {
                if (!Val.is_number_integer() || Val.get<i32>() != 1) {
                    OutError = "unsupported vehicle_tuning schema_version";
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
                    VehicleTuningParams Base = FallbackProfile;
                    if (const auto Existing = NextProfiles.find(ProfName);
                        Existing != NextProfiles.end()) {
                        Base = Existing->second;
                    }
                    if (!PatchTuningProfile(Base, ProfPatch, OutError)) {
                        OutError = std::format("profile '{}': {}", ProfName, OutError);
                        return false;
                    }
                    NextProfiles[ProfName] = std::move(Base);
                }
            } else {
                OutError = std::format("unknown vehicle_tuning key '{}'", Key);
                return false;
            }
        }
    } else {
        // Shorthand patch applies directly to DefaultProfileName for ergonomic live tuning.
        VehicleTuningParams Base = GetProfile(NextDefault);
        if (!PatchTuningProfile(Base, PatchJson, OutError)) {
            return false;
        }
        NextProfiles[NextDefault] = std::move(Base);
    }

    DefaultProfileName = std::move(NextDefault);
    Profiles = std::move(NextProfiles);
    if (const auto DefIt = Profiles.find(DefaultProfileName); DefIt != Profiles.end()) {
        FallbackProfile = DefIt->second;
    }
    ++Revision;
    return true;
}

bool VehicleTuningStore::LoadFromFile(const platform::VirtualFileSystem& Vfs,
                                      std::string_view LogicalOrPhysicalPath,
                                      std::string& OutError) {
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

bool VehicleTuningStore::SaveToFile(platform::VirtualFileSystem& Vfs,
                                    std::string_view LogicalOrPhysicalPath,
                                    std::string& OutError) const {
    const std::string Dump = ToJson().dump(2) + "\n";
    if (!Vfs.WriteTextAtomic(LogicalOrPhysicalPath, Dump)) {
        OutError = std::format("failed writing '{}'", LogicalOrPhysicalPath);
        return false;
    }
    return true;
}

nlohmann::json VehicleTuningStore::Inspect() const {
    return nlohmann::json{
        {"revision", Revision},
        {"default_profile", DefaultProfileName},
        {"profile_count", Profiles.size()},
        {"config", ToJson()},
    };
}

namespace {

bool ConfigureVehicleConstraintOnBody(PhysicsWorld::ImplState& State, JoltSimulationState& Sim,
                                      TrackedVehicleRecord& Record,
                                      const VehicleTuningParams& Tuning,
                                      const core::Vec3& WorldScale, f32 PreserveRpm,
                                      i32 PreserveGear,
                                      const std::array<f32, 4>& PreserveSpinAngles,
                                      const std::array<f32, 4>& PreserveAngularVelocities) {
    if (Record.Constraint != nullptr) {
        Sim.JoltSystem.RemoveStepListener(Record.Constraint.GetPtr());
        Sim.JoltSystem.RemoveConstraint(Record.Constraint.GetPtr());
        Record.Constraint = nullptr;
        Record.Controller = nullptr;
    }

    JPH::BodyInterface& BodyIface = Sim.JoltSystem.GetBodyInterface();
    const JPH::RefConst<JPH::Shape> ChassisShape =
        BuildVehicleChassisShape(Sim, Tuning, WorldScale);
    BodyIface.SetShape(Record.ChassisBodyId, ChassisShape, false, JPH::EActivation::Activate);
    BodyIface.SetFriction(Record.ChassisBodyId, State.Surfaces.Get(SurfaceType::Metal).Friction);
    BodyIface.SetRestitution(Record.ChassisBodyId,
                             State.Surfaces.Get(SurfaceType::Metal).Restitution);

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

        JPH::VehicleConstraintSettings VehSettings;
        VehSettings.mUp = JPH::Vec3(0.0f, 1.0f, 0.0f);
        VehSettings.mForward = JPH::Vec3(0.0f, 0.0f, 1.0f);
        VehSettings.mMaxPitchRollAngle =
            JPH::DegreesToRadians(std::clamp(Tuning.MaxPitchRollAngleDeg, 15.0f, 179.0f));

        const f32 MaxSteerRad =
            JPH::DegreesToRadians(std::clamp(Tuning.MaxSteerAngleDeg, 1.0f, 75.0f));
        const f32 WheelInertia =
            std::max(0.05f, 0.5f * Tuning.WheelMassKg * Tuning.WheelRadiusM * Tuning.WheelRadiusM);

        // 4 wheels: 0=FrontLeft (-X,+Z), 1=FrontRight (+X,+Z), 2=RearLeft (-X,-Z), 3=RearRight
        // (+X,-Z)
        const std::array<JPH::Vec3, 4> WheelMounts = {{
            JPH::Vec3(-Tuning.TrackHalfWidthX, Tuning.WheelMountHeightY, Tuning.WheelBaseHalfZ),
            JPH::Vec3(Tuning.TrackHalfWidthX, Tuning.WheelMountHeightY, Tuning.WheelBaseHalfZ),
            JPH::Vec3(-Tuning.TrackHalfWidthX, Tuning.WheelMountHeightY, -Tuning.WheelBaseHalfZ),
            JPH::Vec3(Tuning.TrackHalfWidthX, Tuning.WheelMountHeightY, -Tuning.WheelBaseHalfZ),
        }};

        VehSettings.mWheels.resize(4);
        for (usize Idx = 0; Idx < 4u; ++Idx) {
            const bool IsFront = (Idx < 2u);
            auto* Ws = new JPH::WheelSettingsWV();
            Ws->mPosition = WheelMounts[Idx];
            Ws->mSuspensionDirection = JPH::Vec3(0.0f, -1.0f, 0.0f);
            Ws->mSteeringAxis = JPH::Vec3(0.0f, 1.0f, 0.0f);
            Ws->mWheelUp = JPH::Vec3(0.0f, 1.0f, 0.0f);
            Ws->mWheelForward = JPH::Vec3(0.0f, 0.0f, 1.0f);
            Ws->mSuspensionMinLength = std::max(0.02f, Tuning.SuspensionMinLengthM);
            Ws->mSuspensionMaxLength =
                std::max(Ws->mSuspensionMinLength + 0.02f, Tuning.SuspensionMaxLengthM);
            Ws->mSuspensionPreloadLength = std::max(0.0f, Tuning.SuspensionPreloadM);
            Ws->mSuspensionSpring.mMode = JPH::ESpringMode::FrequencyAndDamping;
            Ws->mSuspensionSpring.mFrequency = std::max(
                0.05f, IsFront ? Tuning.FrontSpringFrequencyHz : Tuning.RearSpringFrequencyHz);
            Ws->mSuspensionSpring.mDamping =
                std::max(0.0f, IsFront ? Tuning.FrontSpringDamping : Tuning.RearSpringDamping);
            Ws->mRadius = std::max(0.08f, Tuning.WheelRadiusM);
            Ws->mWidth = std::max(0.04f, Tuning.WheelWidthM);
            Ws->mInertia = WheelInertia;
            Ws->mAngularDamping = 0.20f;
            Ws->mMaxSteerAngle = IsFront ? MaxSteerRad : 0.0f;
            Ws->mMaxBrakeTorque =
                std::max(0.0f, IsFront ? Tuning.FrontBrakeTorqueNm : Tuning.RearBrakeTorqueNm);
            Ws->mMaxHandBrakeTorque = IsFront ? 0.0f : std::max(0.0f, Tuning.HandbrakeTorqueNm);

            PopulateTireFrictionCurves(
                *Ws, IsFront ? Tuning.FrontLongitudinalGrip : Tuning.RearLongitudinalGrip,
                IsFront ? Tuning.FrontLateralGrip : Tuning.RearLateralGrip);

            VehSettings.mWheels[Idx] = Ws;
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
        ControllerSettings->mTransmission.mReverseGearRatios = {
            std::min(-0.2f, Tuning.ReverseGearRatio)};
        ControllerSettings->mTransmission.mSwitchTime = std::max(0.0f, Tuning.GearSwitchTimeSec);
        ControllerSettings->mTransmission.mClutchReleaseTime =
            std::max(0.0f, Tuning.ClutchReleaseTimeSec);
        ControllerSettings->mTransmission.mSwitchLatency =
            std::max(0.0f, Tuning.GearSwitchLatencySec);
        ControllerSettings->mTransmission.mShiftDownRPM =
            std::max(ControllerSettings->mEngine.mMinRPM, Tuning.ShiftDownRpm);
        ControllerSettings->mTransmission.mShiftUpRPM =
            std::max(ControllerSettings->mTransmission.mShiftDownRPM + 100.0f, Tuning.ShiftUpRpm);
        ControllerSettings->mTransmission.mClutchStrength = std::max(1.0f, Tuning.ClutchStrength);
        ControllerSettings->mDifferentialLimitedSlipRatio =
            std::max(1.05f, Tuning.LimitedSlipRatio);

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

        const auto MaxFwdGear =
            static_cast<i32>(ControllerSettings->mTransmission.mGearRatios.size());
        const auto MaxRevGear =
            static_cast<i32>(ControllerSettings->mTransmission.mReverseGearRatios.size());

        VehSettings.mController = ControllerSettings;

        if (Tuning.FrontAntiRollStiffness > 0.0f) {
            JPH::VehicleAntiRollBar FrontArb{};
            FrontArb.mLeftWheel = 0;
            FrontArb.mRightWheel = 1;
            FrontArb.mStiffness = Tuning.FrontAntiRollStiffness;
            VehSettings.mAntiRollBars.push_back(FrontArb);
        }
        if (Tuning.RearAntiRollStiffness > 0.0f) {
            JPH::VehicleAntiRollBar RearArb{};
            RearArb.mLeftWheel = 2;
            RearArb.mRightWheel = 3;
            RearArb.mStiffness = Tuning.RearAntiRollStiffness;
            VehSettings.mAntiRollBars.push_back(RearArb);
        }

        Record.CollisionTester = new JPH::VehicleCollisionTesterCastCylinder(
            ToObjectLayer(PhysicsLayer::VehicleChassis), 0.12f);
        Record.CollisionTester->SetObjectLayerFilter(&Record.WheelLayerFilter);

        Record.Constraint = new JPH::VehicleConstraint(ChassisBody, VehSettings);
        Record.Constraint->SetVehicleCollisionTester(Record.CollisionTester.GetPtr());
        Record.Controller =
            static_cast<JPH::WheeledVehicleController*>(Record.Constraint->GetController());

        PhysicsWorld::ImplState* StatePtr = &State;
        JoltSimulationState* SimPtr = &Sim;
        TrackedVehicleRecord* RecordPtr = &Record;
        Record.Constraint->SetCombineFriction([StatePtr, SimPtr, RecordPtr](
                                                  JPH::uint WheelIdx, float& IoLongFriction,
                                                  float& IoLatFriction, const JPH::Body& GroundBody,
                                                  const JPH::SubShapeID& SubShapeId) {
            const SurfaceType GroundSurf = SimPtr->ResolveSubShapeSurface(GroundBody, SubShapeId);
            if (WheelIdx < 4u) {
                RecordPtr->WheelSurfaces[WheelIdx] = GroundSurf;
            }
            const f32 SurfaceGrip = StatePtr->Surfaces.Get(GroundSurf).TireGripMultiplier;
            IoLongFriction *= SurfaceGrip;
            IoLatFriction *= SurfaceGrip;

            if (RecordPtr->HandbrakeActive && WheelIdx >= 2u) {
                IoLatFriction *= RecordPtr->ActiveTuning.HandbrakeRearLateralGripMultiplier;
            }
        });

        if (Record.Controller != nullptr) {
            Record.Controller->GetEngine().SetCurrentRPM(
                std::clamp(PreserveRpm, ControllerSettings->mEngine.mMinRPM,
                           ControllerSettings->mEngine.mMaxRPM));
            const i32 ClampedGear = std::clamp(PreserveGear, -MaxRevGear, MaxFwdGear);
            if (ClampedGear != 0) {
                Record.Controller->GetTransmission().Set(ClampedGear, 1.0f);
            }
        }
        for (u32 WheelIdx = 0; WheelIdx < 4u; ++WheelIdx) {
            if (JPH::Wheel* WheelPtr = Record.Constraint->GetWheel(WheelIdx)) {
                WheelPtr->SetRotationAngle(PreserveSpinAngles[WheelIdx]);
                WheelPtr->SetAngularVelocity(PreserveAngularVelocities[WheelIdx]);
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
        JPH::BodyInterface& BodyIface = Sim.JoltSystem.GetBodyInterface();
        BodyIface.RemoveBody(Record.ChassisBodyId);
        BodyIface.DestroyBody(Record.ChassisBodyId);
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

void SyncVehiclesFromWorld(PhysicsWorld::ImplState& State, JoltSimulationState& Sim,
                           world::World& TargetWorld, f64 /*FixedDeltaSeconds*/) {
    PLANA_PROFILE_SCOPE("PhysicsWorld::SyncVehiclesFromWorld");

    JPH::BodyInterface& BodyIface = Sim.JoltSystem.GetBodyInterface();

    std::vector<u64> StaleKeys;
    for (const auto& [Key, _] : Sim.VehiclesByEntity) {
        const world::EntityId Ent = world::EntityId::Unpack64(Key);
        const auto* Trans = TargetWorld.TryGet<world::TransformComponent>(Ent);
        const auto* Veh = TargetWorld.TryGet<VehicleComponent>(Ent);
        if (!TargetWorld.IsAlive(Ent) || Trans == nullptr || Veh == nullptr || !Veh->Enabled) {
            StaleKeys.push_back(Key);
        }
    }
    std::ranges::sort(StaleKeys);
    for (const u64 Key : StaleKeys) {
        DestroyTrackedVehicle(Sim, world::EntityId::Unpack64(Key));
    }

    TargetWorld.EachDeterministic<world::TransformComponent, VehicleComponent>(
        [&](world::EntityId Entity, const world::TransformComponent& Trans,
            const VehicleComponent& Veh) {
            if (!Veh.Enabled) {
                return;
            }
            const u64 Key = Entity.Pack64();
            const VehicleTuningParams& Tuning = State.VehicleTuning.GetProfile(Veh.TuningProfile);

            auto ExistingVehIt = Sim.VehiclesByEntity.find(Key);
            if (ExistingVehIt == Sim.VehiclesByEntity.end()) {
                // VehicleChassis takes authoritative ownership over CharacterInner /
                // StandaloneCollider.
                DestroyTrackedCharacter(Sim, Entity, &TargetWorld);
                if (const auto OldBodyIt = Sim.BodiesByEntity.find(Key);
                    OldBodyIt != Sim.BodiesByEntity.end()) {
                    if (OldBodyIt->second.Owner == BodyOwnerKind::StandaloneCollider &&
                        !OldBodyIt->second.BodyId.IsInvalid()) {
                        BodyIface.RemoveBody(OldBodyIt->second.BodyId);
                        BodyIface.DestroyBody(OldBodyIt->second.BodyId);
                    }
                    Sim.BodiesByEntity.erase(OldBodyIt);
                }

                JPH::RefConst<JPH::Shape> ChassisShape =
                    BuildVehicleChassisShape(Sim, Tuning, Trans.Scale);

                JPH::BodyCreationSettings BodySettings(
                    ChassisShape, ToJoltRVec3(Trans.Position), ToJoltQuat(Trans.Rotation),
                    JPH::EMotionType::Dynamic, ToObjectLayer(PhysicsLayer::VehicleChassis));
                BodySettings.mUserData = Key;
                BodySettings.mFriction = State.Surfaces.Get(SurfaceType::Metal).Friction;
                BodySettings.mRestitution = State.Surfaces.Get(SurfaceType::Metal).Restitution;
                BodySettings.mLinearDamping = std::max(0.0f, Tuning.LinearDamping);
                BodySettings.mAngularDamping = std::max(0.0f, Tuning.AngularDamping);
                BodySettings.mMotionQuality = JPH::EMotionQuality::LinearCast;
                BodySettings.mAllowSleeping = true;
                BodySettings.mOverrideMassProperties =
                    JPH::EOverrideMassProperties::CalculateInertia;
                BodySettings.mMassPropertiesOverride.mMass = std::max(50.0f, Tuning.ChassisMassKg);

                if (const auto* Rb = TargetWorld.TryGet<RigidBodyComponent>(Entity)) {
                    BodySettings.mLinearVelocity = ToJoltVec3(Rb->LinearVelocity);
                    BodySettings.mAngularVelocity = ToJoltVec3(Rb->AngularVelocityRad);
                }

                const JPH::BodyID ChassisId =
                    BodyIface.CreateAndAddBody(BodySettings, JPH::EActivation::Activate);
                if (ChassisId.IsInvalid()) {
                    return;
                }

                auto NewRec = std::make_unique<TrackedVehicleRecord>();
                NewRec->Entity = Entity;
                NewRec->ChassisBodyId = ChassisId;
                NewRec->ProfileName = Veh.TuningProfile;
                NewRec->LastPosition = Trans.Position;
                NewRec->LastRotation = SafeNormalizeQuat(Trans.Rotation);
                NewRec->LastScale = Trans.Scale;

                const std::array<f32, 4> ZeroAngles{0.0f, 0.0f, 0.0f, 0.0f};
                if (!ConfigureVehicleConstraintOnBody(State, Sim, *NewRec, Tuning, Trans.Scale,
                                                      Tuning.MinEngineRpm, 0, ZeroAngles,
                                                      ZeroAngles)) {
                    BodyIface.RemoveBody(ChassisId);
                    BodyIface.DestroyBody(ChassisId);
                    return;
                }

                Sim.BodiesByEntity.emplace(Key,
                                           TrackedBodyRecord{
                                               .Entity = Entity,
                                               .BodyId = ChassisId,
                                               .MotionKind = BodyMotionKind::Dynamic,
                                               .Layer = PhysicsLayer::VehicleChassis,
                                               .Surface = SurfaceType::Metal,
                                               .Owner = BodyOwnerKind::VehicleChassis,
                                               .LastPosition = Trans.Position,
                                               .LastRotation = SafeNormalizeQuat(Trans.Rotation),
                                               .LastScale = Trans.Scale,
                                           });
                Sim.VehiclesByEntity.emplace(Key, std::move(NewRec));
                return;
            }

            TrackedVehicleRecord& Record = *ExistingVehIt->second;

            const core::Vec3 ScaleDiff = Trans.Scale - Record.LastScale;
            const bool ScaleChanged = glm::dot(ScaleDiff, ScaleDiff) > 1e-8f;

            // Zero-restart Live Tuning rebuild if profile, tuning revision, or scale changed!
            if (Record.AppliedTuningRevision != State.VehicleTuning.GetRevision() ||
                Record.ProfileName != Veh.TuningProfile || ScaleChanged) {
                f32 PrevRpm = Tuning.MinEngineRpm;
                i32 PrevGear = 0;
                std::array<f32, 4> PrevAngles{0.0f, 0.0f, 0.0f, 0.0f};
                std::array<f32, 4> PrevAngVel{0.0f, 0.0f, 0.0f, 0.0f};
                if (Record.Controller != nullptr) {
                    PrevRpm = Record.Controller->GetEngine().GetCurrentRPM();
                    PrevGear = Record.Controller->GetTransmission().GetCurrentGear();
                }
                if (Record.Constraint != nullptr) {
                    for (u32 Idx = 0; Idx < 4u; ++Idx) {
                        if (const JPH::Wheel* WPtr = Record.Constraint->GetWheel(Idx)) {
                            PrevAngles[Idx] = WPtr->GetRotationAngle();
                            PrevAngVel[Idx] = WPtr->GetAngularVelocity();
                            Record.CachedWheelGrounded[Idx] = WPtr->HasContact();
                        }
                    }
                }
                Record.ProfileName = Veh.TuningProfile;
                Record.LastScale = Trans.Scale;
                ConfigureVehicleConstraintOnBody(State, Sim, Record, Tuning, Trans.Scale, PrevRpm,
                                                 PrevGear, PrevAngles, PrevAngVel);
            }

            // Apply explicit ECS transform teleports (e.g. editor gizmo or scene reload).
            const core::Quat SafeRot = SafeNormalizeQuat(Trans.Rotation);
            const bool Teleported =
                (Trans.Position.DistanceSquaredTo(Record.LastPosition) > 1e-8) ||
                (std::abs(glm::dot(SafeRot, SafeNormalizeQuat(Record.LastRotation))) < 0.99999f);
            if (Teleported) {
                BodyIface.SetPositionAndRotation(Record.ChassisBodyId, ToJoltRVec3(Trans.Position),
                                                 ToJoltQuat(SafeRot), JPH::EActivation::Activate);
                Record.LastPosition = Trans.Position;
                Record.LastRotation = SafeRot;
                if (auto BodyIt = Sim.BodiesByEntity.find(Key);
                    BodyIt != Sim.BodiesByEntity.end()) {
                    BodyIt->second.LastPosition = Trans.Position;
                    BodyIt->second.LastRotation = SafeRot;
                }
            }
        });
}

void StepVehiclesPreUpdate(PhysicsWorld::ImplState& State, JoltSimulationState& Sim,
                           world::World& TargetWorld, f64 FixedDeltaSeconds) {
    if (Sim.VehiclesByEntity.empty() || FixedDeltaSeconds <= 0.0) {
        return;
    }

    JPH::BodyInterface& BodyIface = Sim.JoltSystem.GetBodyInterface();
    const auto Dt = static_cast<f32>(FixedDeltaSeconds);

    std::vector<u64> SortedKeys;
    SortedKeys.reserve(Sim.VehiclesByEntity.size());
    for (const auto& [Key, _] : Sim.VehiclesByEntity) {
        SortedKeys.push_back(Key);
    }
    std::ranges::sort(SortedKeys);

    for (const u64 Key : SortedKeys) {
        TrackedVehicleRecord& Record = *Sim.VehiclesByEntity.at(Key);
        auto* Veh = TargetWorld.TryGet<VehicleComponent>(Record.Entity);
        if (Veh == nullptr || !Veh->Enabled || Record.Controller == nullptr) {
            continue;
        }

        // Release stale occupancy if the driver entity died or exited abnormally.
        if (Veh->DriverEntity.IsValid()) {
            const auto* DriverChar =
                TargetWorld.IsAlive(Veh->DriverEntity)
                    ? TargetWorld.TryGet<CharacterControllerComponent>(Veh->DriverEntity)
                    : nullptr;
            if (DriverChar == nullptr || !DriverChar->Enabled || !DriverChar->IsInVehicle() ||
                DriverChar->OccupiedVehicle != Record.Entity) {
                Veh->DriverEntity = world::EntityId{};
                Veh->ThrottleInput = 0.0f;
                Veh->BrakeInput = 0.0f;
                Veh->SteerInput = 0.0f;
                Veh->HandbrakeInput = false;
                Veh->HornActive = false;
                Veh->ParkingBrakeEngaged = true;
            }
        }

        const VehicleTuningParams& Tuning = Record.ActiveTuning;
        const JPH::Quat ChassisRot = BodyIface.GetRotation(Record.ChassisBodyId);
        const JPH::Vec3 LinVel = BodyIface.GetLinearVelocity(Record.ChassisBodyId);
        const JPH::Vec3 WorldForward = ChassisRot * JPH::Vec3(0.0f, 0.0f, 1.0f);
        const JPH::Vec3 WorldUp = ChassisRot * JPH::Vec3(0.0f, 1.0f, 0.0f);

        const f32 ForwardMps = LinVel.Dot(WorldForward);
        const f32 SpeedMps = LinVel.Length();
        const f32 SpeedKmh = SpeedMps * 3.6f;

        // Speed-sensitive steering limit & fast self-centering / counter-steer smoothing.
        const f32 SpeedRatio =
            (Tuning.HighSpeedSteerThresholdKmh > 1.0f)
                ? std::clamp(SpeedKmh / Tuning.HighSpeedSteerThresholdKmh, 0.0f, 1.0f)
                : 0.0f;
        const f32 HighSpeedScale = std::clamp(
            Tuning.HighSpeedSteerAngleDeg / std::max(1.0f, Tuning.MaxSteerAngleDeg), 0.10f, 1.0f);
        const f32 EffectiveSteerScale = glm::mix(1.0f, HighSpeedScale, SpeedRatio);
        const f32 DesiredSteer = std::clamp(Veh->SteerInput, -1.0f, 1.0f) * EffectiveSteerScale;
        const bool IsReturningOrCounterSteering =
            (std::abs(DesiredSteer) < 0.02f) || (DesiredSteer * Record.SmoothedSteerInput < 0.0f);
        const f32 EffectiveRateDegPerSec =
            IsReturningOrCounterSteering
                ? std::max(Tuning.SteerRateDegPerSec, Tuning.SteerReturnRateDegPerSec)
                : Tuning.SteerRateDegPerSec;
        const f32 MaxSteerStep =
            (EffectiveRateDegPerSec / std::max(1.0f, Tuning.MaxSteerAngleDeg)) * Dt;
        const f32 SteerDelta =
            std::clamp(DesiredSteer - Record.SmoothedSteerInput, -MaxSteerStep, MaxSteerStep);
        Record.SmoothedSteerInput = std::clamp(Record.SmoothedSteerInput + SteerDelta, -1.0f, 1.0f);

        const f32 RawThrottle = std::clamp(Veh->ThrottleInput, 0.0f, 1.0f);
        const f32 RawBrake = std::clamp(Veh->BrakeInput, 0.0f, 1.0f);
        const f32 RevThresholdMps = std::max(0.2f, Tuning.ReverseTransitionSpeedMps);

        f32 ForwardCmd = 0.0f;
        f32 BrakeCmd = 0.0f;
        f32 HandbrakeCmd = Veh->HandbrakeInput ? 1.0f : 0.0f;

        if (RawThrottle > 0.01f && RawBrake <= 0.01f) {
            Veh->ParkingBrakeEngaged = false;
            if (ForwardMps < -RevThresholdMps) {
                BrakeCmd = RawThrottle;
            } else {
                ForwardCmd = RawThrottle;
            }
        } else if (RawBrake > 0.01f && RawThrottle <= 0.01f) {
            Veh->ParkingBrakeEngaged = false;
            if (ForwardMps > RevThresholdMps || Veh->HandbrakeInput) {
                BrakeCmd = RawBrake;
            } else {
                ForwardCmd = -RawBrake;
            }
        } else if (RawThrottle > 0.01f && RawBrake > 0.01f) {
            // Burnout / launch hold: throttle against front brakes.
            ForwardCmd = RawThrottle;
            BrakeCmd = RawBrake * 0.65f;
        } else if (Veh->ParkingBrakeEngaged && !Veh->DriverEntity.IsValid()) {
            BrakeCmd = 0.5f;
            HandbrakeCmd = 1.0f;
        }

        // Zero-delay forward <-> reverse gear engagement when transitioning near standstill.
        const i32 CurrGear = Record.Controller->GetTransmission().GetCurrentGear();
        if (ForwardCmd > 0.01f && CurrGear <= 0) {
            Record.Controller->GetTransmission().Set(1, 1.0f);
        } else if (ForwardCmd < -0.01f && CurrGear >= 0) {
            Record.Controller->GetTransmission().Set(-1, 1.0f);
        }

        // Enforce top-speed ceiling smoothly so drivetrain torque tapers at TopSpeedKmh.
        if ((ForwardCmd > 0.0f && ForwardMps * 3.6f >= Tuning.TopSpeedKmh) ||
            (ForwardCmd < 0.0f && -ForwardMps * 3.6f >= Tuning.ReverseTopSpeedKmh)) {
            ForwardCmd = 0.0f;
        }

        Record.HandbrakeActive = Veh->HandbrakeInput;
        Record.Controller->SetDriverInput(ForwardCmd, Record.SmoothedSteerInput, BrakeCmd,
                                          HandbrakeCmd);

        if (std::abs(ForwardCmd) > 0.005f || BrakeCmd > 0.005f || Veh->HandbrakeInput ||
            std::abs(Veh->SteerInput) > 0.005f || Veh->DriverEntity.IsValid()) {
            BodyIface.ActivateBody(Record.ChassisBodyId);
        }

        // Grounded GTA-style arcade responsiveness & stability assists (zero mid-air propulsion).
        u32 GroundedWheels = 0;
        f32 AvgSurfaceGrip = 0.0f;
        if (Record.Constraint != nullptr) {
            for (u32 WheelIdx = 0; WheelIdx < 4u; ++WheelIdx) {
                const JPH::Wheel* WPtr = Record.Constraint->GetWheel(WheelIdx);
                const bool HasContact =
                    (WPtr != nullptr && WPtr->HasContact()) || Record.CachedWheelGrounded[WheelIdx];
                Record.CachedWheelGrounded[WheelIdx] = false;
                if (HasContact) {
                    ++GroundedWheels;
                    AvgSurfaceGrip +=
                        State.Surfaces.Get(Record.WheelSurfaces[WheelIdx]).TireGripMultiplier;
                }
            }
        }

        if (GroundedWheels > 0u && BodyIface.IsActive(Record.ChassisBodyId)) {
            const f32 GroundedRatio = static_cast<f32>(GroundedWheels) * 0.25f;
            AvgSurfaceGrip /= static_cast<f32>(GroundedWheels);
            const f32 TractionScale = GroundedRatio * std::clamp(AvgSurfaceGrip, 0.10f, 2.0f);
            const f32 ChassisMass = std::max(50.0f, Tuning.ChassisMassKg);
            const JPH::Vec3 WorldRight = WorldForward.Cross(WorldUp);
            const JPH::Vec3 PlanarVel = LinVel - WorldUp * LinVel.Dot(WorldUp);
            const f32 PlanarSpeed = PlanarVel.Length();

            // 1. Snappy low/mid-speed forward & reverse launch assist tapering to 0 at TopSpeedKmh.
            if (ForwardCmd > 0.01f && Tuning.ArcadeDriveAccelMps2 > 0.0f) {
                const f32 TopMps = std::max(2.0f, Tuning.TopSpeedKmh / 3.6f);
                const f32 Envelope =
                    std::clamp(1.0f - std::max(0.0f, ForwardMps) / TopMps, 0.0f, 1.0f);
                BodyIface.AddForce(Record.ChassisBodyId,
                                   WorldForward * (ChassisMass * Tuning.ArcadeDriveAccelMps2 *
                                                   ForwardCmd * Envelope * TractionScale),
                                   JPH::EActivation::DontActivate);
            } else if (ForwardCmd < -0.01f && Tuning.ArcadeDriveAccelMps2 > 0.0f) {
                const f32 RevTopMps = std::max(2.0f, Tuning.ReverseTopSpeedKmh / 3.6f);
                const f32 Envelope =
                    std::clamp(1.0f - std::max(0.0f, -ForwardMps) / RevTopMps, 0.0f, 1.0f);
                BodyIface.AddForce(Record.ChassisBodyId,
                                   WorldForward * (ChassisMass * Tuning.ArcadeDriveAccelMps2 *
                                                   0.85f * ForwardCmd * Envelope * TractionScale),
                                   JPH::EActivation::DontActivate);
            }

            // 2. Crisp service braking & smooth natural coasting deceleration.
            if (BrakeCmd > 0.01f && RawThrottle <= 0.01f && !Veh->ParkingBrakeEngaged &&
                PlanarSpeed > 0.05f && Tuning.ArcadeBrakeDecelMps2 > 0.0f) {
                const JPH::Vec3 PlanarDir = PlanarVel / PlanarSpeed;
                const f32 DecelAccel = std::min(
                    PlanarSpeed / Dt, Tuning.ArcadeBrakeDecelMps2 * BrakeCmd * TractionScale);
                BodyIface.AddForce(Record.ChassisBodyId,
                                   -PlanarDir * (ChassisMass * DecelAccel * 0.55f),
                                   JPH::EActivation::DontActivate);
            } else if (RawThrottle <= 0.01f && RawBrake <= 0.01f && !Veh->HandbrakeInput &&
                       PlanarSpeed > 0.08f && Tuning.CoastDecelMps2 > 0.0f) {
                const JPH::Vec3 PlanarDir = PlanarVel / PlanarSpeed;
                const f32 CoastAccel =
                    std::min(PlanarSpeed / Dt, Tuning.CoastDecelMps2 * TractionScale);
                BodyIface.AddForce(Record.ChassisBodyId, -PlanarDir * (ChassisMass * CoastAccel),
                                   JPH::EActivation::DontActivate);
            }

            // 3. Planted lateral grip & crisp cornering / straightening yaw control (suspended
            // during handbrake drift so Spacebar slides stay controllable and fun).
            if (GroundedWheels >= 2u && !Veh->HandbrakeInput) {
                if (Tuning.ArcadeLateralGripDamping > 0.0f) {
                    const f32 LatMps = LinVel.Dot(WorldRight);
                    if (std::abs(LatMps) > 0.05f) {
                        const f32 MaxLatAccel = std::abs(LatMps) / Dt;
                        const f32 LatDampAccel =
                            std::clamp(LatMps * Tuning.ArcadeLateralGripDamping * TractionScale,
                                       -MaxLatAccel, MaxLatAccel);
                        BodyIface.AddForce(Record.ChassisBodyId,
                                           -WorldRight * (ChassisMass * LatDampAccel),
                                           JPH::EActivation::DontActivate);
                    }
                }

                const JPH::Vec3 AngVel = BodyIface.GetAngularVelocity(Record.ChassisBodyId);
                const f32 CurrentYawRad = AngVel.Dot(WorldUp);
                if (std::abs(Record.SmoothedSteerInput) > 0.02f && std::abs(ForwardMps) > 0.5f &&
                    Tuning.ArcadeTurnAssist > 0.0f) {
                    // Right-handed +Y up, +Z forward: SteerInput > 0 (Right = -X) corresponds to
                    // negative yaw rate around +Y when driving forward.
                    const f32 SignedSpeedScale = std::clamp(ForwardMps / 8.0f, -1.0f, 1.0f);
                    const f32 DesiredYawRad = -Record.SmoothedSteerInput * SignedSpeedScale *
                                              JPH::DegreesToRadians(Tuning.MaxSteerAngleDeg) *
                                              1.25f * EffectiveSteerScale;
                    const f32 YawError = DesiredYawRad - CurrentYawRad;
                    if (YawError * DesiredYawRad > 0.0f) {
                        const f32 TurnAlpha =
                            std::clamp(Tuning.ArcadeTurnAssist * TractionScale * Dt, 0.0f, 0.35f);
                        BodyIface.SetAngularVelocity(Record.ChassisBodyId,
                                                     AngVel + WorldUp * (YawError * TurnAlpha));
                    }
                } else if (std::abs(DesiredSteer) <= 0.02f && Tuning.YawStabilityDamping > 0.0f &&
                           std::abs(CurrentYawRad) > 1e-4f) {
                    const f32 NewYawRad =
                        CurrentYawRad * std::exp(-Tuning.YawStabilityDamping * TractionScale * Dt);
                    BodyIface.SetAngularVelocity(Record.ChassisBodyId,
                                                 AngVel + WorldUp * (NewYawRad - CurrentYawRad));
                }
            }
        }

        // Apply aerodynamic drag and speed-squared downforce when moving.
        if (SpeedMps > 0.25f) {
            const f32 SpeedSq = SpeedMps * SpeedMps;
            const JPH::Vec3 DragForce =
                -(LinVel / SpeedMps) * (0.5f * Tuning.AeroDragCoeff * SpeedSq);
            const JPH::Vec3 DownForce = -WorldUp * (Tuning.AeroDownforceCoeff * SpeedSq);
            BodyIface.AddForce(Record.ChassisBodyId, DragForce + DownForce,
                               JPH::EActivation::DontActivate);
        }
    }
}

void SyncVehiclesToWorld(PhysicsWorld::ImplState& /*State*/, JoltSimulationState& Sim,
                         world::World& TargetWorld) {
    const JPH::BodyInterface& BodyIface = Sim.JoltSystem.GetBodyInterface();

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

        JPH::RVec3 JoltPos{};
        JPH::Quat JoltRot{};
        BodyIface.GetPositionAndRotation(Record.ChassisBodyId, JoltPos, JoltRot);
        const core::WorldPos64 NewPos = FromJoltRVec3(JoltPos);
        const core::Quat NewRot = FromJoltQuat(JoltRot);
        const core::Vec3 LinVel = FromJoltVec3(BodyIface.GetLinearVelocity(Record.ChassisBodyId));
        const core::Vec3 AngVel = FromJoltVec3(BodyIface.GetAngularVelocity(Record.ChassisBodyId));

        if (auto* Trans = TargetWorld.TryGet<world::TransformComponent>(Entity)) {
            Trans->Position = NewPos;
            Trans->Rotation = NewRot;
        }
        if (auto* Rb = TargetWorld.TryGet<RigidBodyComponent>(Entity)) {
            Rb->LinearVelocity = LinVel;
            Rb->AngularVelocityRad = AngVel;
        }

        Record.LastPosition = NewPos;
        Record.LastRotation = NewRot;
        if (auto BodyIt = Sim.BodiesByEntity.find(Key); BodyIt != Sim.BodiesByEntity.end()) {
            BodyIt->second.LastPosition = NewPos;
            BodyIt->second.LastRotation = NewRot;
            BodyIt->second.LastLinearVelocity = LinVel;
            BodyIt->second.LastAngularVelocity = AngVel;
        }

        if (auto* Veh = TargetWorld.TryGet<VehicleComponent>(Entity)) {
            const core::Vec3 WorldForward = NewRot * core::Vec3{0.0f, 0.0f, 1.0f};
            Veh->ForwardSpeedMps = glm::dot(LinVel, WorldForward);
            Veh->SpeedKmh = glm::length(LinVel) * 3.6f;
            Veh->CurrentSteerInput = Record.SmoothedSteerInput;

            if (Record.Controller != nullptr) {
                Veh->EngineRpm = Record.Controller->GetEngine().GetCurrentRPM();
                Veh->CurrentGear = Record.Controller->GetTransmission().GetCurrentGear();
            }

            u32 GroundedCount = 0;
            f32 MaxRearSlipDeg = 0.0f;
            SurfaceType DomSurf = SurfaceType::Asphalt;

            if (Record.Constraint != nullptr) {
                for (u32 Idx = 0; Idx < 4u; ++Idx) {
                    const auto* WheelPtr =
                        static_cast<const JPH::WheelWV*>(Record.Constraint->GetWheel(Idx));
                    VehicleWheelTelemetry& Tel = Veh->Wheels[Idx];
                    if (WheelPtr == nullptr) {
                        Tel = VehicleWheelTelemetry{};
                        continue;
                    }
                    Tel.Grounded = WheelPtr->HasContact();
                    Tel.ContactSurface =
                        Tel.Grounded ? Record.WheelSurfaces[Idx] : SurfaceType::Default;
                    Tel.SuspensionLengthM = WheelPtr->GetSuspensionLength();
                    Tel.SteerAngleRad = WheelPtr->GetSteerAngle();
                    Tel.SpinAngleRad = WheelPtr->GetRotationAngle();
                    Tel.AngularVelocityRad = WheelPtr->GetAngularVelocity();
                    Tel.LongitudinalSlip = WheelPtr->mLongitudinalSlip;
                    Tel.LateralSlipDeg = glm::degrees(std::abs(WheelPtr->mLateralSlip));

                    if (Idx == 0u) {
                        Veh->CurrentSteerAngleDeg = glm::degrees(Tel.SteerAngleRad);
                    }
                    if (Tel.Grounded) {
                        ++GroundedCount;
                        DomSurf = Tel.ContactSurface;
                        if (Idx >= 2u) {
                            MaxRearSlipDeg = std::max(MaxRearSlipDeg, Tel.LateralSlipDeg);
                        }
                    }
                }
            }

            Veh->GroundedWheelCount = GroundedCount;
            Veh->DominantSurface = DomSurf;
            Veh->IsDrifting = (GroundedCount >= 2u) &&
                              (Veh->SpeedKmh >= Record.ActiveTuning.DriftMinSpeedKmh) &&
                              (MaxRearSlipDeg >= Record.ActiveTuning.DriftSlipAngleThresholdDeg);
        }
    }

    // Synchronize visual wheel entities to their parent chassis in deterministic EntityId order.
    TargetWorld.EachDeterministic<world::TransformComponent, VehicleWheelVisualComponent>(
        [&](world::EntityId /*WheelEnt*/, world::TransformComponent& WheelTrans,
            VehicleWheelVisualComponent& WheelVis) {
            bool NeedsResolve = !WheelVis.VehicleEntity.IsValid() ||
                                !TargetWorld.IsAlive(WheelVis.VehicleEntity) ||
                                !Sim.VehiclesByEntity.contains(WheelVis.VehicleEntity.Pack64());
            if (!NeedsResolve && !WheelVis.VehicleEntityName.empty()) {
                const auto* NameComp =
                    TargetWorld.TryGet<world::NameComponent>(WheelVis.VehicleEntity);
                if (NameComp == nullptr || NameComp->Name != WheelVis.VehicleEntityName) {
                    NeedsResolve = true;
                }
            }
            if (NeedsResolve) {
                WheelVis.VehicleEntity = world::EntityId{};
                if (!WheelVis.VehicleEntityName.empty()) {
                    WheelVis.VehicleEntity =
                        TargetWorld.FindEntityByName(WheelVis.VehicleEntityName);
                }
            }
            if (!WheelVis.VehicleEntity.IsValid() || WheelVis.WheelIndex >= 4u) {
                return;
            }
            const auto RecIt = Sim.VehiclesByEntity.find(WheelVis.VehicleEntity.Pack64());
            if (RecIt == Sim.VehiclesByEntity.end() || RecIt->second->Constraint == nullptr) {
                return;
            }

            const TrackedVehicleRecord& Rec = *RecIt->second;
            JPH::Vec3 RightAxis = ToJoltVec3(WheelVis.ModelRightAxis);
            if (RightAxis.LengthSq() <= 1e-6f) {
                RightAxis = JPH::Vec3::sAxisX();
            } else {
                RightAxis = RightAxis.Normalized();
            }
            JPH::Vec3 UpAxis = ToJoltVec3(WheelVis.ModelUpAxis);
            UpAxis -= RightAxis * UpAxis.Dot(RightAxis);
            if (UpAxis.LengthSq() <= 1e-6f) {
                const JPH::Vec3 Fallback =
                    (std::abs(RightAxis.GetY()) < 0.9f) ? JPH::Vec3::sAxisY() : JPH::Vec3::sAxisZ();
                UpAxis = (Fallback - RightAxis * Fallback.Dot(RightAxis)).Normalized();
            } else {
                UpAxis = UpAxis.Normalized();
            }

            const JPH::Mat44 LocalWheelMat =
                Rec.Constraint->GetWheelLocalTransform(WheelVis.WheelIndex, RightAxis, UpAxis);
            const core::Vec3 LocalPos = FromJoltVec3(LocalWheelMat.GetTranslation());
            const core::Quat LocalRot = FromJoltQuat(LocalWheelMat.GetQuaternion());

            WheelTrans.Position = Rec.LastPosition.Translated(Rec.LastRotation * LocalPos);
            WheelTrans.Rotation = SafeNormalizeQuat(Rec.LastRotation * LocalRot);
        });
}

void EmitVehicleDebugDraw(const JoltSimulationState& Sim, const world::World& TargetWorld,
                          world::DebugDrawBuffer& OutDebugDraw, const core::WorldPos64& ViewOrigin,
                          const PhysicsDebugDrawSettings& Settings) {
    if (!Settings.DrawColliders && !Settings.DrawVehicleTelemetry) {
        return;
    }
    const f64 MaxDistSq = Settings.MaxDistance * Settings.MaxDistance;

    std::vector<u64> SortedKeys;
    SortedKeys.reserve(Sim.VehiclesByEntity.size());
    for (const auto& [Key, _] : Sim.VehiclesByEntity) {
        SortedKeys.push_back(Key);
    }
    std::ranges::sort(SortedKeys);

    for (const u64 Key : SortedKeys) {
        const TrackedVehicleRecord& Rec = *Sim.VehiclesByEntity.at(Key);
        if (Rec.LastPosition.DistanceSquaredTo(ViewOrigin) > MaxDistSq ||
            Rec.Constraint == nullptr) {
            continue;
        }
        const VehicleTuningParams& Tuning = Rec.ActiveTuning;

        if (Settings.DrawColliders) {
            const core::WorldPos64 BoxCenter =
                Rec.LastPosition.Translated(Rec.LastRotation * Tuning.ChassisShapeLocalOffset);
            OutDebugDraw.AddWireBox(BoxCenter, Tuning.ChassisHalfExtents, Rec.LastRotation,
                                    core::Vec4{0.15f, 0.85f, 1.0f, 1.0f}, true, 1);
        }

        if (Settings.DrawVehicleTelemetry || Settings.DrawColliders) {
            const auto* Veh = TargetWorld.TryGet<VehicleComponent>(Rec.Entity);
            for (u32 Idx = 0; Idx < 4u; ++Idx) {
                const JPH::Wheel* WheelPtr = Rec.Constraint->GetWheel(Idx);
                if (WheelPtr == nullptr) {
                    continue;
                }
                const core::Vec3 HardPointLocal = FromJoltVec3(WheelPtr->GetSettings()->mPosition);
                const core::Vec3 SuspDirLocal =
                    FromJoltVec3(WheelPtr->GetSettings()->mSuspensionDirection);
                const core::WorldPos64 HardPointWorld =
                    Rec.LastPosition.Translated(Rec.LastRotation * HardPointLocal);
                const core::WorldPos64 HubWorld = HardPointWorld.Translated(
                    (Rec.LastRotation * SuspDirLocal) * WheelPtr->GetSuspensionLength());

                const bool Grounded = WheelPtr->HasContact();
                const core::Vec4 SuspColor = Grounded ? core::Vec4{0.20f, 1.0f, 0.35f, 1.0f}
                                                      : core::Vec4{1.0f, 0.30f, 0.25f, 1.0f};
                OutDebugDraw.AddLine(HardPointWorld, HubWorld, SuspColor, false, 1);

                const core::Vec4 WheelColor = (Veh != nullptr && Veh->IsDrifting && Idx >= 2u)
                                                  ? core::Vec4{1.0f, 0.55f, 0.10f, 1.0f}
                                                  : core::Vec4{0.95f, 0.90f, 0.20f, 1.0f};
                OutDebugDraw.AddWireSphere(HubWorld, Tuning.WheelRadiusM, WheelColor, 12, true, 1);
            }
        }
    }
}

nlohmann::json InspectVehicles(const JoltSimulationState& Sim) {
    nlohmann::json Arr = nlohmann::json::array();
    std::vector<u64> SortedKeys;
    SortedKeys.reserve(Sim.VehiclesByEntity.size());
    for (const auto& [Key, _] : Sim.VehiclesByEntity) {
        SortedKeys.push_back(Key);
    }
    std::ranges::sort(SortedKeys);

    for (const u64 Key : SortedKeys) {
        const TrackedVehicleRecord& Rec = *Sim.VehiclesByEntity.at(Key);
        f32 Rpm = 0.0f;
        i32 Gear = 0;
        if (Rec.Controller != nullptr) {
            Rpm = Rec.Controller->GetEngine().GetCurrentRPM();
            Gear = Rec.Controller->GetTransmission().GetCurrentGear();
        }
        Arr.push_back({
            {"entity_index", Rec.Entity.Index},
            {"profile", Rec.ProfileName},
            {"rpm", Rpm},
            {"gear", Gear},
            {"handbrake", Rec.HandbrakeActive},
        });
    }
    return Arr;
}

}  // namespace plana::physics

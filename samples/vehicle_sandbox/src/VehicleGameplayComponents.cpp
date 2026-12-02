#include "plana/samples/vehicle_sandbox/VehicleGameplayComponents.h"

#include <algorithm>
#include <array>
#include <format>
#include <nlohmann/json.hpp>
#include <vector>

#include "plana/platform/FileSystem.h"
#include "plana/world/ProfileTuningStoreImpl.h"

namespace plana::samples::vehicle_sandbox {

namespace {

[[nodiscard]] std::span<const core::EnumEntry> GetVehicleOccupantStateEnumEntries() {
    static const std::array<core::EnumEntry, 4> Entries = {{
        {.Name = "OnFoot", .Value = static_cast<i64>(VehicleOccupantState::OnFoot)},
        {.Name = "Entering", .Value = static_cast<i64>(VehicleOccupantState::Entering)},
        {.Name = "Driving", .Value = static_cast<i64>(VehicleOccupantState::Driving)},
        {.Name = "Exiting", .Value = static_cast<i64>(VehicleOccupantState::Exiting)},
    }};
    return Entries;
}

}  // namespace

const char* VehicleOccupantStateToString(VehicleOccupantState State) noexcept {
    switch (State) {
        case VehicleOccupantState::OnFoot:
            return "OnFoot";
        case VehicleOccupantState::Entering:
            return "Entering";
        case VehicleOccupantState::Driving:
            return "Driving";
        case VehicleOccupantState::Exiting:
            return "Exiting";
        default:
            return "Unknown";
    }
}

const core::TypeDescriptor& VehicleGameplayTuningParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<VehicleGameplayTuningParams>(
            "VehicleGameplayTuningParams",
            "Content-layer vehicle enter/exit, arcade handling assist, and seat/steering-wheel tuning."
        )
            .Field(
                "EnterVehicleMaxRadiusM",
                "EnterVehicleMaxRadiusM",
                &VehicleGameplayTuningParams::EnterVehicleMaxRadiusM
            )
            .Field(
                "EnterTransitionDurationSec",
                "EnterTransitionDurationSec",
                &VehicleGameplayTuningParams::EnterTransitionDurationSec
            )
            .Field(
                "ExitTransitionDurationSec",
                "ExitTransitionDurationSec",
                &VehicleGameplayTuningParams::ExitTransitionDurationSec
            )
            .Field(
                "MaxSafeExitVehicleSpeedKmh",
                "MaxSafeExitVehicleSpeedKmh",
                &VehicleGameplayTuningParams::MaxSafeExitVehicleSpeedKmh
            )
            .Field("TopSpeedKmh", "TopSpeedKmh", &VehicleGameplayTuningParams::TopSpeedKmh)
            .Field("ReverseTopSpeedKmh", "ReverseTopSpeedKmh", &VehicleGameplayTuningParams::ReverseTopSpeedKmh)
            .Field("ArcadeDriveAccelMps2", "ArcadeDriveAccelMps2", &VehicleGameplayTuningParams::ArcadeDriveAccelMps2)
            .Field("ArcadeBrakeDecelMps2", "ArcadeBrakeDecelMps2", &VehicleGameplayTuningParams::ArcadeBrakeDecelMps2)
            .Field("CoastDecelMps2", "CoastDecelMps2", &VehicleGameplayTuningParams::CoastDecelMps2)
            .Field("ArcadeTurnAssist", "ArcadeTurnAssist", &VehicleGameplayTuningParams::ArcadeTurnAssist)
            .Field(
                "ArcadeLateralGripDamping",
                "ArcadeLateralGripDamping",
                &VehicleGameplayTuningParams::ArcadeLateralGripDamping
            )
            .Field("YawStabilityDamping", "YawStabilityDamping", &VehicleGameplayTuningParams::YawStabilityDamping)
            .Field(
                "DriverSeatLocalOffset",
                "DriverSeatLocalOffset",
                &VehicleGameplayTuningParams::DriverSeatLocalOffset
            )
            .Field("LeftExitLocalOffset", "LeftExitLocalOffset", &VehicleGameplayTuningParams::LeftExitLocalOffset)
            .Field("RightExitLocalOffset", "RightExitLocalOffset", &VehicleGameplayTuningParams::RightExitLocalOffset)
            .Field("TopExitLocalOffset", "TopExitLocalOffset", &VehicleGameplayTuningParams::TopExitLocalOffset)
            .Field(
                "SteeringWheelLocalCenter",
                "SteeringWheelLocalCenter",
                &VehicleGameplayTuningParams::SteeringWheelLocalCenter
            )
            .Field("SteeringWheelRadiusM", "SteeringWheelRadiusM", &VehicleGameplayTuningParams::SteeringWheelRadiusM)
            .Field(
                "SteeringWheelMaxSpinDeg",
                "SteeringWheelMaxSpinDeg",
                &VehicleGameplayTuningParams::SteeringWheelMaxSpinDeg
            )
            .Field("SteeringWheelTiltDeg", "SteeringWheelTiltDeg", &VehicleGameplayTuningParams::SteeringWheelTiltDeg)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& VehicleOccupantComponent::DescribeType() {
    constexpr core::FieldFlags TelemetryFlags = core::FieldFlags::Inspectable;
    constexpr core::FieldFlags CommandFlags = core::FieldFlags::Inspectable | core::FieldFlags::LiveTunable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<VehicleOccupantComponent>(
            "VehicleOccupant",
            "Content-layer vehicle enter/drive/exit state machine for characters."
        )
            .Field("enabled", "Enabled", &VehicleOccupantComponent::Enabled)
            .Field("gameplay_tuning_profile", "GameplayTuningProfile", &VehicleOccupantComponent::GameplayTuningProfile)
            .Field(
                "interact_requested",
                "InteractRequested",
                &VehicleOccupantComponent::InteractRequested,
                CommandFlags
            )
            .EnumField(
                "state",
                "State",
                &VehicleOccupantComponent::State,
                GetVehicleOccupantStateEnumEntries(),
                TelemetryFlags
            )
            .Field(
                "occupied_vehicle_name",
                "OccupiedVehicleName",
                &VehicleOccupantComponent::OccupiedVehicleName,
                TelemetryFlags
            )
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& VehicleGameplayComponent::DescribeType() {
    constexpr core::FieldFlags TelemetryFlags = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<VehicleGameplayComponent>(
            "VehicleGameplay",
            "Content-layer vehicle seat/arcade-assist gameplay attachment."
        )
            .Field("enabled", "Enabled", &VehicleGameplayComponent::Enabled)
            .Field("gameplay_tuning_profile", "GameplayTuningProfile", &VehicleGameplayComponent::GameplayTuningProfile)
            .Field("enable_arcade_assist", "EnableArcadeAssist", &VehicleGameplayComponent::EnableArcadeAssist)
            .Field("horn_active", "HornActive", &VehicleGameplayComponent::HornActive, TelemetryFlags)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& PedestrianImpactTuningParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<PedestrianImpactTuningParams>(
            "PedestrianImpactTuningParams",
            "Content-layer thresholds and launch impulse for knocking pedestrians into ragdoll on a hit."
        )
            .Field(
                "ImpactSpeedThresholdMps",
                "ImpactSpeedThresholdMps",
                &PedestrianImpactTuningParams::ImpactSpeedThresholdMps
            )
            .Field(
                "ImpactImpulseThresholdNs",
                "ImpactImpulseThresholdNs",
                &PedestrianImpactTuningParams::ImpactImpulseThresholdNs
            )
            .Field(
                "ContactUpwardPopImpulseNs",
                "ContactUpwardPopImpulseNs",
                &PedestrianImpactTuningParams::ContactUpwardPopImpulseNs
            )
            .Field(
                "VehicleHitLaunchScale",
                "VehicleHitLaunchScale",
                &PedestrianImpactTuningParams::VehicleHitLaunchScale
            )
            .Field(
                "VehicleHitUpwardScale",
                "VehicleHitUpwardScale",
                &PedestrianImpactTuningParams::VehicleHitUpwardScale
            )
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& PedestrianImpactComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<PedestrianImpactComponent>(
            "PedestrianImpact",
            "Content-layer high-speed hit knockdown (vehicle chassis overlap or solver contact) into ragdoll."
        )
            .Field("enabled", "Enabled", &PedestrianImpactComponent::Enabled)
            .Field("impact_tuning_profile", "ImpactTuningProfile", &PedestrianImpactComponent::ImpactTuningProfile)
            .Build();
    return Descriptor;
}

void PedestrianImpactTuningTraits::BuildDefaults(
    std::string& OutDefaultProfileName,
    std::unordered_map<std::string, Params>& OutProfiles
) {
    OutDefaultProfileName = "default";
    OutProfiles.emplace("default", Params{});
}

bool PedestrianImpactTuningTraits::Validate(const Params& P, std::string& OutError) {
    if (!(P.ImpactSpeedThresholdMps >= 0.0f) || !(P.ImpactImpulseThresholdNs >= 0.0f)) {
        OutError = "pedestrian_impact_tuning thresholds must be non-negative";
        return false;
    }
    return true;
}

void VehicleGameplayTuningTraits::BuildDefaults(
    std::string& OutDefaultProfileName,
    std::unordered_map<std::string, Params>& OutProfiles
) {
    OutDefaultProfileName = "sports_coupe";

    Params Coupe{};
    OutProfiles.emplace("sports_coupe", Coupe);

    Params Suv{};
    Suv.TopSpeedKmh = 138.0f;
    Suv.ReverseTopSpeedKmh = 42.0f;
    Suv.ArcadeDriveAccelMps2 = 7.8f;
    Suv.ArcadeBrakeDecelMps2 = 12.5f;
    Suv.CoastDecelMps2 = 4.6f;
    OutProfiles.emplace("offroad_suv", Suv);
}

bool VehicleGameplayTuningTraits::Validate(const Params& P, std::string& OutError) {
    if (P.TopSpeedKmh < 5.0f || P.ReverseTopSpeedKmh < 2.0f || P.SteeringWheelRadiusM <= 0.02f ||
        P.EnterVehicleMaxRadiusM <= 0.1f) {
        OutError = "vehicle_gameplay_tuning constraints violated";
        return false;
    }
    return true;
}

}  // namespace plana::samples::vehicle_sandbox

template class plana::world::ProfileTuningStore<plana::samples::vehicle_sandbox::VehicleGameplayTuningTraits>;
template class plana::world::ProfileTuningStore<plana::samples::vehicle_sandbox::PedestrianImpactTuningTraits>;

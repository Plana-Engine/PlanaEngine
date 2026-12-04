#include "plana/games/vehicle_sandbox/VehicleGameplayComponents.h"

#include <algorithm>
#include <array>
#include <format>
#include <nlohmann/json.hpp>
#include <vector>

#include "plana/world/ProfileTuningStoreImpl.h"

namespace plana::games::vehicle_sandbox {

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
            .Field("EnterVehicleMaxRadiusM", &VehicleGameplayTuningParams::EnterVehicleMaxRadiusM)
            .Field("EnterTransitionDurationSec", &VehicleGameplayTuningParams::EnterTransitionDurationSec)
            .Field("ExitTransitionDurationSec", &VehicleGameplayTuningParams::ExitTransitionDurationSec)
            .Field("MaxSafeExitVehicleSpeedKmh", &VehicleGameplayTuningParams::MaxSafeExitVehicleSpeedKmh)
            .Field("TopSpeedKmh", &VehicleGameplayTuningParams::TopSpeedKmh)
            .Field("ReverseTopSpeedKmh", &VehicleGameplayTuningParams::ReverseTopSpeedKmh)
            .Field("ArcadeDriveAccelerationMps2", &VehicleGameplayTuningParams::ArcadeDriveAccelerationMps2)
            .Field("ArcadeBrakeDecelerationMps2", &VehicleGameplayTuningParams::ArcadeBrakeDecelerationMps2)
            .Field("CoastDecelerationMps2", &VehicleGameplayTuningParams::CoastDecelerationMps2)
            .Field("ArcadeTurnAssist", &VehicleGameplayTuningParams::ArcadeTurnAssist)
            .Field("ArcadeLateralGripDamping", &VehicleGameplayTuningParams::ArcadeLateralGripDamping)
            .Field("YawStabilityDamping", &VehicleGameplayTuningParams::YawStabilityDamping)
            .Field("DriverSeatLocalOffset", &VehicleGameplayTuningParams::DriverSeatLocalOffset)
            .Field("LeftExitLocalOffset", &VehicleGameplayTuningParams::LeftExitLocalOffset)
            .Field("RightExitLocalOffset", &VehicleGameplayTuningParams::RightExitLocalOffset)
            .Field("TopExitLocalOffset", &VehicleGameplayTuningParams::TopExitLocalOffset)
            .Field("SteeringWheelLocalCenter", &VehicleGameplayTuningParams::SteeringWheelLocalCenter)
            .Field("SteeringWheelRadiusM", &VehicleGameplayTuningParams::SteeringWheelRadiusM)
            .Field("SteeringWheelMaxSpinDeg", &VehicleGameplayTuningParams::SteeringWheelMaxSpinDeg)
            .Field("SteeringWheelTiltDeg", &VehicleGameplayTuningParams::SteeringWheelTiltDeg)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& VehicleOccupantComponent::DescribeType() {
    constexpr core::FieldFlags TelemetryFlags = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<VehicleOccupantComponent>(
            "VehicleOccupant",
            "Content-layer vehicle enter/drive/exit state machine for characters."
        )
            .Field("Enabled", &VehicleOccupantComponent::Enabled)
            .EnumField("State", &VehicleOccupantComponent::State, GetVehicleOccupantStateEnumEntries(), TelemetryFlags)
            .Field("OccupiedVehicle", &VehicleOccupantComponent::OccupiedVehicle, TelemetryFlags)
            .Field("StateTimerSec", &VehicleOccupantComponent::StateTimerSec, TelemetryFlags)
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
            .Field("Enabled", &VehicleGameplayComponent::Enabled)
            .Field("GameplayTuningProfile", &VehicleGameplayComponent::GameplayTuningProfile)
            .Field("EnableArcadeAssist", &VehicleGameplayComponent::EnableArcadeAssist)
            .Field("HornActive", &VehicleGameplayComponent::HornActive, TelemetryFlags)
            .Field("Driver", &VehicleGameplayComponent::Driver, TelemetryFlags)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& PedestrianImpactTuningParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<PedestrianImpactTuningParams>(
            "PedestrianImpactTuningParams",
            "Content-layer thresholds and launch impulse for knocking pedestrians into ragdoll on a hit."
        )
            .Field("ImpactSpeedThresholdMps", &PedestrianImpactTuningParams::ImpactSpeedThresholdMps)
            .Field("ImpactImpulseThresholdNs", &PedestrianImpactTuningParams::ImpactImpulseThresholdNs)
            .Field("ContactUpwardPopImpulseNs", &PedestrianImpactTuningParams::ContactUpwardPopImpulseNs)
            .Field("VehicleHitLaunchScale", &PedestrianImpactTuningParams::VehicleHitLaunchScale)
            .Field("VehicleHitUpwardScale", &PedestrianImpactTuningParams::VehicleHitUpwardScale)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& PedestrianImpactComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<PedestrianImpactComponent>(
            "PedestrianImpact",
            "Content-layer high-speed hit knockdown (vehicle chassis overlap or solver contact) into ragdoll."
        )
            .Field("Enabled", &PedestrianImpactComponent::Enabled)
            .Field("ImpactTuningProfile", &PedestrianImpactComponent::ImpactTuningProfile)
            .Build();
    return Descriptor;
}

bool PedestrianImpactTuningTraits::Validate(const Params& P, std::string& OutError) {
    if (!(P.ImpactSpeedThresholdMps >= 0.0f) || !(P.ImpactImpulseThresholdNs >= 0.0f)) {
        OutError = "pedestrian_impact_tuning thresholds must be non-negative";
        return false;
    }
    return true;
}

bool VehicleGameplayTuningTraits::Validate(const Params& P, std::string& OutError) {
    if (P.TopSpeedKmh < 5.0f || P.ReverseTopSpeedKmh < 2.0f || P.SteeringWheelRadiusM <= 0.02f ||
        P.EnterVehicleMaxRadiusM <= 0.1f) {
        OutError = "vehicle_gameplay_tuning constraints violated";
        return false;
    }
    return true;
}

}  // namespace plana::games::vehicle_sandbox

template class plana::world::ProfileTuningStore<plana::games::vehicle_sandbox::VehicleGameplayTuningTraits>;
template class plana::world::ProfileTuningStore<plana::games::vehicle_sandbox::PedestrianImpactTuningTraits>;

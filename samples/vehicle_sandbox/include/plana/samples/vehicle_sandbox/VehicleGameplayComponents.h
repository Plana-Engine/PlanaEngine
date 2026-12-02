#pragma once

#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>
#include <unordered_map>

#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/world/Entity.h"
#include "plana/world/ProfileTuningStore.h"

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::samples::vehicle_sandbox {

enum class VehicleOccupantState : u8 {
    OnFoot = 0,
    Entering = 1,
    Driving = 2,
    Exiting = 3,
};

[[nodiscard]] const char* VehicleOccupantStateToString(VehicleOccupantState State) noexcept;

// Content-layer vehicle gameplay parameters (enter/exit rules, GTA-style arcade handling assists,
// seat/exit offsets, and steering-wheel Hand IK geometry). Kept outside engine/* core.
struct VehicleGameplayTuningParams {
    // Enter / Exit rules
    f32 EnterVehicleMaxRadiusM = 3.40f;
    f32 EnterTransitionDurationSec = 0.24f;
    f32 ExitTransitionDurationSec = 0.18f;
    f32 MaxSafeExitVehicleSpeedKmh = 35.0f;

    // Grounded GTA-Style Arcade Responsiveness & Stability Assists
    f32 TopSpeedKmh = 165.0f;
    f32 ReverseTopSpeedKmh = 48.0f;
    f32 ArcadeDriveAccelMps2 = 9.5f;
    f32 ArcadeBrakeDecelMps2 = 14.5f;
    f32 CoastDecelMps2 = 4.2f;
    f32 ArcadeTurnAssist = 2.4f;
    f32 ArcadeLateralGripDamping = 3.2f;
    f32 YawStabilityDamping = 3.8f;

    // Driver Seat, Steering Wheel IK & Safe Exit Offsets (vehicle body local space)
    core::Vec3 DriverSeatLocalOffset{-0.40f, 0.48f, 0.05f};
    core::Vec3 LeftExitLocalOffset{-1.62f, 0.15f, 0.05f};
    core::Vec3 RightExitLocalOffset{1.62f, 0.15f, 0.05f};
    core::Vec3 TopExitLocalOffset{0.0f, 1.65f, 0.0f};
    core::Vec3 SteeringWheelLocalCenter{0.0f, 0.94f, 0.38f};
    f32 SteeringWheelRadiusM = 0.165f;
    f32 SteeringWheelMaxSpinDeg = 65.0f;
    f32 SteeringWheelTiltDeg = -22.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct VehicleGameplayTuningTraits {
    using Params = VehicleGameplayTuningParams;
    static constexpr world::ProfileTuningPolicy Policy{.StrictSchemaVersion = false, .RequireProfileOnLoad = false};
    [[nodiscard]] static std::string_view DomainKey() noexcept {
        return "vehicle_gameplay_tuning";
    }
    static void BuildDefaults(std::string& OutDefaultProfileName, std::unordered_map<std::string, Params>& OutProfiles);
    [[nodiscard]] static bool Validate(const Params& Candidate, std::string& OutError);
};

// Named-profile `Tuning` store for VehicleGameplayTuningParams (see world::ProfileTuningStore).
using VehicleGameplayTuningStore = world::ProfileTuningStore<VehicleGameplayTuningTraits>;

// Content-layer rules for knocking pedestrians into ragdoll on a hit: thresholds for solver contacts and for
// the vehicle chassis vs standing capsule overlap, and the launch impulse. Profiles are looked up by
// PedestrianImpactComponent::ImpactTuningProfile, or by the entity's ragdoll tuning profile name when empty.
struct PedestrianImpactTuningParams {
    f32 ImpactSpeedThresholdMps = 7.5f;
    f32 ImpactImpulseThresholdNs = 420.0f;
    // Upward impulse added to a contact-triggered knockdown.
    f32 ContactUpwardPopImpulseNs = 180.0f;
    // Launch impulse of a vehicle hit, as fractions of (ragdoll mass x vehicle speed).
    f32 VehicleHitLaunchScale = 0.95f;
    f32 VehicleHitUpwardScale = 0.38f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct PedestrianImpactTuningTraits {
    using Params = PedestrianImpactTuningParams;
    static constexpr world::ProfileTuningPolicy Policy{.StrictSchemaVersion = false, .RequireProfileOnLoad = false};
    [[nodiscard]] static std::string_view DomainKey() noexcept {
        return "pedestrian_impact_tuning";
    }
    static void BuildDefaults(std::string& OutDefaultProfileName, std::unordered_map<std::string, Params>& OutProfiles);
    [[nodiscard]] static bool Validate(const Params& Candidate, std::string& OutError);
};

using PedestrianImpactTuningStore = world::ProfileTuningStore<PedestrianImpactTuningTraits>;

// Content-layer ECS component: this ragdoll character is knocked down by high-speed hits
// (vehicle_sandbox.ragdoll_impact). Added on scene load to every RagdollComponent entity that lacks it.
struct PedestrianImpactComponent {
    bool Enabled = true;
    // Empty: use the entity's RagdollComponent::TuningProfile name.
    std::string ImpactTuningProfile;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Content-layer ECS component attached to characters capable of entering/driving vehicles.
struct VehicleOccupantComponent {
    bool Enabled = true;
    std::string GameplayTuningProfile = "sports_coupe";

    // Transient driving command inputs (routed by the vehicle_sandbox.input system)
    f32 ThrottleInput = 0.0f;
    f32 BrakeInput = 0.0f;
    f32 SteerInput = 0.0f;
    bool HandbrakeInput = false;
    bool HornInput = false;
    bool InteractRequested = false;

    // Live enter/exit state machine telemetry
    VehicleOccupantState State = VehicleOccupantState::OnFoot;
    world::EntityId OccupiedVehicle{};
    std::string OccupiedVehicleName;
    f32 StateTimerSec = 0.0f;

    // Transient interpolation anchors
    core::WorldPos64 TransitionStartPos{};
    core::Quat TransitionStartRot{1.0f, 0.0f, 0.0f, 0.0f};

    [[nodiscard]] bool IsInVehicle() const noexcept {
        return State == VehicleOccupantState::Entering || State == VehicleOccupantState::Driving;
    }

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Content-layer ECS component attached to vehicles for gameplay occupancy, horn, and arcade assists.
struct VehicleGameplayComponent {
    bool Enabled = true;
    std::string GameplayTuningProfile = "sports_coupe";
    bool EnableArcadeAssist = true;
    bool HornActive = false;
    world::EntityId DriverEntity{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::samples::vehicle_sandbox

#pragma once

#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>
#include <unordered_map>

#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/world/Entity.h"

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

class VehicleGameplayTuningStore {
public:
    VehicleGameplayTuningStore();

    void ResetDefaults();

    [[nodiscard]] const VehicleGameplayTuningParams& GetProfile(std::string_view ProfileName) const;
    [[nodiscard]] bool HasProfile(std::string_view ProfileName) const;
    [[nodiscard]] const std::string& GetDefaultProfileName() const noexcept {
        return DefaultProfileName;
    }

    void SetProfile(std::string ProfileName, const VehicleGameplayTuningParams& Params);

    [[nodiscard]] u64 GetRevision() const noexcept {
        return Revision;
    }

    [[nodiscard]] nlohmann::json ToJson() const;
    [[nodiscard]] bool LoadFromJson(const nlohmann::json& RootJson, std::string& OutError);
    [[nodiscard]] bool PatchFromJson(const nlohmann::json& PatchJson, std::string& OutError);

    [[nodiscard]] bool LoadFromFile(
        const platform::VirtualFileSystem& Vfs,
        std::string_view LogicalOrPhysicalPath,
        std::string& OutError
    );
    [[nodiscard]] bool SaveToFile(
        platform::VirtualFileSystem& Vfs,
        std::string_view LogicalOrPhysicalPath,
        std::string& OutError
    ) const;

    [[nodiscard]] nlohmann::json Inspect() const;

private:
    std::string DefaultProfileName = "sports_coupe";
    std::unordered_map<std::string, VehicleGameplayTuningParams> Profiles;
    VehicleGameplayTuningParams FallbackProfile{};
    u64 Revision = 1;
};

// Content-layer ECS component attached to characters capable of entering/driving vehicles.
struct VehicleOccupantComponent {
    bool Enabled = true;
    std::string GameplayTuningProfile = "sports_coupe";

    // Transient driving command inputs (routed by VehicleSandboxModule on GameStage::Input)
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

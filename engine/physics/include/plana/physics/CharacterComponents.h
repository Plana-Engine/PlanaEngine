#pragma once

#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>
#include <unordered_map>

#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/physics/SurfaceType.h"
#include "plana/world/Entity.h"

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::physics {

enum class CharacterMovementState : u8 {
    Grounded = 0,
    Jumping = 1,
    Falling = 2,
    Crouching = 3,
    EnteringVehicle = 4,
    DrivingVehicle = 5,
    ExitingVehicle = 6,
};

[[nodiscard]] const char* CharacterMovementStateToString(CharacterMovementState State) noexcept;

struct CharacterTuningParams {
    f32 CapsuleRadiusM = 0.35f;
    f32 StandingCapsuleHalfHeightM = 0.55f;
    f32 CrouchCapsuleHalfHeightM = 0.25f;
    f32 CharacterMassKg = 75.0f;
    f32 MaxPushStrengthN = 950.0f;

    f32 WalkSpeedMps = 2.6f;
    f32 SprintSpeedMps = 6.2f;
    f32 CrouchSpeedMps = 1.6f;
    f32 GroundAccelerationMps2 = 34.0f;
    f32 GroundDecelerationMps2 = 28.0f;
    f32 AirControlAccelerationMps2 = 10.0f;

    f32 JumpVelocityMps = 5.4f;
    f32 CoyoteTimeSec = 0.12f;
    f32 JumpBufferTimeSec = 0.12f;
    f32 GravityScale = 1.25f;

    f32 MaxSlopeAngleDeg = 46.0f;
    f32 MaxStepHeightM = 0.42f;
    f32 StickToFloorStepDownM = 0.45f;
    f32 TurnSpeedDegPerSec = 540.0f;

    f32 EnterVehicleMaxRadiusM = 3.40f;
    f32 EnterTransitionDurationSec = 0.24f;
    f32 ExitTransitionDurationSec = 0.18f;
    f32 MaxSafeExitVehicleSpeedKmh = 35.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

class CharacterTuningStore {
public:
    CharacterTuningStore();

    void ResetDefaults();

    [[nodiscard]] const CharacterTuningParams& GetProfile(std::string_view ProfileName) const;
    [[nodiscard]] bool HasProfile(std::string_view ProfileName) const;
    [[nodiscard]] const std::string& GetDefaultProfileName() const noexcept {
        return DefaultProfileName;
    }

    void SetProfile(std::string ProfileName, const CharacterTuningParams& Params);

    [[nodiscard]] u64 GetRevision() const noexcept { return Revision; }

    [[nodiscard]] nlohmann::json ToJson() const;
    [[nodiscard]] bool LoadFromJson(const nlohmann::json& RootJson, std::string& OutError);
    [[nodiscard]] bool PatchFromJson(const nlohmann::json& PatchJson, std::string& OutError);

    [[nodiscard]] bool LoadFromFile(const platform::VirtualFileSystem& Vfs,
                                    std::string_view LogicalOrPhysicalPath, std::string& OutError);
    [[nodiscard]] bool SaveToFile(platform::VirtualFileSystem& Vfs,
                                  std::string_view LogicalOrPhysicalPath,
                                  std::string& OutError) const;

    [[nodiscard]] nlohmann::json Inspect() const;

private:
    std::string DefaultProfileName = "default";
    std::unordered_map<std::string, CharacterTuningParams> Profiles;
    CharacterTuningParams FallbackProfile{};
    u64 Revision = 1;
};

struct CharacterControllerComponent {
    bool Enabled = true;
    bool PlayerControlled = true;
    std::string TuningProfile = "default";

    // On-foot locomotion inputs (MoveInput.x = right, MoveInput.y = forward relative to
    // ReferenceYawRad)
    core::Vec2 MoveInput{0.0f, 0.0f};
    f32 ReferenceYawRad = 0.0f;
    bool SprintHeld = false;
    bool CrouchHeld = false;
    bool JumpRequested = false;
    bool JumpHeld = false;
    bool InteractRequested = false;

    // Driving inputs forwarded to OccupiedVehicle when EnteringVehicle / DrivingVehicle
    f32 VehicleThrottleInput = 0.0f;
    f32 VehicleBrakeInput = 0.0f;
    f32 VehicleSteerInput = 0.0f;
    bool VehicleHandbrakeInput = false;
    bool VehicleHornInput = false;

    // Live simulation & Enter/Exit state machine telemetry
    CharacterMovementState State = CharacterMovementState::Grounded;
    core::Vec3 Velocity{0.0f, 0.0f, 0.0f};
    f32 HorizontalSpeedMps = 0.0f;
    bool IsGrounded = false;
    SurfaceType GroundSurface = SurfaceType::Default;
    world::EntityId OccupiedVehicle{};
    std::string OccupiedVehicleName;
    f32 StateTimerSec = 0.0f;

    [[nodiscard]] bool IsInVehicle() const noexcept {
        return State == CharacterMovementState::EnteringVehicle ||
               State == CharacterMovementState::DrivingVehicle;
    }

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::physics

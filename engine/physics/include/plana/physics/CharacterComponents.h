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
    ExternalControl = 4,
    Ragdoll = 5,
    RecoveringFromRagdoll = 6,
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

    // When true, CharacterVirtual collision/stepping is suspended so external gameplay logic
    // (mounting, cutscenes, ladders, etc.) owns entity Transform and Velocity directly.
    bool ExternalControlActive = false;

    // Transient root-motion displacement consumed on the next StepCharacters fixed tick
    bool HasPendingRootMotion = false;
    core::Vec3 PendingRootMotionWorldDelta{0.0f, 0.0f, 0.0f};
    f32 PendingRootMotionYawDeltaRad = 0.0f;
    f32 RecoveryDurationSec = 0.85f;

    // Live simulation telemetry
    CharacterMovementState State = CharacterMovementState::Grounded;
    core::Vec3 Velocity{0.0f, 0.0f, 0.0f};
    f32 HorizontalSpeedMps = 0.0f;
    bool IsGrounded = false;
    SurfaceType GroundSurface = SurfaceType::Default;
    f32 StateTimerSec = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::physics

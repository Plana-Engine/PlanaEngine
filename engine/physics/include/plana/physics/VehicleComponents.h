#pragma once

#include <array>
#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/physics/SurfaceType.h"
#include "plana/world/Entity.h"

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::physics {

enum class VehicleDriveType : u8 {
    RearWheelDrive = 0,
    FrontWheelDrive = 1,
    AllWheelDrive = 2,
};

struct VehicleTuningParams {
    VehicleDriveType DriveType = VehicleDriveType::AllWheelDrive;

    // Chassis & Aerodynamics
    f32 ChassisMassKg = 1420.0f;
    core::Vec3 ChassisHalfExtents{0.88f, 0.36f, 2.08f};
    core::Vec3 ChassisShapeLocalOffset{0.0f, 0.42f, 0.0f};
    core::Vec3 CenterOfMassOffset{0.0f, -0.30f, 0.02f};
    f32 MaxPitchRollAngleDeg = 68.0f;
    f32 LinearDamping = 0.05f;
    f32 AngularDamping = 0.48f;
    f32 AeroDragCoeff = 0.36f;
    f32 AeroDownforceCoeff = 1.65f;

    // Engine & Zero-Delay Automatic Gearbox
    f32 MaxEngineTorqueNm = 780.0f;
    f32 MinEngineRpm = 1000.0f;
    f32 MaxEngineRpm = 7400.0f;
    f32 EngineInertia = 0.32f;
    f32 EngineDamping = 0.22f;
    f32 ShiftUpRpm = 6000.0f;
    f32 ShiftDownRpm = 2400.0f;
    f32 ClutchStrength = 34.0f;
    f32 GearSwitchTimeSec = 0.0f;
    f32 ClutchReleaseTimeSec = 0.01f;
    f32 GearSwitchLatencySec = 0.04f;
    f32 ReverseTransitionSpeedMps = 2.5f;
    f32 DifferentialRatio = 3.65f;
    f32 LimitedSlipRatio = 1.50f;
    f32 AllWheelFrontTorqueSplit = 0.32f;
    f32 ReverseGearRatio = -3.30f;
    std::vector<f32> ForwardGearRatios{3.20f, 2.12f, 1.52f, 1.16f, 0.92f, 0.76f};

    // Speed-Sensitive Steering & Quick Self-Centering
    f32 MaxSteerAngleDeg = 38.0f;
    f32 HighSpeedSteerAngleDeg = 15.0f;
    f32 HighSpeedSteerThresholdKmh = 135.0f;
    f32 SteerRateDegPerSec = 360.0f;
    f32 SteerReturnRateDegPerSec = 540.0f;

    // 4-Wheel Geometry & Suspension (0=FL, 1=FR, 2=RL, 3=RR)
    f32 WheelBaseHalfZ = 1.38f;
    f32 TrackHalfWidthX = 0.92f;
    f32 WheelMountHeightY = 0.36f;
    f32 WheelRadiusM = 0.34f;
    f32 WheelWidthM = 0.28f;
    f32 WheelMassKg = 20.0f;
    f32 SuspensionMinLengthM = 0.12f;
    f32 SuspensionMaxLengthM = 0.36f;
    f32 SuspensionPreloadM = 0.04f;
    f32 FrontSpringFrequencyHz = 2.05f;
    f32 FrontSpringDamping = 0.64f;
    f32 RearSpringFrequencyHz = 1.95f;
    f32 RearSpringDamping = 0.62f;
    f32 FrontAntiRollStiffness = 12500.0f;
    f32 RearAntiRollStiffness = 10500.0f;

    // Brakes, Tire Grip & Handbrake Drift
    f32 FrontBrakeTorqueNm = 3800.0f;
    f32 RearBrakeTorqueNm = 2600.0f;
    f32 HandbrakeTorqueNm = 5400.0f;
    f32 ParkedBrakeTorqueNm = 4000.0f;
    f32 FrontLongitudinalGrip = 1.55f;
    f32 RearLongitudinalGrip = 1.58f;
    f32 FrontLateralGrip = 1.68f;
    f32 RearLateralGrip = 1.60f;
    f32 HandbrakeRearLateralGripMultiplier = 0.34f;
    f32 DriftSlipAngleThresholdDeg = 10.0f;
    f32 DriftMinSpeedKmh = 16.0f;

    // Grounded GTA-Style Arcade Responsiveness & Stability Assists
    f32 TopSpeedKmh = 165.0f;
    f32 ReverseTopSpeedKmh = 48.0f;
    f32 ArcadeDriveAccelMps2 = 9.5f;
    f32 ArcadeBrakeDecelMps2 = 14.5f;
    f32 CoastDecelMps2 = 4.2f;
    f32 ArcadeTurnAssist = 2.4f;
    f32 ArcadeLateralGripDamping = 3.2f;
    f32 YawStabilityDamping = 3.8f;

    // Driver Seat & Safe Exit Offsets (body local space)
    core::Vec3 DriverSeatLocalOffset{-0.40f, 0.48f, 0.05f};
    core::Vec3 LeftExitLocalOffset{-1.62f, 0.15f, 0.05f};
    core::Vec3 RightExitLocalOffset{1.62f, 0.15f, 0.05f};
    core::Vec3 TopExitLocalOffset{0.0f, 1.65f, 0.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Instance-owned declarative JSON tuning table for 4-wheel vehicles.
// Supports zero-restart live hot-reload and transactional JSON-RPC patching.
class VehicleTuningStore {
public:
    VehicleTuningStore();

    void ResetDefaults();

    [[nodiscard]] const VehicleTuningParams& GetProfile(std::string_view ProfileName) const;
    [[nodiscard]] bool HasProfile(std::string_view ProfileName) const;
    [[nodiscard]] const std::string& GetDefaultProfileName() const noexcept {
        return DefaultProfileName;
    }

    void SetProfile(std::string ProfileName, const VehicleTuningParams& Params);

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
    std::string DefaultProfileName = "sports_coupe";
    std::unordered_map<std::string, VehicleTuningParams> Profiles;
    VehicleTuningParams FallbackProfile{};
    u64 Revision = 1;
};

struct VehicleWheelTelemetry {
    bool Grounded = false;
    SurfaceType ContactSurface = SurfaceType::Default;
    f32 SuspensionLengthM = 0.30f;
    f32 SteerAngleRad = 0.0f;
    f32 SpinAngleRad = 0.0f;
    f32 AngularVelocityRad = 0.0f;
    f32 LongitudinalSlip = 0.0f;
    f32 LateralSlipDeg = 0.0f;
};

struct VehicleComponent {
    bool Enabled = true;
    std::string TuningProfile = "sports_coupe";

    // Driver command inputs (written by gameplay / character controller / tests)
    f32 ThrottleInput = 0.0f;
    f32 BrakeInput = 0.0f;
    f32 SteerInput = 0.0f;
    bool HandbrakeInput = false;
    bool ParkingBrakeEngaged = true;
    bool HornActive = false;

    // Runtime occupancy (transient)
    world::EntityId DriverEntity{};

    // Live simulation telemetry (populated deterministically in SyncToWorld)
    f32 ForwardSpeedMps = 0.0f;
    f32 SpeedKmh = 0.0f;
    f32 EngineRpm = 1000.0f;
    i32 CurrentGear = 0;
    f32 CurrentSteerInput = 0.0f;
    f32 CurrentSteerAngleDeg = 0.0f;
    u32 GroundedWheelCount = 0;
    bool IsDrifting = false;
    SurfaceType DominantSurface = SurfaceType::Asphalt;
    std::array<VehicleWheelTelemetry, 4> Wheels{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Attaches a visual wheel entity to one of the 4 simulated wheels (0=FL, 1=FR, 2=RL, 3=RR) of a
// VehicleComponent entity, updating its 64-bit TransformComponent every SyncToWorld.
struct VehicleWheelVisualComponent {
    std::string VehicleEntityName;
    world::EntityId VehicleEntity{};
    u32 WheelIndex = 0;
    core::Vec3 ModelRightAxis{1.0f, 0.0f, 0.0f};
    core::Vec3 ModelUpAxis{0.0f, 1.0f, 0.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::physics

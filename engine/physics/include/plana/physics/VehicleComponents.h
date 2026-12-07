#pragma once

#include <array>
#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "plana/core/Angle.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/physics/SurfaceType.h"
#include "plana/world/EntityRef.h"
#include "plana/world/ProfileTuningStore.h"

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
    core::Degrees MaxPitchRollAngleDeg{68.0f};
    f32 LinearDamping = 0.05f;
    f32 AngularDamping = 0.48f;
    f32 AeroDragCoefficient = 0.36f;
    f32 AeroDownforceCoefficient = 1.65f;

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
    core::Degrees MaxSteerAngleDeg{38.0f};
    core::Degrees HighSpeedSteerAngleDeg{15.0f};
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
    f32 FrontLongitudinalGrip = 1.55f;
    f32 RearLongitudinalGrip = 1.58f;
    f32 FrontLateralGrip = 1.68f;
    f32 RearLateralGrip = 1.60f;
    f32 HandbrakeRearLateralGripMultiplier = 0.34f;
    core::Degrees DriftSlipAngleThresholdDeg{10.0f};
    f32 DriftMinSpeedKmh = 16.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Instance-owned declarative JSON tuning table for 4-wheel vehicles.
// Supports zero-restart live hot-reload and transactional JSON-RPC patching.
struct VehicleTuningTraits {
    using Params = VehicleTuningParams;
    static constexpr world::ProfileTuningPolicy Policy{.DefaultProfile = "sports_coupe"};
    [[nodiscard]] static std::string_view DomainKey() noexcept {
        return "vehicle_tuning";
    }
    [[nodiscard]] static bool Validate(const Params& Candidate, std::string& OutError);
    // ForwardGearRatios is a variable-length array that reflection does not describe.
    [[nodiscard]] static nlohmann::json SerializeProfile(const Params& Profile);
    [[nodiscard]] static bool PatchProfile(Params& InOutProfile, const nlohmann::json& Patch, std::string& OutError);
};

// Named-profile `Tuning` store for VehicleTuningParams (see world::ProfileTuningStore).
using VehicleTuningStore = world::ProfileTuningStore<VehicleTuningTraits>;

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

struct PhysicsWriteKey;

// What a driver (game module, AI or test) asks of a vehicle (AGENTS.md rule `write-owner`: others write it, physics
// reads it); what the simulation produced is VehicleRuntimeComponent.
struct VehicleComponent {
    bool Enabled = true;
    std::string TuningProfile = "sports_coupe";

    f32 ThrottleInput = 0.0f;
    f32 BrakeInput = 0.0f;
    f32 SteerInput = 0.0f;
    bool HandbrakeInput = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The simulation state of a VehicleComponent entity, filled deterministically every tick (runtime only, never saved).
// Physics adds it; others read it.
struct VehicleRuntimeComponent {
    using WriteKey = PhysicsWriteKey;

    // Held until the driver first throttles or brakes, so a spawned vehicle stays put.
    bool ParkingBrakeEngaged = true;
    f32 ForwardSpeedMps = 0.0f;
    f32 SpeedKmh = 0.0f;
    f32 EngineRpm = 1000.0f;
    i32 CurrentGear = 0;
    f32 CurrentSteerInput = 0.0f;
    core::Degrees CurrentSteerAngleDeg{0.0f};
    f32 EffectiveSteerScale = 1.0f;
    u32 GroundedWheelCount = 0;
    bool IsDrifting = false;
    SurfaceType DominantSurface = SurfaceType::Asphalt;
    std::array<VehicleWheelTelemetry, 4> Wheels{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Attaches a visual wheel entity to one of the 4 simulated wheels (0 = front right at -X, 1 = front left,
// 2 = rear right, 3 = rear left) of a
// VehicleComponent entity, updating its 64-bit TransformComponent every SyncToWorld.
struct VehicleWheelVisualComponent {
    world::EntityRef Vehicle{};
    u32 WheelIndex = 0;
    core::Vec3 ModelRightAxis{1.0f, 0.0f, 0.0f};
    core::Vec3 ModelUpAxis{0.0f, 1.0f, 0.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::physics

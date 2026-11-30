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

namespace plana::physics {
class PhysicsWorld;
}

namespace plana::world {
class World;
}

namespace plana::runtime {

struct CameraTuningParams {
    f32 OnFootArmLengthM = 3.60f;
    core::Vec3 OnFootPivotOffset{0.0f, 1.52f, 0.0f};
    core::Vec3 OnFootShoulderOffset{0.36f, 0.06f, 0.0f};

    f32 VehicleArmLengthM = 6.40f;
    core::Vec3 VehiclePivotOffset{0.0f, 1.35f, 0.0f};
    f32 VehicleLookAheadPerMps = 0.07f;

    f32 ProbeSphereRadiusM = 0.22f;
    f32 MinWallClearanceDistM = 0.45f;
    f32 CollisionPullInRate = 42.0f;
    f32 CollisionRecoverRate = 7.5f;

    f32 PitchMinDeg = -52.0f;
    f32 PitchMaxDeg = 70.0f;
    f32 LookSensitivityDegPerUnit = 0.22f;

    f32 VehicleAutoAlignStrength = 2.8f;
    f32 VehicleAutoAlignMinSpeedKmh = 8.0f;
    f32 ManualLookCooldownSec = 1.25f;

    f32 BaseFovDeg = 58.0f;
    f32 MaxSpeedFovDeg = 74.0f;
    f32 FovReferenceSpeedKmh = 140.0f;
    f32 FovBlendRate = 6.0f;

    f32 EnterExitBlendDurationSec = 0.32f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

class CameraTuningStore {
public:
    CameraTuningStore();

    void ResetDefaults();

    [[nodiscard]] const CameraTuningParams& GetProfile(std::string_view ProfileName) const;
    [[nodiscard]] bool HasProfile(std::string_view ProfileName) const;
    [[nodiscard]] const std::string& GetDefaultProfileName() const noexcept {
        return DefaultProfileName;
    }

    void SetProfile(std::string ProfileName, const CameraTuningParams& Params);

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
    std::unordered_map<std::string, CameraTuningParams> Profiles;
    CameraTuningParams FallbackProfile{};
    u64 Revision = 1;
};

struct ThirdPersonCameraComponent {
    bool Enabled = true;
    std::string TargetEntityName = "PlayerCharacter";
    world::EntityId TargetEntity{};
    std::string TuningProfile = "default";

    f32 OrbitYawDeg = 0.0f;
    f32 OrbitPitchDeg = 16.0f;

    // Live spring-arm state (inspectable)
    f32 CurrentArmLengthM = 3.60f;
    f32 CurrentVehicleBlend = 0.0f;
    f32 ManualLookCooldownSec = 0.0f;
    bool WallOccluded = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Instance-owned 3rd-Person Spring-Arm Camera Rig supporting Jolt sphere-sweep wall avoidance,
// smooth character <-> vehicle chase framing blend, and vehicle speed-linked dynamic FOV.
class CameraRigSystem {
public:
    static void RegisterComponents(world::World& TargetWorld);

    [[nodiscard]] CameraTuningStore& GetTuning() noexcept {
        return Tuning;
    }
    [[nodiscard]] const CameraTuningStore& GetTuning() const noexcept {
        return Tuning;
    }

    // Returns true if at least one active ThirdPersonCameraComponent drove a camera this step.
    bool Step(
        world::World& TargetWorld,
        const physics::PhysicsWorld& PhysWorld,
        const core::Vec2& LookDelta,
        f32 DeltaSeconds
    );

    [[nodiscard]] nlohmann::json Inspect() const;

private:
    CameraTuningStore Tuning;
    u32 LastActiveRigCount = 0;
};

}  // namespace plana::runtime

#pragma once

#include <string>

#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"

namespace plana::world {

struct NameComponent {
    std::string Name;
    std::string Tag;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// World-space transform anchored in 64-bit WorldPos64 coordinates to prevent float32 precision
// degradation in multi-kilometer open worlds.
struct TransformComponent {
    core::WorldPos64 Position{0.0, 0.0, 0.0};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 Scale{1.0f, 1.0f, 1.0f};

    // Optional parent hierarchy binding resolved in World::SyncTransforms().
    core::Uuid ParentUuid{};
    core::Vec3 LocalOffset{0.0f, 0.0f, 0.0f};
    core::Quat LocalRotation{1.0f, 0.0f, 0.0f, 0.0f};

    [[nodiscard]] core::Vec3 GetForward() const noexcept {
        const core::Vec3 Raw = Rotation * core::Vec3{0.0f, 0.0f, -1.0f};
        const f32 LenSq = glm::dot(Raw, Raw);
        return (LenSq > 1e-8f) ? (Raw / std::sqrt(LenSq)) : core::Vec3{0.0f, 0.0f, -1.0f};
    }

    [[nodiscard]] core::Vec3 GetUp() const noexcept {
        const core::Vec3 Raw = Rotation * core::Vec3{0.0f, 1.0f, 0.0f};
        const f32 LenSq = glm::dot(Raw, Raw);
        return (LenSq > 1e-8f) ? (Raw / std::sqrt(LenSq)) : core::Vec3{0.0f, 1.0f, 0.0f};
    }

    [[nodiscard]] core::Vec3 GetRight() const noexcept {
        const core::Vec3 Raw = Rotation * core::Vec3{1.0f, 0.0f, 0.0f};
        const f32 LenSq = glm::dot(Raw, Raw);
        return (LenSq > 1e-8f) ? (Raw / std::sqrt(LenSq)) : core::Vec3{1.0f, 0.0f, 0.0f};
    }

    void SetLookAt(const core::WorldPos64& Target,
                   const core::Vec3& WorldUp = core::Vec3{0.0f, 1.0f, 0.0f}) noexcept {
        const core::DVec3 Delta = Target.OffsetFrom(Position);
        const f64 DistSq = glm::dot(Delta, Delta);
        if (DistSq <= 1e-16) {
            return;
        }
        const core::DVec3 NormDelta = Delta / std::sqrt(DistSq);
        const core::Vec3 Fwd{
            static_cast<f32>(NormDelta.x),
            static_cast<f32>(NormDelta.y),
            static_cast<f32>(NormDelta.z),
        };
        const f32 UpLenSq = glm::dot(WorldUp, WorldUp);
        core::Vec3 SafeUp =
            (UpLenSq > 1e-8f) ? (WorldUp / std::sqrt(UpLenSq)) : core::Vec3{0.0f, 1.0f, 0.0f};
        if (std::abs(glm::dot(Fwd, SafeUp)) > 0.9995f) {
            SafeUp = (std::abs(Fwd.z) < 0.99f) ? core::Vec3{0.0f, 0.0f, 1.0f}
                                               : core::Vec3{1.0f, 0.0f, 0.0f};
        }
        Rotation = glm::normalize(glm::quatLookAtRH(Fwd, SafeUp));
        if (ParentUuid.IsValid()) {
            LocalRotation = Rotation;
        }
    }

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

enum class PrimitiveShape : u8 {
    Box = 0,
    Sphere = 1,
    Plane = 2,
};

struct ProceduralMeshComponent {
    PrimitiveShape Shape = PrimitiveShape::Box;
    core::Vec4 TintColor{1.0f, 1.0f, 1.0f, 1.0f};
    core::Vec2 UvScale{1.0f, 1.0f};
    bool UseCheckerTexture = true;
    bool WireframeDebug = false;
    bool Visible = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

enum class ShadingModelOverride : u8 {
    FromMaterial = 0,
    LitPbr = 1,
    Unlit = 2,
    Toon = 3,
};

// M3 cooked static mesh / glTF model prefab renderer component.
struct StaticMeshComponent {
    std::string MeshAssetPath;
    std::string MaterialOverridePath;
    core::Vec4 TintColor{1.0f, 1.0f, 1.0f, 1.0f};
    core::Vec2 UvScale{1.0f, 1.0f};
    ShadingModelOverride ShadingOverride = ShadingModelOverride::FromMaterial;
    bool CastShadows = true;
    bool Visible = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// M3 Split-Sum IBL sky & Cascaded Shadow Map environment component.
struct EnvironmentComponent {
    core::Vec3 SkyZenithColor{0.10f, 0.27f, 0.68f};
    core::Vec3 SkyHorizonColor{0.58f, 0.74f, 0.94f};
    core::Vec3 GroundColor{0.14f, 0.13f, 0.12f};
    f32 IblIntensity = 1.0f;
    f32 ShadowMaxDistance = 85.0f;
    f32 ShadowNormalBias = 0.025f;
    u32 ShadowCascadeCount = 4;
    u32 ShadowMapResolution = 1024;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct CameraComponent {
    f32 FovYDegrees = 55.0f;
    f32 NearPlane = 0.1f;
    f32 FarPlane = 2000.0f;
    bool Primary = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct DirectionalLightComponent {
    core::Vec3 SunDirection = glm::normalize(core::Vec3{0.55f, 0.80f, 0.65f});
    core::Vec3 Color{1.0f, 0.97f, 0.92f};
    f32 Intensity = 1.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct KinematicMotionComponent {
    core::Vec3 LinearVelocity{0.0f, 0.0f, 0.0f};
    core::Vec3 AngularVelocityRad{0.0f, 0.0f, 0.0f};
    bool Enabled = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::world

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
        return glm::normalize(Rotation * core::Vec3{0.0f, 0.0f, -1.0f});
    }

    [[nodiscard]] core::Vec3 GetUp() const noexcept {
        return glm::normalize(Rotation * core::Vec3{0.0f, 1.0f, 0.0f});
    }

    [[nodiscard]] core::Vec3 GetRight() const noexcept {
        return glm::normalize(Rotation * core::Vec3{1.0f, 0.0f, 0.0f});
    }

    void SetLookAt(const core::WorldPos64& Target,
                   const core::Vec3& WorldUp = core::Vec3{0.0f, 1.0f, 0.0f}) noexcept {
        const core::DVec3 Delta = Target.OffsetFrom(Position);
        const core::Vec3 Dir{static_cast<f32>(Delta.x), static_cast<f32>(Delta.y),
                             static_cast<f32>(Delta.z)};
        const f32 LenSq = glm::dot(Dir, Dir);
        if (LenSq > 1e-8f) {
            Rotation = glm::quatLookAtRH(Dir / std::sqrt(LenSq), WorldUp);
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

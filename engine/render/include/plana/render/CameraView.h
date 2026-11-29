#pragma once

#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::render {

enum class RenderMeshKind : u8 {
    DemoCube = 0,
    Box = 1,
    Sphere = 2,
    Plane = 3,
};

// Camera state anchored in 64-bit world space (WorldPos64).
// View matrix is always constructed around camera-relative (0, 0, 0) in float32 to eliminate
// large-world floating-point jitter across open-world coordinates.
struct CameraData {
    core::WorldPos64 WorldOrigin{0.0, 1.6, 3.6};
    core::Vec3 Forward = glm::normalize(core::Vec3{0.0f, -0.40f, -1.0f});
    core::Vec3 Up{0.0f, 1.0f, 0.0f};
    f32 FovYRadians = glm::radians(55.0f);
    f32 AspectRatio = 16.0f / 9.0f;
    f32 NearPlane = 0.1f;
    f32 FarPlane = 1000.0f;

    [[nodiscard]] core::Mat4 ComputeCameraRelativeView() const noexcept {
        const core::Vec3 SafeForward = glm::normalize(Forward);
        return glm::lookAtRH(core::Vec3{0.0f, 0.0f, 0.0f}, SafeForward, Up);
    }

    [[nodiscard]] core::Mat4 ComputeProjection() const noexcept {
        const f32 SafeAspect = (AspectRatio > 0.0001f) ? AspectRatio : 1.0f;
        return glm::perspectiveRH_ZO(FovYRadians, SafeAspect, NearPlane, FarPlane);
    }

    [[nodiscard]] core::Mat4 ComputeCameraRelativeViewProj() const noexcept {
        return ComputeProjection() * ComputeCameraRelativeView();
    }
};

struct RenderObject {
    u64 EntityId = 0;
    RenderMeshKind MeshKind = RenderMeshKind::DemoCube;
    core::WorldPos64 WorldPosition{0.0, 0.0, 0.0};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 Scale{1.0f, 1.0f, 1.0f};
    core::Vec4 TintColor{1.0f, 1.0f, 1.0f, 1.0f};
    core::Vec2 UvScale{1.0f, 1.0f};
    bool UseBindlessChecker = true;

    // Subtracts CameraOrigin in float64 BEFORE converting translation to float32.
    [[nodiscard]] core::Mat4 BuildCameraRelativeModelMatrix(
        const core::WorldPos64& CameraOrigin) const noexcept {
        const core::Vec3 CameraRelativePos = WorldPosition.ToCameraRelative(CameraOrigin);
        const core::Mat4 Trans = glm::translate(core::Mat4{1.0f}, CameraRelativePos);
        const core::Mat4 Rot = glm::mat4_cast(Rotation);
        const core::Mat4 Scl = glm::scale(core::Mat4{1.0f}, Scale);
        return Trans * Rot * Scl;
    }

    [[nodiscard]] core::Mat3 BuildNormalMatrix() const noexcept {
        const core::Mat3 Rot3 = glm::mat3_cast(Rotation);
        const core::Vec3 InvScale{
            (Scale.x != 0.0f) ? (1.0f / Scale.x) : 1.0f,
            (Scale.y != 0.0f) ? (1.0f / Scale.y) : 1.0f,
            (Scale.z != 0.0f) ? (1.0f / Scale.z) : 1.0f,
        };
        return Rot3 * glm::mat3(glm::scale(core::Mat4{1.0f}, InvScale));
    }
};

struct DebugLineSegment {
    core::Vec3 CameraRelativeStart{0.0f, 0.0f, 0.0f};
    core::Vec3 CameraRelativeEnd{0.0f, 0.0f, 0.0f};
    core::Vec4 Color{1.0f, 1.0f, 1.0f, 1.0f};
    bool DepthTest = true;
};

// Immutable per-frame snapshot extracted during FrameStage::RenderSync.
struct RenderScene {
    u64 FrameIndex = 0;
    u64 SimTick = 0;
    CameraData Camera{};
    core::Vec3 SunDirection = glm::normalize(core::Vec3{0.55f, 0.80f, 0.65f});
    std::vector<RenderObject> Objects;
    std::vector<DebugLineSegment> DebugLines;
};

}  // namespace plana::render

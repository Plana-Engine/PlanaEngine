#pragma once

#include <cmath>

#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::render {

// Camera state anchored in 64-bit world space (WorldPosition64).
// View matrix is always constructed around camera-relative (0, 0, 0) in float32 to eliminate
// large-world floating-point jitter across open-world coordinates.
struct CameraData {
    core::WorldPosition64 WorldOrigin{0.0, 1.6, 3.6};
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

    // World-space direction of the view ray through a point of the image: NdcX -1 = left edge, +1 = right edge; NdcY
    // -1 = bottom, +1 = top. (0, 0) is Forward.
    [[nodiscard]] core::Vec3 ComputeViewRayDirection(f32 NdcX, f32 NdcY) const noexcept {
        const core::Vec3 SafeForward = glm::normalize(Forward);
        const core::Vec3 Right = glm::normalize(glm::cross(SafeForward, Up));
        const core::Vec3 ScreenUp = glm::cross(Right, SafeForward);
        const f32 HalfFovSlope = std::tan(FovYRadians * 0.5f);
        const f32 SafeAspect = (AspectRatio > 0.0001f) ? AspectRatio : 1.0f;
        return glm::normalize(
            SafeForward + (Right * (NdcX * HalfFovSlope * SafeAspect)) + (ScreenUp * (NdcY * HalfFovSlope))
        );
    }
};

}  // namespace plana::render

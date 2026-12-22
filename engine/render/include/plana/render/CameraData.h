#pragma once

#include <cmath>

#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/render/ViewShape.h"

namespace plana::render {

// A ray through a point of the image: it starts at WorldOrigin + OriginOffset (the eye of a perspective camera, a point
// on the image plane of an orthographic one) and runs along Direction.
struct ViewRay {
    core::Vec3 OriginOffset{0.0f, 0.0f, 0.0f};
    core::Vec3 Direction = core::Axis::Forward;
};

struct CameraData {
    core::WorldPosition64 WorldOrigin{0.0, 1.6, 3.6};
    core::Vec3 Forward = glm::normalize(core::Vec3{0.0f, -0.40f, -1.0f});
    core::Vec3 Up = core::Axis::Up;
    bool Orthographic = false;
    f32 FovYRadians = glm::radians(55.0f);
    f32 OrthographicHeight = 10.0f;
    f32 AspectRatio = 16.0f / 9.0f;
    f32 NearPlane = 0.1f;
    f32 FarPlane = 1000.0f;

    [[nodiscard]] core::Mat4 ComputeCameraRelativeView() const noexcept {
        const core::Vec3 SafeForward = glm::normalize(Forward);
        return glm::lookAtRH(core::Vec3{0.0f, 0.0f, 0.0f}, SafeForward, Up);
    }

    [[nodiscard]] f32 SafeAspectRatio() const noexcept {
        return (AspectRatio > 0.0001f) ? AspectRatio : 1.0f;
    }

    [[nodiscard]] ViewShape ComputeViewShape() const noexcept {
        if (Orthographic) {
            const f32 HalfHeight = 0.5f * OrthographicHeight;
            return ViewShape{.HalfOffset = core::Vec2{HalfHeight * SafeAspectRatio(), HalfHeight}};
        }
        const f32 HalfSlopeY = std::tan(FovYRadians * 0.5f);
        return ViewShape{.HalfSlope = core::Vec2{HalfSlopeY * SafeAspectRatio(), HalfSlopeY}};
    }

    [[nodiscard]] core::Mat4 ComputeProjection() const noexcept {
        if (Orthographic) {
            const core::Vec2 Half = ComputeViewShape().HalfOffset;
            return glm::orthoRH_ZO(-Half.x, Half.x, -Half.y, Half.y, NearPlane, FarPlane);
        }
        return glm::perspectiveRH_ZO(FovYRadians, SafeAspectRatio(), NearPlane, FarPlane);
    }

    [[nodiscard]] core::Mat4 ComputeCameraRelativeViewProj() const noexcept {
        return ComputeProjection() * ComputeCameraRelativeView();
    }

    [[nodiscard]] ViewRay ComputeViewRay(f32 NdcX, f32 NdcY) const noexcept {
        const core::Vec3 SafeForward = glm::normalize(Forward);
        const core::Vec3 Right = glm::normalize(glm::cross(SafeForward, Up));
        const core::Vec3 ScreenUp = glm::cross(Right, SafeForward);
        const ViewShape Shape = ComputeViewShape();
        const core::Vec3 Lateral = (Right * NdcX * Shape.HalfSlope.x) + (ScreenUp * NdcY * Shape.HalfSlope.y);
        const core::Vec3 Offset = (Right * NdcX * Shape.HalfOffset.x) + (ScreenUp * NdcY * Shape.HalfOffset.y);
        return ViewRay{.OriginOffset = Offset, .Direction = glm::normalize(SafeForward + Lateral)};
    }
};

}  // namespace plana::render

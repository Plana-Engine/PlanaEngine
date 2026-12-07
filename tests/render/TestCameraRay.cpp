#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>

#include "plana/render/CameraData.h"

// View rays through image points (DevTools drops prefabs where the ray under the mouse hits the world).

TEST_CASE("CameraData view rays go through the image corners of the frustum", "[render][camera]") {
    using Catch::Approx;
    plana::render::CameraData Camera;
    Camera.Forward = {0.0f, 0.0f, 1.0f};
    Camera.Up = {0.0f, 1.0f, 0.0f};
    Camera.FovYRadians = 2.0f * std::atan(0.5f);
    Camera.AspectRatio = 2.0f;

    const plana::core::Vec3 Center = Camera.ComputeViewRayDirection(0.0f, 0.0f);
    CHECK(Center.z == Approx(1.0f));

    // Top edge: tan(half fov) = 0.5 up per meter forward.
    const plana::core::Vec3 Top = Camera.ComputeViewRayDirection(0.0f, 1.0f);
    CHECK(Top.y / Top.z == Approx(0.5f));
    CHECK(Top.x == Approx(0.0f).margin(1e-6));

    // Right edge: the aspect ratio widens it, and image right is cross(forward, up) (-X when facing +Z).
    const plana::core::Vec3 Right = Camera.ComputeViewRayDirection(1.0f, 0.0f);
    CHECK(Right.x / Right.z == Approx(-1.0f));
    CHECK(glm::length(Right) == Approx(1.0f));

    // The projection maps the ray back to the same image point.
    const plana::core::Vec4 Clip = Camera.ComputeCameraRelativeViewProj() * plana::core::Vec4(Right, 1.0f);
    CHECK(Clip.x / Clip.w == Approx(1.0f));
    CHECK(Clip.y / Clip.w == Approx(0.0f).margin(1e-5));
}

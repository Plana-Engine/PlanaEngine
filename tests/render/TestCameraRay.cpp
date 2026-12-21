#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>

#include "plana/render/CameraData.h"

TEST_CASE("CameraData view rays go through the image corners of the frustum", "[render][camera]") {
    using Catch::Approx;
    plana::render::CameraData Camera;
    Camera.Forward = {0.0f, 0.0f, 1.0f};
    Camera.Up = {0.0f, 1.0f, 0.0f};
    Camera.FovYRadians = 2.0f * std::atan(0.5f);
    Camera.AspectRatio = 2.0f;

    const plana::core::Vec3 Center = Camera.ComputeViewRay(0.0f, 0.0f).Direction;
    CHECK(Center.z == Approx(1.0f));

    const plana::core::Vec3 Top = Camera.ComputeViewRay(0.0f, 1.0f).Direction;
    CHECK(Top.y / Top.z == Approx(0.5f));
    CHECK(Top.x == Approx(0.0f).margin(1e-6));

    const plana::core::Vec3 Right = Camera.ComputeViewRay(1.0f, 0.0f).Direction;
    CHECK(Right.x / Right.z == Approx(-1.0f));
    CHECK(glm::length(Right) == Approx(1.0f));

    const plana::core::Vec4 Clip = Camera.ComputeCameraRelativeViewProj() * plana::core::Vec4(Right, 1.0f);
    CHECK(Clip.x / Clip.w == Approx(1.0f));
    CHECK(Clip.y / Clip.w == Approx(0.0f).margin(1e-5));
}

TEST_CASE("An orthographic camera's view rays are parallel and start across the image plane", "[render][camera]") {
    using Catch::Approx;
    plana::render::CameraData Camera;
    Camera.Forward = {0.0f, 0.0f, 1.0f};
    Camera.Up = {0.0f, 1.0f, 0.0f};
    Camera.Orthographic = true;
    Camera.OrthographicHeight = 10.0f;
    Camera.AspectRatio = 2.0f;

    const plana::render::ViewRay Corner = Camera.ComputeViewRay(1.0f, 1.0f);
    CHECK(Corner.Direction.z == Approx(1.0f));
    CHECK(Corner.OriginOffset.x == Approx(-10.0f));
    CHECK(Corner.OriginOffset.y == Approx(5.0f));

    const plana::core::Vec3 Far = Corner.OriginOffset + (Corner.Direction * 50.0f);
    const plana::core::Vec4 Clip = Camera.ComputeCameraRelativeViewProj() * plana::core::Vec4(Far, 1.0f);
    CHECK(Clip.w == Approx(1.0f));
    CHECK(Clip.x == Approx(1.0f));
    CHECK(Clip.y == Approx(1.0f));

    const plana::render::ViewShape Shape = Camera.ComputeViewShape();
    CHECK(Shape.HalfExtentAt(1.0f).y == Approx(Shape.HalfExtentAt(100.0f).y));
}

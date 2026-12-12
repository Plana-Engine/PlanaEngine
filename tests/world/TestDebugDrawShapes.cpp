// The wire shapes of world::DebugDrawBuffer: the lines really outline the shape they name.

#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>

#include "plana/world/DebugDrawBuffer.h"

using namespace plana;

TEST_CASE("A wire capsule's lines lie on the capsule and reach both round ends", "[world][debug_draw]") {
    const core::WorldPosition64 Center{5.0, 2.0, -3.0};
    constexpr f32 Radius = 0.35f;
    constexpr f32 CylinderHalfHeight = 0.55f;
    // Lying down: its up points along world -X.
    const core::Quat Rotation = glm::angleAxis(glm::radians(90.0f), core::Vec3{0.0f, 0.0f, 1.0f});
    world::DebugDrawBuffer Debug;
    Debug.AddWireCapsule(Center, Radius, CylinderHalfHeight, Rotation);

    f64 LowestX = 0.0;
    f64 HighestX = 0.0;
    f64 LargestSurfaceError = 0.0;
    for (const world::DebugLineCommand& Line : Debug.GetLines()) {
        for (const core::WorldPosition64& Point : {Line.Start, Line.End}) {
            const core::DVec3 Offset = Point.OffsetFrom(Center);
            LowestX = std::min(LowestX, Offset.x);
            HighestX = std::max(HighestX, Offset.x);
            const f64 AlongAxis =
                std::clamp(Offset.x, -static_cast<f64>(CylinderHalfHeight), static_cast<f64>(CylinderHalfHeight));
            const f64 Distance = glm::length(Offset - core::DVec3{AlongAxis, 0.0, 0.0});
            LargestSurfaceError = std::max(LargestSurfaceError, std::abs(Distance - static_cast<f64>(Radius)));
        }
    }
    CHECK(LargestSurfaceError < 1e-5);
    CHECK(LowestX == Catch::Approx(-0.9).margin(1e-5));
    CHECK(HighestX == Catch::Approx(0.9).margin(1e-5));
}

TEST_CASE("A debug arrow's head is behind its tip and as wide sideways as upward", "[world][debug_draw]") {
    const core::WorldPosition64 Start{1.0, 1.0, 1.0};
    for (const core::Vec3& Direction : {core::Axis::Forward, core::Axis::Right, core::Axis::Up}) {
        INFO("direction " << Direction.x << " " << Direction.y << " " << Direction.z);
        world::DebugDrawBuffer Debug;
        const core::WorldPosition64 End = Start.Translated(Direction * 2.0f);
        Debug.AddArrow(Start, End, 0.5f);
        // The shaft and four strokes from the tip.
        REQUIRE(Debug.GetLineCount() == 5u);
        for (const world::DebugLineCommand& Line : Debug.GetLines().subspan(1)) {
            const core::DVec3 FromTip = Line.End.OffsetFrom(End);
            const f64 Along = glm::dot(FromTip, core::DVec3{Direction});
            CHECK(Along == Catch::Approx(-0.5).margin(1e-5));
            CHECK(glm::length(FromTip - core::DVec3{Direction} * Along) == Catch::Approx(0.2).margin(1e-5));
        }
    }

    // No direction, no head.
    world::DebugDrawBuffer Point;
    Point.AddArrow(Start, Start, 0.5f);
    CHECK(Point.GetLineCount() == 1u);
}

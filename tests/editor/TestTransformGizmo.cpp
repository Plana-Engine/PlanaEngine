#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#if defined(PLANA_BUILD_EDITOR)
#include <optional>

#include "TestValueOf.h"
#include "TransformGizmo.h"
#include "ViewportView.h"
#include "plana/core/Math.h"
#include "plana/core/UiDrawList.h"

using namespace plana;
using Catch::Approx;

namespace {

// Looks at the origin from 10 m along +Z, so +X is right and +Y is up on screen, over 1000 pixels from (100, 50).
editor::ViewportView MakeView() {
    return {
        .Camera =
            render::CameraData{
                .WorldOrigin = core::WorldPosition64{0.0, 0.0, 10.0},
                .Forward = core::Axis::Forward,
                .AspectRatio = 1.0f,
            },
        .MinPixels = core::Vec2{100.0f, 50.0f},
        .SizePixels = core::Vec2{1000.0f, 1000.0f},
    };
}

constexpr core::Vec2 Center{600.0f, 550.0f};

editor::GizmoPose Drag(
    const editor::GizmoSettings& Settings,
    const editor::GizmoPose& Pose,
    editor::GizmoHandle Expected,
    core::Vec2 From,
    core::Vec2 To,
    const editor::GizmoSnap& Snap = {}
) {
    const editor::ViewportView View = MakeView();
    CHECK(editor::TransformGizmo::FindHandle(View, Pose, Settings, From) == Expected);
    editor::TransformGizmo Gizmo;
    Gizmo.BeginDrag(View, Pose, Settings, Expected, From);
    CHECK(Gizmo.TryGetDraggedHandle() == Expected);
    const std::optional<editor::GizmoPose> Moved = Gizmo.DragTo(View, To, Snap);
    REQUIRE(Moved.has_value());
    return Moved.value_or(Pose);
}

}  // namespace

TEST_CASE("A viewport ray through a point's pixel passes the point", "[editor][gizmo]") {
    const editor::ViewportView View = MakeView();
    const core::WorldPosition64 Point{1.5, -2.0, 3.0};
    const std::optional<core::Vec2> Pixels = View.ToPixels(Point);
    REQUIRE(Pixels.has_value());
    const core::Vec2 Drawn = Pixels.value_or(Center);
    CHECK(Drawn.x > Center.x);
    CHECK(Drawn.y > Center.y);
    const editor::WorldRay Ray = View.RayThrough(Drawn);
    const core::Vec3 Toward = glm::normalize(core::Vec3{Point.OffsetFrom(Ray.Origin)});
    CHECK(glm::dot(Toward, Ray.Direction) == Approx(1.0f));
    CHECK_FALSE(View.ToPixels(core::WorldPosition64{0.0, 0.0, 11.0}).has_value());
}

TEST_CASE("Gizmo move handles keep to their axis or plane and snap", "[editor][gizmo]") {
    const f32 MetersPerPixel = MakeView().MetersPerPixelAt({});
    const editor::GizmoSettings Move{};

    const editor::GizmoPose AlongX =
        Drag(Move, {}, editor::GizmoHandle::AxisX, Center + core::Vec2{60, 0}, Center + core::Vec2{160, -40});
    CHECK(AlongX.Position.X == Approx(100.0f * MetersPerPixel).epsilon(1e-2));
    CHECK(AlongX.Position.Y == 0.0);
    CHECK(AlongX.Position.Z == 0.0);

    const editor::GizmoPose Snapped = Drag(
        Move,
        {},
        editor::GizmoHandle::AxisY,
        Center - core::Vec2{0, 60},
        Center - core::Vec2{0, 60.0f + (1.1f / MetersPerPixel)},
        {.MoveM = 0.5f}
    );
    CHECK(Snapped.Position.Y == Approx(1.0));

    const editor::GizmoPose OnPlane =
        Drag(Move, {}, editor::GizmoHandle::PlaneZ, Center + core::Vec2{35, -35}, Center + core::Vec2{85, 65});
    CHECK(OnPlane.Position.X == Approx(50.0f * MetersPerPixel).epsilon(1e-3));
    CHECK(OnPlane.Position.Y == Approx(-100.0f * MetersPerPixel).epsilon(1e-3));
    CHECK(OnPlane.Position.Z == 0.0);

    const editor::GizmoPose Turned{.Rotation = glm::angleAxis(glm::half_pi<f32>(), core::Vec3{0.0f, 0.0f, 1.0f})};
    const editor::GizmoPose Local = Drag(
        {.LocalAxes = true},
        Turned,
        editor::GizmoHandle::AxisX,
        Center - core::Vec2{0, 60},
        Center - core::Vec2{0, 160}
    );
    CHECK(Local.Position.Y == Approx(100.0f * MetersPerPixel).epsilon(1e-3));
}

TEST_CASE("Gizmo rotation follows the ring and scale its axis", "[editor][gizmo]") {
    const editor::GizmoSettings Rotate{.Mode = editor::GizmoMode::Rotate};
    // Between the other two rings, so only the ring around Z is under the pointer; the drag leaves it straight along
    // its edge.
    const core::Vec2 OnRing = Center + (core::Vec2{1.0f, -1.0f} * (90.0f / glm::root_two<f32>()));
    const core::Vec2 Along = core::Vec2{-1.0f, -1.0f} * (90.0f / glm::root_two<f32>());
    const editor::GizmoPose Turned = Drag(Rotate, {}, editor::GizmoHandle::AxisZ, OnRing, OnRing + Along);
    CHECK(glm::degrees(glm::angle(Turned.Rotation)) == Approx(45.0f).epsilon(1e-3));
    CHECK(glm::axis(Turned.Rotation).z == Approx(1.0f).epsilon(1e-3));
    const editor::GizmoPose Snapped =
        Drag(Rotate, {}, editor::GizmoHandle::AxisZ, OnRing, OnRing + Along, {.Rotate = core::Degrees{15.0f}});
    CHECK(glm::degrees(glm::angle(Snapped.Rotation)) == Approx(45.0f).epsilon(1e-3));

    const editor::GizmoSettings Scale{.Mode = editor::GizmoMode::Scale};
    const editor::GizmoPose Start{.Scale = core::Vec3{2.0f, 3.0f, 4.0f}};
    const editor::GizmoPose Wide =
        Drag(Scale, Start, editor::GizmoHandle::AxisX, Center + core::Vec2{60, 0}, Center + core::Vec2{105, 0});
    CHECK(Wide.Scale.x == Approx(3.0f).epsilon(1e-3));
    CHECK(Wide.Scale.y == 3.0f);
    const editor::GizmoPose Smallest =
        Drag(Scale, Start, editor::GizmoHandle::Center, Center, Center + core::Vec2{-900, 900}, {.Scale = 0.1f});
    CHECK(Smallest.Scale.y == Approx(0.3f).epsilon(1e-3));
}

TEST_CASE("The gizmo draws inside the view and nothing for an entity behind the camera", "[editor][gizmo]") {
    core::UiDrawList Drawn;
    const editor::GizmoPose Behind{.Position = core::WorldPosition64{0.0, 0.0, 20.0}};
    editor::TransformGizmo::Draw(Drawn, MakeView(), Behind, {}, std::nullopt);
    CHECK(Drawn.IsEmpty());
    CHECK_FALSE(editor::TransformGizmo::FindHandle(MakeView(), Behind, {}, Center).has_value());

    for (const editor::GizmoMode Mode :
         {editor::GizmoMode::Move, editor::GizmoMode::Rotate, editor::GizmoMode::Scale}) {
        Drawn.Clear();
        editor::TransformGizmo::Draw(Drawn, MakeView(), {}, {.Mode = Mode}, std::nullopt);
        REQUIRE(Drawn.Commands.size() == 1u);
        CHECK(Drawn.Commands[0].IndexCount == Drawn.Indices.size());
        CHECK(Drawn.Commands[0].Scissor.X == 100);
        CHECK(Drawn.Commands[0].Scissor.Width == 1000u);
        for (const core::UiVertex& Vertex : Drawn.Vertices) {
            CHECK(glm::distance(Vertex.Position, Center) < 120.0f);
        }
    }
}
#endif

TEST_CASE("A gizmo ring turns with a pointer that goes around it, over the top and more than once", "[editor][gizmo]") {
    const editor::GizmoSettings Rotate{.Mode = editor::GizmoMode::Rotate};
    const editor::ViewportView View = MakeView();
    const auto OnRing = [](f32 Degrees) {
        const f32 Angle = glm::radians(Degrees);
        return Center + (core::Vec2{std::cos(Angle), -std::sin(Angle)} * 90.0f);
    };
    editor::TransformGizmo Gizmo;
    Gizmo.BeginDrag(View, {}, Rotate, editor::GizmoHandle::AxisZ, OnRing(45.0f));
    for (u32 Step = 1; Step <= 45u; ++Step) {
        const f32 Turned = static_cast<f32>(Step) * 10.0f;
        INFO(Turned);
        const editor::GizmoPose Pose = test::ValueOf(Gizmo.DragTo(View, OnRing(45.0f + Turned), {}));
        const core::Quat Wanted = glm::angleAxis(glm::radians(Turned), core::Vec3{0.0f, 0.0f, 1.0f});
        CHECK(std::abs(glm::dot(Pose.Rotation, Wanted)) > 0.9999f);
    }
}

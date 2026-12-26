// Picking entities, putting one under another and seeing where the selected ones are.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#if defined(PLANA_BUILD_EDITOR)
#include <algorithm>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "PrefabYard.h"
#include "TestGpu.h"
#include "TestValueOf.h"
#include "YardShell.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Uuid.h"
#include "plana/gameplay/Player.h"
#include "plana/platform/InputFrame.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/World.h"

using namespace plana;
using Catch::Approx;
using test::PrefabYard;
using test::YardShell;

namespace {

[[nodiscard]] core::Json MakeEntity(const std::string& Uuid, std::string_view Name, core::Json Components) {
    return {{"uuid", Uuid}, {"name", Name}, {"components", std::move(Components)}};
}
[[nodiscard]] core::Json MakePlace(f64 X, f64 Y, f64 Z) {
    return {{"position", {X, Y, Z}}};
}
[[nodiscard]] core::Json MakeScene(core::Json Entities) {
    return {{"schema_version", 5}, {"scene_name", "yard"}, {"entities", std::move(Entities)}};
}

constexpr const char* FirstUuid = "018f3a10-0000-4000-8000-0000000000a1";
constexpr const char* SecondUuid = "018f3a10-0000-4000-8000-0000000000a2";
constexpr const char* ThirdUuid = "018f3a10-0000-4000-8000-0000000000a3";
constexpr const char* FourthUuid = "018f3a10-0000-4000-8000-0000000000a4";
constexpr const char* FifthUuid = "018f3a10-0000-4000-8000-0000000000a5";

}  // namespace

TEST_CASE("plana::editor a Shift range in a filtered Outliner takes only the matching rows", "[editor][selection]") {
    const auto Under = [](const char* Parent) {
        return core::Json{{"Transform", core::Json::MakeObject()}, {"ChildOf", {{"parent", Parent}}}};
    };
    const core::Json Root{{"Transform", core::Json::MakeObject()}};
    YardShell Test(MakeScene({
        MakeEntity(FirstUuid, "group_a", Root),
        MakeEntity(SecondUuid, "lamp_a", Under(FirstUuid)),
        MakeEntity(ThirdUuid, "group_b", Root),
        MakeEntity(FourthUuid, "lamp_b", Under(ThirdUuid)),
        MakeEntity(FifthUuid, "wall_b", Under(ThirdUuid)),
    }));
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor selection test");
    }
    Test.Click(Test.MiddleOf("outliner_search"));
    Test.Type("lamp");

    // The rows are group_a, lamp_a, group_b, lamp_b: the groups only show where the lamps are.
    Test.Click(Test.OutlinerRow(1));
    REQUIRE(Test.IsSelected(SecondUuid));
    Test.Click(Test.OutlinerRow(3), {platform::KeyCode::LeftShift});
    CHECK(Test.IsSelected(SecondUuid));
    CHECK(Test.IsSelected(FourthUuid));
    CHECK_FALSE(Test.IsSelected(ThirdUuid));
    CHECK(Test.Session.GetSelectedEntities().size() == 2u);
}

TEST_CASE("plana::editor the Outliner lists what the game made only while it plays", "[editor][selection]") {
    YardShell Test(
        MakeScene(core::Json::MakeArray({MakeEntity(FirstUuid, "crate", {{"Transform", core::Json::MakeObject()}})}))
    );
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor selection test");
    }
    const world::World& World = Test.Yard.GetWorld();
    const world::EntityId Player = World.Find<gameplay::PlayerComponent>();
    REQUIRE(Player.IsValid());
    const std::string PlayerUuid = World.GetUuid(Player).ToString();
    Test.Click(Test.OutlinerRow(1));
    CHECK_FALSE(Test.IsSelected(PlayerUuid));
    Test.Yard.PlayAndPause(3);
    Test.Click(Test.OutlinerRow(1));
    CHECK(Test.IsSelected(PlayerUuid));
}

TEST_CASE("plana::editor an Outliner row dropped on another goes under it and stays in place", "[editor][selection]") {
    YardShell Test(MakeScene({
        MakeEntity(FirstUuid, "shelf", {{"Transform", MakePlace(10.0, 0.0, 0.0)}}),
        MakeEntity(SecondUuid, "cup", {{"Transform", MakePlace(1.0, 2.0, 3.0)}}),
    }));
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor selection test");
    }
    const world::World& World = Test.Yard.GetWorld();
    const world::EntityId Cup = Test.Yard.Find(SecondUuid);

    Test.Drag(Test.OutlinerRow(1), Test.OutlinerRow(0));
    REQUIRE(World.Has<world::ChildOfComponent>(Cup));
    CHECK(World.Get<world::ChildOfComponent>(Cup).Parent.Id.ToString() == FirstUuid);
    CHECK(World.Get<world::TransformComponent>(Cup).Position.X == Approx(-9.0));
    CHECK(Test.PlaceOf(Cup).X == Approx(1.0));

    // A parent cannot go under its own child.
    Test.Drag(Test.OutlinerRow(0), Test.OutlinerRow(1));
    CHECK_FALSE(World.Has<world::ChildOfComponent>(Test.Yard.Find(FirstUuid)));

    // Dropped below the last row, it is on its own again.
    Test.Drag(Test.OutlinerRow(1), Test.OutlinerRow(5));
    CHECK_FALSE(World.Has<world::ChildOfComponent>(Cup));
    CHECK(Test.PlaceOf(Cup).X == Approx(1.0));

    Test.Yard.Undo();
    CHECK(World.Has<world::ChildOfComponent>(Cup));
    Test.Yard.Undo();
    CHECK_FALSE(World.Has<world::ChildOfComponent>(Cup));
    CHECK(Test.PlaceOf(Cup).X == Approx(1.0));
}

TEST_CASE("plana::editor Ctrl click adds and drops parts once a part is picked", "[editor][selection]") {
    core::Json Lamp = PrefabYard::MakeLamp();
    Lamp["entities"][1]["components"]["Mesh"] = {{"mesh_asset_path", "engine://primitives/box"}};
    Lamp["entities"][1]["components"]["Transform"]["position"] = {-0.8, -1.5, 0.0};
    YardShell Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor selection test");
    }
    Test.Yard.Write(PrefabYard::LampPath, Lamp);
    REQUIRE(Test.Session.LoadScene(PrefabYard::YardPath));
    Test.Yard.GetEngine().FocusViewerCamera({3.0, 1.0, 0.0}, 3.0f);
    Test.Step(3);
    const world::EntityId Root = Test.Yard.Find(PrefabYard::FirstLampUuid);
    const world::EntityId Bulb = Test.Yard.Find(Test.Yard.GetBulb(PrefabYard::FirstLampUuid));

    Test.Click(Test.PixelsOf(Bulb));
    REQUIRE(Test.Session.GetSelectedEntity() == Root);
    Test.Click(Test.PixelsOf(Bulb));
    REQUIRE(Test.Session.GetSelectedEntity() == Bulb);
    Test.Click(Test.PixelsOf(Root), {platform::KeyCode::LeftControl});
    CHECK(Test.Session.GetSelectedEntities().size() == 2u);
    CHECK(Test.Session.GetSelectedEntity() == Root);

    Test.Session.SelectEntity({});
    Test.Step(1);
    Test.Click(Test.PixelsOf(Bulb));
    Test.Click(Test.PixelsOf(Bulb));
    REQUIRE(Test.Session.GetSelectedEntity() == Bulb);
    // On the box, beside the gizmo at its middle.
    Test.Click(Test.PixelsOf(Bulb, {0.4, -0.4, 0.5}), {platform::KeyCode::LeftControl});
    CHECK(Test.Session.GetSelectedEntities().empty());
}

TEST_CASE("plana::editor a selected entity is marked and focused with what is under it", "[editor][selection]") {
    YardShell Test(MakeScene({
        MakeEntity(FirstUuid, "group", {{"Transform", MakePlace(10.0, 0.0, 0.0)}}),
        MakeEntity(
            SecondUuid,
            "crate",
            {{"Transform", MakePlace(0.0, 0.0, 20.0)},
             {"Mesh", {{"mesh_asset_path", "engine://primitives/box"}}},
             {"ChildOf", {{"parent", FirstUuid}}}}
        ),
        MakeEntity(ThirdUuid, "holder", {{"Transform", MakePlace(-10.0, 0.0, 0.0)}}),
        MakeEntity(
            FourthUuid,
            "light",
            {{"Transform", MakePlace(0.0, 2.0, 0.0)},
             {"PointLight", core::Json::MakeObject()},
             {"ChildOf", {{"parent", ThirdUuid}}}}
        ),
    }));
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor selection test");
    }
    // Runs after the Editor's own, which marks the selected ones.
    std::vector<world::DebugLineCommand> Marks;
    Test.Yard.GetEngine().RegisterFrameHook(runtime::FrameHookPoint::BeforeTicks, [&](const runtime::FrameContext&) {
        const std::span<const world::DebugLineCommand> Lines = Test.Yard.GetWorld().GetDebugDraw().GetLines();
        Marks.assign(Lines.begin(), Lines.end());
    });

    Test.Session.SelectEntity(Test.Yard.Find(FourthUuid));
    Test.Step(2);
    REQUIRE_FALSE(Marks.empty());
    CHECK(std::ranges::all_of(Marks, [](const world::DebugLineCommand& Line) {
        return glm::length(Line.Start.OffsetFrom({-10.0, 2.0, 0.0})) < 1.0;
    }));

    // The crate under the group is outlined instead.
    const world::EntityId Group = Test.Yard.Find(FirstUuid);
    Test.Session.SelectEntity(Group);
    Test.Step(2);
    CHECK(Marks.empty());

    Test.Session.FocusViewport();
    Test.Press(platform::KeyCode::KeyF);
    Test.Step(1);
    CHECK(glm::length(Test.PixelsOf(Test.Yard.Find(SecondUuid)) - Test.MiddleOf("viewport_image")) < 5.0f);
}
#endif

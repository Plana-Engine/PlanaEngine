// What a person does with one row of a list: its right-click menu, and a field's way back to its prefab.

#include <catch2/catch_test_macros.hpp>

#if defined(PLANA_BUILD_EDITOR)
#include <string>
#include <string_view>
#include <vector>

#include "EntityRows.h"
#include "PrefabYard.h"
#include "TestGpu.h"
#include "YardShell.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/platform/InputFrame.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/ComponentPool.h"
#include "plana/world/Prefab.h"
#include "plana/world/World.h"

using namespace plana;

TEST_CASE("A field of a prefab instance goes back to the prefab's value", "[editor][fields][prefab]") {
    test::PrefabYard Yard;
    REQUIRE(Yard.Open().has_value());
    const world::World& World = Yard.GetWorld();
    const world::EntityId Lamp = Yard.Find(test::PrefabYard::FirstLampUuid);
    const world::EntityId Post = Yard.Find(test::PrefabYard::PostUuid);
    const std::vector<world::EntityId> Parts = World.CollectWithDescendants(std::vector{Lamp});
    REQUIRE(Parts.size() == 2u);
    const world::EntityId Bulb = Parts[0] == Lamp ? Parts[1] : Parts[0];

    const world::IComponentPool* const Transforms = World.FindPoolByName("Transform");
    const world::IComponentPool* const Links = World.FindPoolByName("ChildOf");
    REQUIRE(Transforms != nullptr);
    REQUIRE(Links != nullptr);
    CHECK(
        editor::ReadStartValues(World, Bulb, *Transforms)["position"] == core::Json::MakeArray({0.0, 1.0, 0.0})
    );
    CHECK(
        editor::ReadStartValues(World, Post, *Transforms)["position"] == core::Json::MakeArray({0.0, 0.0, 0.0})
    );
    // A link inside the prefab means the entity of this instance.
    CHECK(
        editor::ReadStartValues(World, Bulb, *Links)["parent"] ==
        core::Json(std::string(test::PrefabYard::FirstLampUuid))
    );
}

TEST_CASE("plana::editor A right click on an Outliner row picks it and opens its menu", "[editor][menus]") {
    test::YardShell Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("Editor");
    }
    CHECK_FALSE(Test.Session.FindShellNode("selected_menu_popup").has_value());
    const core::Vec2 Row = Test.OutlinerRow(0);
    for (const bool Down : {true, false}) {
        platform::InputFrame Frame{};
        Frame.PointerPosition = Row;
        Frame.SetKeyDown(platform::KeyCode::MouseRight, Down);
        Frame.RecordKeyEvent(platform::KeyCode::MouseRight, Down);
        Test.Yard.GetEngine().GetPlatform().InjectInput(Frame);
        Test.Step(2);
    }
    CHECK(Test.Session.GetSelectedEntities().size() == 1u);
    CHECK(Test.Session.FindShellNode("selected_menu_popup").has_value());
}

#endif

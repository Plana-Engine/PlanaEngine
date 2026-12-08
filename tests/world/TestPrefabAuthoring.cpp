#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <string>

#include "plana/core/Json.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/World.h"

// "Save as prefab": the prefab file content built from a live entity and its children.

namespace {

using Catch::Matchers::ContainsSubstring;

struct Tower {
    plana::world::World Target;
    plana::world::EntityId Root;
    plana::world::EntityId Lens;

    Tower() {
        plana::runtime::Runtime::RegisterEngineComponents(Target);
        Root = Target.Spawn("Tower");
        Target.AddOrReplace<plana::world::TransformComponent>(Root).Position =
            plana::core::WorldPosition64{5.0, 0.0, 0.0};
        Lens = Target.Spawn("Lens");
        Target.AddOrReplace<plana::world::TransformComponent>(Lens).Position =
            plana::core::WorldPosition64{0.0, 3.0, 0.0};
        Target.AddOrReplace<plana::world::ChildOfComponent>(Lens).Parent = Target.MakeRef(Root);
        // The lens keeps the tower in focus: a link inside the selection.
        Target.AddOrReplace<plana::world::DepthOfFieldComponent>(Lens).FocusTarget = Target.MakeRef(Root);
    }
};

}  // namespace

TEST_CASE("Save as prefab writes the selection with new uuids and links inside it", "[world][prefab]") {
    Tower Scene;
    plana::core::Json Prefab;
    std::string Error;
    REQUIRE(plana::world::BuildPrefabFromEntities(Scene.Target, Scene.Root, Prefab, Error));
    REQUIRE(Prefab["entities"].Size() == 2u);
    const plana::core::Json& RootEntry = Prefab["entities"][0];
    const plana::core::Json& LensEntry = Prefab["entities"][1];
    CHECK(RootEntry["name"] == "Tower");
    CHECK(RootEntry["uuid"] != Scene.Target.GetUuid(Scene.Root).ToString());
    // The root's placement belongs to each instance.
    CHECK(RootEntry["components"]["Transform"].IsEmpty());
    CHECK_FALSE(RootEntry["components"].Contains("ChildOf"));
    CHECK(LensEntry["components"]["ChildOf"]["parent"] == RootEntry["uuid"]);
    CHECK(LensEntry["components"]["DepthOfField"]["focus_target"] == RootEntry["uuid"]);
    CHECK(LensEntry["components"]["Transform"]["position"][1] == 3.0);
}

TEST_CASE("Save as prefab refuses links out of the selection", "[world][prefab]") {
    Tower Scene;
    const plana::world::EntityId Outside = Scene.Target.Spawn("Beacon");
    Scene.Target.AddOrReplace<plana::world::DepthOfFieldComponent>(Scene.Lens).FocusTarget =
        Scene.Target.MakeRef(Outside);
    plana::core::Json Prefab;
    std::string Error;
    CHECK_FALSE(plana::world::BuildPrefabFromEntities(Scene.Target, Scene.Root, Prefab, Error));
    CHECK_THAT(Error, ContainsSubstring("outside the selection"));
    CHECK_FALSE(plana::world::BuildPrefabFromEntities(Scene.Target, plana::world::EntityId{}, Prefab, Error));
}

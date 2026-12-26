#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <cctype>
#include <string>

#include "TestValueOf.h"
#include "plana/core/Json.h"
#include "plana/core/Types.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/World.h"

namespace {

using Catch::Matchers::ContainsSubstring;

struct Tower {
    plana::world::World Target;
    plana::world::EntityId Root;
    plana::world::EntityId Lens;

    Tower() {
        plana::runtime::Runtime::RegisterEngineComponents(Target);
        Root = Target.Spawn("Tower");
        Target.AddOrReplace<plana::world::TransformComponent>(
            Root,
            plana::world::TransformComponent{.Position = plana::core::WorldPosition64{5.0, 0.0, 0.0}}
        );
        Lens = Target.Spawn("Lens");
        Target.AddOrReplace<plana::world::TransformComponent>(
            Lens,
            plana::world::TransformComponent{.Position = plana::core::WorldPosition64{0.0, 3.0, 0.0}}
        );
        Target.AddOrReplace<plana::world::ChildOfComponent>(
            Lens,
            plana::world::ChildOfComponent{.Parent = Target.MakeRef(Root)}
        );
        Target.AddOrReplace<plana::world::DepthOfFieldComponent>(Lens).FocusTarget = Target.MakeRef(Root);
    }
};

}  // namespace

TEST_CASE("Save as prefab writes the selection with new uuids and links inside it", "[world][prefab]") {
    Tower Scene;
    const plana::core::Result<plana::core::Json> Built =
        plana::world::BuildPrefabFromEntities(Scene.Target, Scene.Root);
    REQUIRE(Built);
    const plana::core::Json& Prefab = *Built;
    REQUIRE(Prefab["entities"].Size() == 2u);
    const plana::core::Json& RootEntry = Prefab["entities"][0];
    const plana::core::Json& LensEntry = Prefab["entities"][1];
    CHECK(RootEntry["name"] == "Tower");
    CHECK(RootEntry["uuid"] != Scene.Target.GetUuid(Scene.Root).ToString());
    CHECK(RootEntry["components"]["Transform"].IsEmpty());
    CHECK_FALSE(RootEntry["components"].Contains("ChildOf"));
    CHECK(LensEntry["components"]["ChildOf"]["parent"] == RootEntry["uuid"]);
    CHECK(LensEntry["components"]["DepthOfField"]["focus_target"] == RootEntry["uuid"]);
    CHECK(LensEntry["components"]["Transform"]["position"][1] == 3.0);
}

TEST_CASE("Save as prefab keeps the size and direction of its root, and not its place", "[world][prefab]") {
    Tower Scene;
    Scene.Target.AddOrReplace<plana::world::TransformComponent>(
        Scene.Root,
        plana::world::TransformComponent{
            .Position = plana::core::WorldPosition64{5.0, 0.0, 0.0},
            .Scale = {2.0f, 3.0f, 2.0f},
        }
    );
    const plana::core::Json Prefab =
        plana::test::ValueOf(plana::world::BuildPrefabFromEntities(Scene.Target, Scene.Root));
    const plana::core::Json& Transform = Prefab["entities"][0]["components"]["Transform"];
    CHECK(Transform["scale"] == plana::core::Json::MakeArray({2.0, 3.0, 2.0}));
    CHECK_FALSE(Transform.Contains("position"));
}

TEST_CASE("Save as prefab refuses links out of the selection", "[world][prefab]") {
    Tower Scene;
    const plana::world::EntityId Outside = Scene.Target.Spawn("Beacon");
    Scene.Target.AddOrReplace<plana::world::DepthOfFieldComponent>(Scene.Lens).FocusTarget =
        Scene.Target.MakeRef(Outside);
    const plana::core::Result<plana::core::Json> Outward =
        plana::world::BuildPrefabFromEntities(Scene.Target, Scene.Root);
    REQUIRE_FALSE(Outward);
    CHECK(Outward.error().Code == plana::core::ErrorCode::InvalidData);
    CHECK_THAT(Outward.error().Message, ContainsSubstring("outside the selection"));
    const plana::core::Result<plana::core::Json> Gone =
        plana::world::BuildPrefabFromEntities(Scene.Target, plana::world::EntityId{});
    REQUIRE_FALSE(Gone);
    CHECK(Gone.error().Code == plana::core::ErrorCode::NotFound);
}

TEST_CASE("Pasting takes a copy whose UUIDs are in upper case, links included", "[world][prefab]") {
    Tower Scene;
    const std::string RootUuid = Scene.Target.GetUuid(Scene.Root).ToString();
    std::string Upper = RootUuid;
    for (char& Letter : Upper) {
        Letter = static_cast<char>(std::toupper(static_cast<plana::u8>(Letter)));
    }
    REQUIRE(Upper != RootUuid);
    const plana::core::Json Copied{
        {"entities",
         plana::core::Json::MakeArray(
             {{{"uuid", Upper}, {"name", "Tower"}, {"root", true}, {"components", plana::core::Json::MakeObject()}},
              {{"uuid", Scene.Target.GetUuid(Scene.Lens).ToString()},
               {"name", "Lens"},
               {"root", false},
               {"components", {{"Transform", plana::core::Json::MakeObject()}, {"ChildOf", {{"parent", Upper}}}}}}}
         )}
    };
    const plana::core::Result<plana::world::EntityCopies> Pasted =
        plana::world::PasteEntities(Scene.Target, Copied, plana::world::EntityId{});
    REQUIRE(Pasted);
    REQUIRE(Pasted->All.size() == 2u);
    REQUIRE(Pasted->Roots.size() == 1u);
    CHECK(Pasted->Roots[0] != Scene.Root);
    const auto* const ChildOf = Scene.Target.TryGet<plana::world::ChildOfComponent>(Pasted->All[1]);
    REQUIRE(ChildOf != nullptr);
    CHECK(ChildOf->Parent.Id == Scene.Target.GetUuid(Pasted->Roots[0]));
}

TEST_CASE("Pasting refuses a copy that names one entity twice and adds nothing", "[world][prefab]") {
    Tower Scene;
    const plana::usize Before = Scene.Target.GetAliveEntitiesSorted().size();
    const plana::core::Json Entry{
        {"uuid", Scene.Target.GetUuid(Scene.Root).ToString()},
        {"name", "Tower"},
        {"root", true},
        {"components", plana::core::Json::MakeObject()}
    };
    const plana::core::Result<plana::world::EntityCopies> Pasted = plana::world::PasteEntities(
        Scene.Target,
        {{"entities", plana::core::Json::MakeArray({Entry, Entry})}},
        plana::world::EntityId{}
    );
    REQUIRE_FALSE(Pasted);
    CHECK_THAT(Pasted.error().Message, ContainsSubstring("copied twice"));
    CHECK(Scene.Target.GetAliveEntitiesSorted().size() == Before);
}

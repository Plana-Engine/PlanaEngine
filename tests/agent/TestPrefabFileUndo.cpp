// Undo and redo of the steps that wrote or changed a prefab file, and what a prefab change does to a scene that uses
// it.

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <string>
#include <string_view>

#include "PrefabYard.h"
#include "TestRuntimeConfig.h"
#include "TestValueOf.h"
#include "plana/agent/EditSource.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/agent/UndoStack.h"
#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

using Yard = test::PrefabYard;

constexpr std::string_view PostPrefabPath = "game://prefabs/post.prefab.json";

void MakePostPrefab(Yard& Game) {
    Game.Do("prefab_create", {{"uuid", Yard::PostUuid}, {"path", PostPrefabPath}});
    REQUIRE(std::filesystem::exists(Game.FileOf(PostPrefabPath)));
}

void CheckReopens(Yard& Game) {
    const core::Result<void> Opened = Game.Reopen();
    INFO("reopen: " << test::WhyFailed(Opened));
    REQUIRE(Opened.has_value());
    CHECK(Game.Find(Yard::PostUuid).IsValid());
}

}  // namespace

TEST_CASE("Undo of a prefab file step leaves the other instances linked to their prefab", "[agent][prefab][undo]") {
    Yard Game;
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-prefab-undo");
    Config.EnableHotReload = true;
    REQUIRE(Game.Open(Config));
    REQUIRE(Game.GetEngine().PollHotReload() == 0u);  // watches the prefab from now on
    MakePostPrefab(Game);
    Game.Do("edit_undo");

    SECTION("a part still belongs to its instance") {
        const world::EntityId Bulb = Game.Find(Game.GetBulb(Yard::FirstLampUuid));
        CHECK(world::IsPrefabInstanceMember(Game.GetWorld(), Bulb));
    }
    SECTION("a save of the prefab elsewhere still reaches the instances") {
        core::Json Raised = Yard::MakeLamp();
        Raised["entities"][1u]["components"]["Transform"]["position"] = {5.0, 1.0, 0.0};
        Game.Write(Yard::LampPath, Raised);
        CHECK(Game.GetEngine().PollHotReload() == 1u);
        CHECK(Game.GetX(Game.GetBulb(Yard::FirstLampUuid)) == 5.0);
    }
    SECTION("a duplicate has its parts once after a save") {
        const std::string Copy = Game.Make("entity_duplicate", {{"uuid", Yard::FirstLampUuid}});
        Game.Do("scene_save");
        CheckReopens(Game);
        CHECK(Game.CountBulbs(Copy) == 1u);
    }
}

TEST_CASE("A made prefab with parts can be undone, saved, redone and saved", "[agent][prefab][undo][reopen]") {
    Yard Game;
    REQUIRE(Game.Open());
    Game.Do("entity_spawn", {{"name", "Flag"}, {"components", {{"ChildOf", {{"parent", Yard::PostUuid}}}}}});
    MakePostPrefab(Game);
    Game.Do("edit_undo");
    Game.Do("scene_save");
    Game.Do("edit_redo");
    Game.Do("scene_save");
    CheckReopens(Game);
    CHECK(Game.ListChildrenNamed(Yard::PostUuid, "Flag").size() == 1u);
}

#include <catch2/catch_test_macros.hpp>
#include <string>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Uuid.h"
#include "plana/world/Components.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

[[nodiscard]] core::Json MakeStatueScene(const core::Uuid& StatueUuid) {
    return core::Json{
        {"schema_version", 5},
        {"entities",
         {
             {{"uuid", StatueUuid.ToString()},
              {"name", "Statue"},
              {"components", {{"Transform", core::Json::MakeObject()}}}},
         }},
    };
}

}  // namespace

TEST_CASE("An entity replaced under its own uuid and then removed leaves the scene file", "[world][scene]") {
    const core::Uuid StatueUuid = core::Uuid::NewRandom();
    world::World World;

    world::SceneEditSet Edits;
    const world::EntityId Original = World.SpawnWithUuid("Statue", StatueUuid);
    Edits.RecordDestroyed(World, Original);
    World.Despawn(Original);
    const world::EntityId Replacement = World.SpawnWithUuid("Statue", StatueUuid);
    World.AddOrReplace<world::TransformComponent>(Replacement);
    Edits.RecordSpawn(World, Replacement);

    SECTION("removed: the file entry goes") {
        Edits.RecordDestroyed(World, Replacement);
        core::Json Scene = MakeStatueScene(StatueUuid);
        const std::vector<core::Uuid> Skipped = Edits.ApplyTo(Scene);
        CHECK(Scene["entities"].Size() == 0u);
        CHECK(Skipped.empty());
    }
    SECTION("kept: the file entry is the replacement") {
        core::Json Scene = MakeStatueScene(StatueUuid);
        const std::vector<core::Uuid> Skipped = Edits.ApplyTo(Scene);
        REQUIRE(Scene["entities"].Size() == 1u);
        CHECK(Scene["entities"][0]["uuid"] == StatueUuid.ToString());
    }
}

TEST_CASE("An entity spawned and removed before a save never reaches the scene file", "[world][scene]") {
    world::World World;
    world::SceneEditSet Edits;
    const world::EntityId Brief = World.Spawn("Brief");
    World.AddOrReplace<world::TransformComponent>(Brief);
    Edits.RecordSpawn(World, Brief);
    Edits.RecordDestroyed(World, Brief);

    core::Json Scene = MakeStatueScene(core::Uuid::NewRandom());
    const std::vector<core::Uuid> Skipped = Edits.ApplyTo(Scene);
    CHECK(Scene["entities"].Size() == 1u);
    CHECK(Edits.Inspect()["entities"].Size() == 0u);
}

TEST_CASE("A component removed and added back is saved whole, without the file's old values", "[world][scene]") {
    const core::Uuid StatueUuid = core::Uuid::NewRandom();
    core::Json Scene = MakeStatueScene(StatueUuid);
    Scene["entities"][0]["components"]["Transform"]["position"] = core::Json::MakeArray({5.0, 0.0, 0.0});

    world::World World;
    const world::EntityId Statue = World.SpawnWithUuid("Statue", StatueUuid);
    World.AddOrReplace<world::TransformComponent>(Statue, world::TransformComponent{.Position = {5.0, 0.0, 0.0}});
    world::SceneEditSet Edits;
    World.Remove<world::TransformComponent>(Statue);
    Edits.RecordComponentRemoved(World, Statue, "Transform");
    World.AddOrReplace<world::TransformComponent>(Statue, world::TransformComponent{.Scale = {2.0f, 2.0f, 2.0f}});
    const std::vector<std::string> Fields{"scale"};
    Edits.RecordFields(World, Statue, "Transform", Fields);

    const std::vector<core::Uuid> Skipped = Edits.ApplyTo(Scene);
    const core::Json& Saved = Scene["entities"][0]["components"]["Transform"];
    const core::Json Live = World.SerializeEntity(Statue, core::FieldFilter::Saved)["components"]["Transform"];
    CHECK(Saved["position"] == Live["position"]);
    CHECK(Saved["position"] != core::Json::MakeArray({5.0, 0.0, 0.0}));
    CHECK(Saved["scale"] == Live["scale"]);
}

TEST_CASE("A component removed from a prefab instance spawned before the save is kept as a removal", "[world][scene]") {
    world::World World;
    world::SceneEditSet Edits;
    const world::EntityId Root = World.Spawn("Lamp");
    World.AddOrReplace<world::TransformComponent>(Root);
    World.AddOrReplace<world::PrefabComponent>(Root).Path = core::PrefabPath("game://prefabs/lamp.prefab.json");
    Edits.RecordSpawn(World, Root);
    Edits.RecordComponentRemoved(World, Root, "DepthOfField");
    CHECK(Edits.GetEntityEdits().at(World.GetUuid(Root)).RemovedComponents.contains("DepthOfField"));
}

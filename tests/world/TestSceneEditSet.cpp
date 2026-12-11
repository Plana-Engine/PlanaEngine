#include <catch2/catch_test_macros.hpp>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Uuid.h"
#include "plana/world/Components.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

// A scene file with one entity, Statue.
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

    // prefab_create replaces the entity with a prefab instance that keeps its uuid; the instance is then removed.
    world::SceneEditSet Edits;
    Edits.RecordDestroyed(StatueUuid);
    const world::EntityId Replacement = World.SpawnWithUuid("Statue", StatueUuid);
    World.AddOrReplace<world::TransformComponent>(Replacement);
    Edits.RecordSpawn(World, Replacement);

    SECTION("removed: the file entry goes") {
        Edits.RecordDestroyed(StatueUuid);
        core::Json Scene = MakeStatueScene(StatueUuid);
        std::vector<core::Uuid> Skipped;
        Edits.ApplyTo(Scene, Skipped);
        CHECK(Scene["entities"].Size() == 0u);
        CHECK(Skipped.empty());
    }
    SECTION("kept: the file entry is the replacement") {
        core::Json Scene = MakeStatueScene(StatueUuid);
        std::vector<core::Uuid> Skipped;
        Edits.ApplyTo(Scene, Skipped);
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
    Edits.RecordDestroyed(World.GetUuid(Brief));

    core::Json Scene = MakeStatueScene(core::Uuid::NewRandom());
    std::vector<core::Uuid> Skipped;
    Edits.ApplyTo(Scene, Skipped);
    CHECK(Scene["entities"].Size() == 1u);
    CHECK(Edits.Inspect()["entities"].Size() == 0u);
}

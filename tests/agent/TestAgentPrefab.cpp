#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <string>

#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/core/Log.h"
#include "plana/core/Uuid.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/Prefab.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/World.h"

// prefab.spawn: an agent places a whole prefab instance, checked first, all or nothing.

namespace {

constexpr const char* LampRootUuid = "3a0c6f1e-2b7d-4e59-8c14-6d2f9a0b7e31";
constexpr const char* LampBulbUuid = "8e4b1d2c-5f6a-4b7e-9d03-1c2e3f4a5b6c";

// A lamp: a post and a bulb one meter above it.
[[nodiscard]] nlohmann::json MakeLampPrefab() {
    return {
        {"schema_version", 4},
        {"entities",
         {
             {{"uuid", LampRootUuid}, {"name", "Lamp"}, {"components", {{"Transform", nlohmann::json::object()}}}},
             {{"uuid", LampBulbUuid},
              {"name", "Bulb"},
              {"components",
               {{"Transform", {{"position", {0.0, 1.0, 0.0}}}}, {"ChildOf", {{"parent", LampRootUuid}}}}}},
         }},
    };
}

[[nodiscard]] nlohmann::json Call(plana::agent::AgentDispatcher& Dispatcher, const nlohmann::json& Params) {
    return Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "prefab.spawn"},
        {"params", Params},
    });
}

}  // namespace

TEST_CASE("prefab.spawn places a whole prefab instance and refuses bad spawns without changing the world", "[agent]") {
    using namespace plana;
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    const test::ScopedTemporaryDirectory GameRoot("plana_agent_prefab");
    std::filesystem::create_directories(GameRoot.Path / "prefabs");
    std::ofstream(GameRoot.Path / "prefabs" / "lamp.prefab.json") << MakeLampPrefab().dump(2);

    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-agent-prefab");
    Config.GameContentRootDirectory = GameRoot.Path.string();
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    agent::AgentDispatcher Dispatcher(Engine);
    world::World& WorldRef = Engine.GetWorld();
    const usize AliveBefore = WorldRef.GetAliveEntityCount();

    const nlohmann::json Spawned = Call(
        Dispatcher,
        {{"prefab", "game://prefabs/lamp.prefab.json"},
         {"name", "PorchLamp"},
         {"position", {4.0, 0.0, -2.0}},
         {"look_at", {4.0, 0.0, 10.0}}}
    );
    REQUIRE(Spawned.contains("result"));
    const nlohmann::json& Result = Spawned["result"];
    CHECK(Result["prefab"] == "game://prefabs/lamp.prefab.json");
    REQUIRE(Result["entity_uuids"].size() == 2u);
    CHECK(WorldRef.GetAliveEntityCount() == AliveBefore + 2u);

    core::Uuid RootUuid;
    REQUIRE(core::Uuid::TryParse(Result["entity_uuids"][0].get<std::string>(), RootUuid));
    const world::EntityId Root = WorldRef.FindEntityByUuid(RootUuid);
    REQUIRE(Root.IsValid());
    const world::World& ReadWorld = WorldRef;
    const auto* const RootName = ReadWorld.TryGet<world::NameComponent>(Root);
    REQUIRE(RootName != nullptr);
    CHECK(RootName->Name == "PorchLamp");
    const auto* const Marker = ReadWorld.TryGet<world::PrefabComponent>(Root);
    REQUIRE(Marker != nullptr);
    CHECK(Marker->Path.GetPath() == "game://prefabs/lamp.prefab.json");
    const auto* const RootTransform = ReadWorld.TryGet<world::TransformComponent>(Root);
    REQUIRE(RootTransform != nullptr);
    CHECK(RootTransform->Position.X == 4.0);
    CHECK(RootTransform->Position.Z == -2.0);

    core::Uuid BulbUuid;
    REQUIRE(core::Uuid::TryParse(Result["entity_uuids"][1].get<std::string>(), BulbUuid));
    const world::EntityId Bulb = WorldRef.FindEntityByUuid(BulbUuid);
    REQUIRE(Bulb.IsValid());
    const auto* const BulbParent = ReadWorld.TryGet<world::ChildOfComponent>(Bulb);
    REQUIRE(BulbParent != nullptr);
    CHECK(BulbParent->Parent.Id == RootUuid);
    // Only the instance root is an authored spawn: the scene file lists roots, loading brings in the rest.
    CHECK(Engine.GetSceneEdits().GetEntityCount() == 1u);

    SECTION("the same root uuid twice spawns nothing") {
        const nlohmann::json Again =
            Call(Dispatcher, {{"prefab", "game://prefabs/lamp.prefab.json"}, {"uuid", RootUuid.ToString()}});
        REQUIRE(Again.contains("error"));
        CHECK(
            Again["error"]["message"].get<std::string>().find("already used by entity 'PorchLamp'") != std::string::npos
        );
        CHECK(WorldRef.GetAliveEntityCount() == AliveBefore + 2u);
    }
    SECTION("a missing prefab names the path") {
        const nlohmann::json Missing = Call(Dispatcher, {{"prefab", "game://prefabs/missing.prefab.json"}});
        REQUIRE(Missing.contains("error"));
        CHECK(Missing["error"]["message"].get<std::string>().find("missing.prefab.json") != std::string::npos);
        CHECK(WorldRef.GetAliveEntityCount() == AliveBefore + 2u);
    }
    SECTION("a path outside prefabs/ is refused") {
        const nlohmann::json Outside = Call(Dispatcher, {{"prefab", "game://scenes/lamp.prefab.json"}});
        REQUIRE(Outside.contains("error"));
        CHECK(WorldRef.GetAliveEntityCount() == AliveBefore + 2u);
    }
    SECTION("a malformed uuid or position is refused") {
        CHECK(Call(Dispatcher, {{"prefab", "game://prefabs/lamp.prefab.json"}, {"uuid", "nope"}}).contains("error"));
        CHECK(Call(Dispatcher, {{"prefab", "game://prefabs/lamp.prefab.json"}, {"position", {1.0, 2.0}}})
                  .contains("error"));
        CHECK(Call(Dispatcher, nlohmann::json::object()).contains("error"));
        CHECK(WorldRef.GetAliveEntityCount() == AliveBefore + 2u);
    }
    SECTION("parent attaches a second lamp to the first") {
        const nlohmann::json Child = Call(
            Dispatcher,
            {{"prefab", "game://prefabs/lamp.prefab.json"},
             {"parent", RootUuid.ToString()},
             {"position", {0.0, 2.0, 0.0}}}
        );
        REQUIRE(Child.contains("result"));
        core::Uuid ChildUuid;
        REQUIRE(core::Uuid::TryParse(Child["result"]["entity_uuids"][0].get<std::string>(), ChildUuid));
        const auto* const ChildParent = ReadWorld.TryGet<world::ChildOfComponent>(WorldRef.FindEntityByUuid(ChildUuid));
        REQUIRE(ChildParent != nullptr);
        CHECK(ChildParent->Parent.Id == RootUuid);
    }
    SECTION("a bad parent, or parent with look_at, is refused") {
        CHECK(Call(Dispatcher, {{"prefab", "game://prefabs/lamp.prefab.json"}, {"parent", "nope"}}).contains("error"));
        CHECK(Call(
                  Dispatcher,
                  {{"prefab", "game://prefabs/lamp.prefab.json"},
                   {"parent", RootUuid.ToString()},
                   {"look_at", {0.0, 0.0, 1.0}}}
        ).contains("error"));
        CHECK(WorldRef.GetAliveEntityCount() == AliveBefore + 2u);
    }

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

#include <catch2/catch_test_macros.hpp>

#include "TestConsoleSilence.h"
#include "TestPaths.h"
#include "TestPlayerJoin.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/core/Json.h"
#include "plana/gameplay/Player.h"
#include "plana/games/template_3d/Prefabs.h"
#include "plana/games/template_3d/Template3dModule.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

TEST_CASE("Template 3D: the player's character spawns at the PlayerStart and walks", "[template_3d][game_project]") {
    using namespace plana;
    const test::ScopedConsoleSilence ConsoleSilence;

    games::template_3d::Template3dModule Module;
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-template-3d";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = test::GetContentDirectory().string();
    Config.InitialScenePath = "game://scenes/main.scene.json";
    Config.DeterministicClock = true;
    Config.WorkerThreads = 2;
    Config.GameModule = &Module;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    test::StepJoinTick(Engine);
    world::World& World = Engine.GetWorld();

    const auto* Player = World.TryGet<gameplay::PlayerComponent>(World.FindEntityByName("PlayerSlot0"));
    REQUIRE(Player != nullptr);
    const world::EntityId Character = World.Resolve(Player->Controlled);
    REQUIRE(Character.IsValid());
    const auto* Prefab = World.TryGet<world::PrefabComponent>(Character);
    REQUIRE(Prefab != nullptr);
    CHECK(Prefab->Path == games::template_3d::prefabs::PlayerCharacter());
    CHECK(World.TryGet<physics::CharacterControllerComponent>(Character) != nullptr);

    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");
    const core::Json Walk = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "sim_step"},
        {"params",
         {{"frames", 60}, {"inputs", core::Json::MakeArray({{{"move_axis", {0.0f, 1.0f}}, {"repeat", 60}}})}}},
    });
    REQUIRE(Walk.Contains("result"));
    const auto* Transform = World.TryGet<world::TransformComponent>(Character);
    REQUIRE(Transform != nullptr);
    CHECK(Transform->Position.Z < -0.5);
    CHECK(Transform->Position.Y > -0.1);

    Engine.Shutdown();
}

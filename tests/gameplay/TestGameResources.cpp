// Game resources (plana/world/GameResource.h): game-wide state a game module registers and its systems reach through
// GameWorld Reads<R>/Writes<R>, reset by scene loads and seen by Inspect and the simulation hash.

#include <catch2/catch_test_macros.hpp>
#include <string>
#include <string_view>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/gameplay/GameModule.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

struct KeysCollectedResource {
    static constexpr std::string_view ResourceName = "KeysCollected";
    u32 Count = 0;
    bool AllFound = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<KeysCollectedResource>("KeysCollected", "Test game resource: keys found so far.")
                .Field("Count", &KeysCollectedResource::Count)
                .Field("AllFound", &KeysCollectedResource::AllFound)
                .Build();
        return Descriptor;
    }
};

using CollectWorld = gameplay::GameWorld<gameplay::Reads<>, gameplay::Writes<KeysCollectedResource>>;
using ObserveWorld = gameplay::GameWorld<gameplay::Reads<KeysCollectedResource>, gameplay::Writes<>>;

// Counts one key per tick and lets a later system read the count.
class KeyGameModule final : public gameplay::IGameModule {
public:
    u32 LastSeenCount = 0;

    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "key_game";
    }

    void OnRegisterComponents(world::World& TargetWorld) override {
        TargetWorld.RegisterGameResource<KeysCollectedResource>();
    }

    bool OnRegisterSystems(gameplay::GameSystemRegistrar& Systems, std::string& OutError) override {
        if (!Systems.Add<CollectWorld>(
                {.Name = "key_game.collect", .Stage = gameplay::GameSystemStage::PrePhysics},
                [](CollectWorld& World) {
                    KeysCollectedResource& Keys = World.GetResource<KeysCollectedResource>();
                    ++Keys.Count;
                    Keys.AllFound = Keys.Count >= 3u;
                },
                OutError
            )) {
            return false;
        }
        return Systems.Add<ObserveWorld>(
            {.Name = "key_game.observe",
             .Stage = gameplay::GameSystemStage::PostPhysics,
             .After = {"key_game.collect"}},
            [this](ObserveWorld& World) {
                const KeysCollectedResource& Keys = World.GetResource<KeysCollectedResource>();
                LastSeenCount = Keys.Count;
            },
            OutError
        );
    }
};

}  // namespace

TEST_CASE("A World registers a game resource once and Clear resets it", "[gameplay][world]") {
    world::World TargetWorld;
    CHECK_FALSE(TargetWorld.IsGameResource<KeysCollectedResource>());
    TargetWorld.RegisterGameResource<KeysCollectedResource>();
    REQUIRE(TargetWorld.IsGameResource<KeysCollectedResource>());
    CHECK_FALSE(TargetWorld.IsGameResource<world::ActiveCamera>());

    auto* Keys = TargetWorld.TryGetResource<KeysCollectedResource>();
    REQUIRE(Keys != nullptr);
    Keys->Count = 3;
    Keys->AllFound = true;

    const core::Json Serialized = TargetWorld.SerializeGameResources();
    CHECK(Serialized["KeysCollected"]["count"].AsU64() == 3u);
    CHECK(Serialized["KeysCollected"]["all_found"].AsBool() == true);

    // Registering again keeps one slot and puts the value back to its default.
    TargetWorld.RegisterGameResource<KeysCollectedResource>();
    CHECK(TargetWorld.GetGameResources().size() == 1u);
    CHECK(TargetWorld.TryGetResource<KeysCollectedResource>()->Count == 0u);

    TargetWorld.TryGetResource<KeysCollectedResource>()->Count = 7;
    TargetWorld.Clear();
    CHECK(TargetWorld.TryGetResource<KeysCollectedResource>()->Count == 0u);
    CHECK_FALSE(TargetWorld.TryGetResource<KeysCollectedResource>()->AllFound);
}

TEST_CASE("Game systems write and read a game resource; Inspect and the state hash see it", "[gameplay][runtime]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    KeyGameModule Module;
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-game-resources");
    Config.GameModule = &Module;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));

    const std::string HashBefore = Engine.ComputeSimulationStateHash();
    REQUIRE(Engine.StepFrames(5) == 5);
    const KeysCollectedResource* Keys = Engine.GetWorld().TryGetResource<KeysCollectedResource>();
    REQUIRE(Keys != nullptr);
    // One key per simulated tick, and the reader runs after the writer within each tick.
    CHECK(Keys->Count >= 3u);
    CHECK(Keys->AllFound);
    CHECK(Module.LastSeenCount == Keys->Count);
    // Nothing but the resource changes in an empty scene, so the hash moving means it is hashed.
    CHECK(Engine.ComputeSimulationStateHash() != HashBefore);

    core::Json Game;
    REQUIRE(Engine.InspectSubsystem("game", Game));
    CHECK(Game["resources"]["KeysCollected"]["count"].AsU64() == Keys->Count);

    // A scene load starts the game over.
    Engine.ClearWorldScene();
    CHECK(Engine.GetWorld().TryGetResource<KeysCollectedResource>()->Count == 0u);
    Engine.Shutdown();
}

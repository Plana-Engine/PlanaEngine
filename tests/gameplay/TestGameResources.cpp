// Game resources (plana/world/GameResource.h): game-wide state a game module registers and its systems reach through
// GameWorld Reads<R>/Writes<R>, reset by scene loads and seen by Inspect and the simulation hash.

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/gameplay/GameModule.h"
#include "plana/platform/InputActionMap.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/TuningFile.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

struct KeysCollectedResource {
    static constexpr std::string_view ResourceName = "KeysCollected";
    u32 Count = 0;
    bool AllFound = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<KeysCollectedResource>("Test game resource: keys found so far.")
                .Field("Count", &KeysCollectedResource::Count)
                .Field("AllFound", &KeysCollectedResource::AllFound)
                .Build();
        return Descriptor;
    }
};

struct KeysSeenResource {
    static constexpr std::string_view ResourceName = "KeysSeen";
    u32 LastSeenCount = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<KeysSeenResource>("Test game resource: the key count a later system saw.")
                .Field("LastSeenCount", &KeysSeenResource::LastSeenCount)
                .Build();
        return Descriptor;
    }
};

using CollectWorld = gameplay::GameWorld<world::Reads<>, world::Writes<KeysCollectedResource>>;
using ObserveWorld = gameplay::GameWorld<world::Reads<KeysCollectedResource>, world::Writes<KeysSeenResource>>;

void CollectKey(CollectWorld& World) {
    KeysCollectedResource& Keys = World.GetResource<KeysCollectedResource>();
    ++Keys.Count;
    Keys.AllFound = Keys.Count >= 3u;
}

void ObserveKeys(ObserveWorld& World) {
    World.GetResource<KeysSeenResource>().LastSeenCount = World.GetResource<KeysCollectedResource>().Count;
}

class KeyGameModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "key_game";
    }

    void OnRegisterComponents(gameplay::GameComponentRegistrar& Components) override {
        Components.RegisterGameResource<KeysCollectedResource>();
        Components.RegisterGameResource<KeysSeenResource>();
    }

    void OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) override {
        Systems.Add({.Name = "key_game.collect", .Stage = world::SystemStage::PrePhysics}, CollectKey);
        Systems.Add(
            {.Name = "key_game.observe", .Stage = world::SystemStage::PostPhysics, .After = {"key_game.collect"}},
            ObserveKeys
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

    const core::Json Serialized = TargetWorld.SerializeGameResources(core::FieldFilter::All);
    CHECK(Serialized["KeysCollected"]["count"].AsU64() == 3u);
    CHECK(Serialized["KeysCollected"]["all_found"].AsBool() == true);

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
    CHECK(Keys->Count >= 3u);
    CHECK(Keys->AllFound);
    const auto* Seen = std::as_const(Engine.GetWorld()).TryGetResource<KeysSeenResource>();
    REQUIRE(Seen != nullptr);
    CHECK(Seen->LastSeenCount == Keys->Count);
    CHECK(Engine.ComputeSimulationStateHash() != HashBefore);

    CHECK(
        Engine.GetWorld().SerializeGameResources(core::FieldFilter::All)["KeysCollected"]["count"].AsU64() ==
        Keys->Count
    );

    Engine.ClearWorldScene();
    CHECK(Engine.GetWorld().TryGetResource<KeysCollectedResource>()->Count == 0u);
    Engine.Shutdown();
}

namespace {

struct KeyBalanceParams {
    static constexpr std::string_view TuningName = "key_balance";
    u32 KeysToWin = 3;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<KeyBalanceParams>("Test game tuning: keys needed to win.")
                .Field("KeysToWin", &KeyBalanceParams::KeysToWin)
                .Range(1.0, 100.0)
                .Build();
        return Descriptor;
    }
};

struct KeyBalanceSeenResource {
    static constexpr std::string_view ResourceName = "KeyBalanceSeen";
    u32 SeenKeysToWin = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<KeyBalanceSeenResource>("Test game resource: the balance a system read.")
                .Field("SeenKeysToWin", &KeyBalanceSeenResource::SeenKeysToWin)
                .Build();
        return Descriptor;
    }
};

using BalanceWorld = gameplay::GameWorld<world::Reads<KeyBalanceParams>, world::Writes<KeyBalanceSeenResource>>;

void ReadKeyBalance(BalanceWorld& World) {
    World.GetResource<KeyBalanceSeenResource>().SeenKeysToWin = World.GetResource<KeyBalanceParams>().KeysToWin;
}

class KeyBalanceGameModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "key_balance_game";
    }

    void OnRegisterComponents(gameplay::GameComponentRegistrar& Components) override {
        Components.RegisterTuning<KeyBalanceParams>();
        Components.RegisterGameResource<KeyBalanceSeenResource>();
    }

    void OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) override {
        Systems.Add({.Name = "key_balance_game.read_balance", .Stage = world::SystemStage::PrePhysics}, ReadKeyBalance);
    }
};

}  // namespace

TEST_CASE("A game's tuning resource loads from game://config and its systems read it", "[gameplay][runtime][tuning]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory GameContent("plana_game_tuning");
    std::filesystem::create_directories(GameContent.Path / "config");
    {
        std::ofstream File(GameContent.Path / "config" / "key_balance.json");
        File << R"({"schema_version": 1, "values": {"keys_to_win": 5}})";
    }

    KeyBalanceGameModule Module;
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-game-tuning");
    Config.GameContentRootDirectory = GameContent.Path.generic_string();
    Config.GameModule = &Module;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));

    const world::TuningSlot* Domain = Engine.GetWorld().FindTuning("key_balance");
    REQUIRE(Domain != nullptr);
    CHECK(world::TuningConfigPath(*Domain) == "game://config/key_balance.json");
    CHECK(Engine.GetWorld().GetTuning<KeyBalanceParams>().KeysToWin == 5u);
    REQUIRE(Engine.StepFrames(2) == 2);
    const auto* Seen = std::as_const(Engine.GetWorld()).TryGetResource<KeyBalanceSeenResource>();
    REQUIRE(Seen != nullptr);
    CHECK(Seen->SeenKeysToWin == 5u);

    REQUIRE(Engine.PatchTuning("key_balance", core::Json{{"keys_to_win", 7}}));
    CHECK_FALSE(Engine.PatchTuning("key_balance", core::Json{{"keys_to_win", 0}}));
    REQUIRE(Engine.StepFrames(2) == 2);
    CHECK(Seen->SeenKeysToWin == 7u);
    Engine.Shutdown();
}

TEST_CASE("Each game has its own render tuning file", "[gameplay][runtime][tuning]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory GameContent("plana_game_render_tuning");
    std::filesystem::create_directories(GameContent.Path / "config");
    {
        std::ofstream File(GameContent.Path / "config" / "render.json");
        File << R"({"schema_version": 1, "values": {"max_decals": 7}})";
    }

    KeyBalanceGameModule Module;
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-game-render-tuning");
    Config.GameContentRootDirectory = GameContent.Path.generic_string();
    Config.GameModule = &Module;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));

    const world::TuningSlot* const Domain = Engine.GetWorld().FindTuning("render");
    REQUIRE(Domain != nullptr);
    CHECK(world::TuningConfigPath(*Domain) == "game://config/render.json");
    CHECK(Engine.GetWorld().GetTuning<render_extract::RenderTuningParams>().MaxDecals == 7);
    Engine.Shutdown();
}

TEST_CASE("A game's input_bindings.json adds its own context and keeps the engine's", "[gameplay][runtime][input]") {
    using plana::operator""_id;
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory GameContent("plana_game_input_bindings");
    std::filesystem::create_directories(GameContent.Path / "config");
    {
        std::ofstream File(GameContent.Path / "config" / "input_bindings.json");
        File << R"({"schema_version": 1, "values": {"contexts": {"Default": {"actions": {"rotate": ["KeyX"]}}}}})";
    }

    KeyBalanceGameModule Module;
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-game-input-bindings");
    Config.GameContentRootDirectory = GameContent.Path.generic_string();
    Config.GameModule = &Module;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));

    const world::TuningSlot* Domain = Engine.GetWorld().FindTuning("input_bindings");
    REQUIRE(Domain != nullptr);
    CHECK(world::TuningConfigPath(*Domain) == "game://config/input_bindings.json");
    const auto& Bindings = Engine.GetWorld().GetTuning<platform::InputBindingsParams>();
    const platform::InputContextBindings* Default = Bindings.FindContext(platform::DefaultInputContext);
    REQUIRE(Default != nullptr);
    CHECK(Default->Actions.contains("rotate"_id));
    CHECK_FALSE(Default->Actions.contains("jump"_id));
    CHECK(Bindings.FindContext(platform::FreeCameraInputContext) != nullptr);
    CHECK(Bindings.FindContext(platform::UiInputContext) != nullptr);
    Engine.Shutdown();
}

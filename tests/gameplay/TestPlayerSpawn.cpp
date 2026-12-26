#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestPaths.h"
#include "TestRuntimeConfig.h"
#include "TestSystem.h"
#include "TestTemporaryPath.h"
#include "plana/core/Assert.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/gameplay/CameraRig.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/Player.h"
#include "plana/gameplay/PlayerSpawn.h"
#include "plana/platform/FileSystem.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

struct SpawnWorld {
    test::ScopedTemporaryDirectory Directory{"plana_player_spawn"};
    platform::VirtualFileSystem Vfs;
    world::World World;

    SpawnWorld() {
        std::filesystem::create_directories(Directory.Path / "prefabs");
        const core::Json Hero = {
            {"schema_version", 5},
            {"entities",
             {{{"uuid", "11111111-1111-4111-8111-111111111111"},
               {"name", "Hero"},
               {"components", {{"Transform", core::Json::MakeObject()}}}}}},
        };
        std::ofstream(Directory.Path / "prefabs" / "hero.prefab.json") << core::ToCompactJsonText(Hero);
        platform::VfsConfig Config{};
        Config.GameContentRoot = Directory.Path.string();
        Vfs.Initialize(Config);
        runtime::Runtime::RegisterEngineComponents(World);
        World.GetPrefabs().SetFileSystem(&Vfs);
        World.SetSceneName("arena");
    }

    world::EntityId AddStart(
        const core::WorldPosition64& Position,
        const core::Quat& Rotation = {1.0f, 0.0f, 0.0f, 0.0f}
    ) {
        const world::EntityId Start = World.Spawn("Start");
        World.AddOrReplace<world::TransformComponent>(
            Start,
            world::TransformComponent{.Position = Position, .Rotation = Rotation}
        );
        World.AddOrReplace<gameplay::PlayerStartComponent>(Start);
        return Start;
    }

    gameplay::PlayerComponent& AddPlayerAt(u32 Slot, const core::WorldPosition64& Position) {
        const world::EntityId Character = World.Spawn("Character");
        World.AddOrReplace<world::TransformComponent>(Character, world::TransformComponent{.Position = Position});
        return World.AddOrReplace<gameplay::PlayerComponent>(World.Spawn("Player")) =
                   gameplay::PlayerComponent{.Slot = Slot, .Controlled = World.MakeRef(Character)};
    }
};

class AssertCatcher final {
public:
    AssertCatcher() {
#if !defined(NDEBUG) || defined(PLANA_ENABLE_ASSERTS)
        core::SetAssertionHandler([this](const core::AssertionInfo& Info) {
            Messages.emplace_back(Info.Message);
            return core::AssertionAction::Ignore;
        });
#endif
    }
    ~AssertCatcher() {
#if !defined(NDEBUG) || defined(PLANA_ENABLE_ASSERTS)
        core::ResetAssertionHandler();
#endif
    }
    AssertCatcher(const AssertCatcher&) = delete;
    AssertCatcher& operator=(const AssertCatcher&) = delete;
    AssertCatcher(AssertCatcher&&) = delete;
    AssertCatcher& operator=(AssertCatcher&&) = delete;

    std::vector<std::string> Messages;
};

}  // namespace

TEST_CASE("FindPlayerStart picks the first start no player's character stands on", "[gameplay][player]") {
    const test::ScopedConsoleSilence Silence;
    SpawnWorld Scene;
    gameplay::PlayerStartWorld View(Scene.World);
    AssertCatcher Asserts;

    CHECK_FALSE(gameplay::FindPlayerStart(View).has_value());

    const core::Quat Turned = glm::angleAxis(glm::radians(90.0f), core::Axis::Up);
    const world::EntityId First = Scene.AddStart({0.0, 0.0, 0.0}, Turned);
    const world::EntityId Second = Scene.AddStart({5.0, 0.0, 0.0});
    REQUIRE(gameplay::FindPlayerStart(View).has_value());
    CHECK(gameplay::FindPlayerStart(View) == First);

    gameplay::PlayerComponent& Other = Scene.AddPlayerAt(1, {0.3, 0.0, 0.0});
    CHECK(gameplay::FindPlayerStart(View) == Second);
    REQUIRE(Scene.World.IsAlive(Scene.World.Resolve(Other.Controlled)));
    Scene.World.Despawn(Scene.World.Resolve(Other.Controlled));
    CHECK(gameplay::FindPlayerStart(View) == First);

    Scene.AddPlayerAt(2, {0.0, 0.0, 0.5});
    Scene.AddPlayerAt(3, {5.0, 0.0, 0.5});
    CHECK_FALSE(gameplay::FindPlayerStart(View).has_value());
#if !defined(NDEBUG) || defined(PLANA_ENABLE_ASSERTS)
    REQUIRE(Asserts.Messages.size() == 1u);
    CHECK_THAT(Asserts.Messages[0], Catch::Matchers::ContainsSubstring("every PlayerStart of scene 'arena'"));
#endif
}

TEST_CASE("SpawnAtPlayerStart spawns the prefab on the free start, facing its way", "[gameplay][player]") {
    const test::ScopedConsoleSilence Silence;
    SpawnWorld Scene;
    gameplay::PlayerStartWorld View(Scene.World);
    const core::PrefabPath Hero("game://prefabs/hero.prefab.json");

    CHECK_FALSE(gameplay::SpawnAtPlayerStart(View, Hero).IsSet());

    const core::Quat Turned = glm::angleAxis(glm::radians(90.0f), core::Axis::Up);
    Scene.AddStart({4.0, 0.0, 2.0}, Turned);
    const world::EntityRef Spawned = gameplay::SpawnAtPlayerStart(View, Hero);
    REQUIRE(Spawned.IsSet());
    Scene.World.ApplyCommands();
    const world::EntityId Character = Scene.World.Resolve(Spawned);
    REQUIRE(Character.IsValid());
    const auto& Place = Scene.World.Get<world::TransformComponent>(Character);
    CHECK(Place.Position.DistanceTo(core::WorldPosition64{4.0, 0.0, 2.0}) < 1e-6);
    CHECK(std::abs(glm::dot(Place.Rotation, Turned)) == Catch::Approx(1.0f));
}

TEST_CASE("Players who join in one tick start on different PlayerStarts", "[gameplay][player]") {
    const test::ScopedConsoleSilence Silence;
    SpawnWorld Scene;
    gameplay::PlayerStartWorld View(Scene.World);
    const core::PrefabPath Hero("game://prefabs/hero.prefab.json");
    const std::vector<core::WorldPosition64> Starts{{0.0, 0.0, 0.0}, {5.0, 0.0, 0.0}, {10.0, 0.0, 0.0}};
    for (const core::WorldPosition64& Start : Starts) {
        Scene.AddStart(Start);
    }
    std::vector<world::EntityRef> Characters;
    for (u32 Slot = 0; Slot < 3; ++Slot) {
        Characters.push_back(gameplay::SpawnAtPlayerStart(View, Hero));
        Scene.World.AddOrReplace<gameplay::PlayerComponent>(Scene.World.Spawn("Player")) =
            gameplay::PlayerComponent{.Slot = Slot, .Controlled = Characters.back()};
    }
    Scene.World.ApplyCommands();
    std::vector<f64> StoodAtX;
    StoodAtX.reserve(Characters.size());
    for (const world::EntityRef& Character : Characters) {
        StoodAtX.push_back(Scene.World.Get<world::TransformComponent>(Scene.World.Resolve(Character)).Position.X);
    }
    std::ranges::sort(StoodAtX);
    CHECK(StoodAtX == std::vector<f64>{0.0, 5.0, 10.0});
}

namespace {

using JoinWorld = gameplay::GameWorld<world::Reads<>, world::Writes<gameplay::PlayerComponent>>;

std::vector<world::EntityRef> ControlledOnJoin;

void RecordJoin(JoinWorld& /*World*/, gameplay::PlayerComponent& Player) {
    ControlledOnJoin.push_back(Player.Controlled);
}

class JoinCountingModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "join_test";
    }

    void OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) override {
        Systems.AddOnPlayerJoined({.Name = "join_test.count_joins"}, RecordJoin);
    }
};

}  // namespace

TEST_CASE(
    "A loaded scene joins this machine's player: AddOnPlayerJoined runs once, not while paused, again after a restart",
    "[gameplay][player][runtime]"
) {
    const test::ScopedConsoleSilence Silence;
    ControlledOnJoin.clear();
    JoinCountingModule Module;
    runtime::RuntimeConfig Config =
        test::InTestGame(test::MakeHeadlessConfig("plana-player-join", "game://scenes/humanoid_showcase.scene.json"));
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config, &Module));
    world::World& World = Engine.GetWorld();

    const world::EntityId Player = World.FindEntityByName("PlayerSlot0");
    REQUIRE(Player.IsValid());
    CHECK_FALSE(World.Resolve(World.Get<gameplay::PlayerComponent>(Player).Controlled).IsValid());
    CHECK(ControlledOnJoin.empty());

    Engine.SetSimulationPaused(true);
    REQUIRE(Engine.StepFrames(3) == 3u);
    REQUIRE(Engine.LoadScene("game://scenes/humanoid_showcase.scene.json"));
    REQUIRE(Engine.StepFrame());
    CHECK(ControlledOnJoin.empty());
    Engine.SetSimulationPaused(false);
    REQUIRE(Engine.StepFrame());
    REQUIRE(ControlledOnJoin.size() == 1u);
    CHECK_FALSE(World.Resolve(ControlledOnJoin[0]).IsValid());
    REQUIRE(Engine.StepFrame());
    CHECK(ControlledOnJoin.size() == 1u);

    World.SendRequest(gameplay::SceneLoadRequest{});
    REQUIRE(Engine.StepFrame());
    CHECK(ControlledOnJoin.size() == 1u);
    CHECK(World.FindEntityByName("PlayerSlot0").IsValid());
    REQUIRE(Engine.StepFrame());
    CHECK(ControlledOnJoin.size() == 2u);
}

TEST_CASE("A new scene joins this machine's player at its first Play", "[gameplay][player][runtime]") {
    const test::ScopedConsoleSilence Silence;
    ControlledOnJoin.clear();
    JoinCountingModule Module;
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-player-join-new-scene");
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config, &Module));
    Engine.ClearWorldScene("blank");
    CHECK(Engine.GetWorld().GetAliveEntityCount() == 0u);

    REQUIRE(Engine.StepFrames(3) == 3u);
    CHECK(Engine.GetWorld().FindEntityByName("PlayerSlot0").IsValid());
    CHECK(ControlledOnJoin.size() == 1u);
}

TEST_CASE(
    "A scene the game loads is drawn only after its first tick spawned the player",
    "[gameplay][player][runtime]"
) {
    const test::ScopedConsoleSilence Silence;
    runtime::Runtime Engine;
    REQUIRE(
        Engine.Initialize(test::MakeHeadlessConfig("plana-load-draw", "engine://scenes/default_sandbox.scene.json"))
    );
    world::World& World = Engine.GetWorld();
    const test::ScopedTestSystem SpawnHero(
        Engine,
        {
            .Name = "test.spawn_hero",
            .Stage = world::SystemStage::Input,
            .Run = [&World](world::SystemContext&) {
                if (!World.FindEntityByName("Hero").IsValid()) {
                    World.AddOrReplace<world::TransformComponent>(World.Spawn("Hero"));
                }
            },
        }
    );
    u32 FramesDrawn = 0;
    u32 FramesWithoutHero = 0;
    const test::ScopedTestSystem Draw(
        Engine,
        {
            .Name = "test.draw",
            .Stage = world::SystemStage::Extract,
            .Run = [&](world::SystemContext&) {
                ++FramesDrawn;
                FramesWithoutHero += World.FindEntityByName("Hero").IsValid() ? 0u : 1u;
            },
        }
    );
    REQUIRE(Engine.StepFrames(2) == 2u);
    World.SendRequest(gameplay::SceneLoadRequest{});
    REQUIRE(Engine.StepFrame());
    CHECK_FALSE(World.FindEntityByName("Hero").IsValid());
    CHECK(FramesDrawn == 2u);
    REQUIRE(Engine.StepFrames(2) == 2u);
    CHECK(FramesDrawn == 4u);
    CHECK(FramesWithoutHero == 0u);
}

TEST_CASE(
    "A camera rig follows its Target, idles without one, and starts over when the Target changes",
    "[gameplay][camera][player]"
) {
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-camera-follow-slot")));
    world::World& World = Engine.GetWorld();
    const auto AddCharacter = [&World](const char* Name, f64 X) {
        const world::EntityId Character = World.Spawn(Name);
        World.AddOrReplace<world::TransformComponent>(
            Character,
            world::TransformComponent{.Position = core::WorldPosition64{X, 0.0, 0.0}}
        );
        return Character;
    };
    const world::EntityId First = AddCharacter("First", 0.0);
    const world::EntityId Second = AddCharacter("Second", 40.0);
    const auto AddCamera = [&World](const char* Name) {
        const world::EntityId Camera = World.Spawn(Name);
        World.AddOrReplace<world::TransformComponent>(Camera);
        World.AddOrReplace<world::CameraComponent>(Camera);
        return Camera;
    };
    const world::EntityId Orbit = AddCamera("Orbit");
    World.AddOrReplace<gameplay::ThirdPersonCameraComponent>(Orbit).Target = World.MakeRef(First);
    const world::EntityId Eyes = AddCamera("Eyes");
    World.AddOrReplace<gameplay::FirstPersonCameraComponent>(Eyes).Target = World.MakeRef(First);
    const world::EntityId Idle = AddCamera("Idle");
    World.AddOrReplace<world::TransformComponent>(
        Idle,
        world::TransformComponent{.Position = core::WorldPosition64{-40.0, 0.0, 0.0}}
    );
    World.AddOrReplace<gameplay::ThirdPersonCameraComponent>(Idle);

    const auto XOf = [&World](world::EntityId Entity) {
        return World.Get<world::TransformComponent>(Entity).Position.X;
    };
    REQUIRE(Engine.StepFrame());
    CHECK(XOf(Orbit) == Catch::Approx(0.0).margin(5.0));
    CHECK(XOf(Eyes) == Catch::Approx(0.0));
    CHECK(XOf(Idle) == Catch::Approx(-40.0));

    World.SendRequest(gameplay::CameraAimRequest{.Camera = World.MakeRef(Orbit), .YawDeg = core::Degrees{90.0f}});
    World.SendRequest(gameplay::CameraAimRequest{.Camera = World.MakeRef(Eyes), .YawDeg = core::Degrees{90.0f}});
    REQUIRE(Engine.StepFrame());
    CHECK(World.Get<gameplay::ThirdPersonCameraRuntimeComponent>(Orbit).OrbitYawDeg.Value == Catch::Approx(90.0f));
    const u32 OrbitSerial = World.Get<world::TransformComponent>(Orbit).TeleportSerial;
    World.Get<gameplay::ThirdPersonCameraComponent>(Orbit).Target = World.MakeRef(Second);
    World.Get<gameplay::FirstPersonCameraComponent>(Eyes).Target = World.MakeRef(Second);
    REQUIRE(Engine.StepFrame());
    CHECK(XOf(Orbit) == Catch::Approx(40.0).margin(5.0));
    CHECK(XOf(Eyes) == Catch::Approx(40.0));
    CHECK(XOf(Idle) == Catch::Approx(-40.0));
    CHECK(World.Get<gameplay::ThirdPersonCameraRuntimeComponent>(Orbit).OrbitYawDeg.Value == Catch::Approx(0.0f));
    CHECK(World.Get<gameplay::FirstPersonCameraRuntimeComponent>(Eyes).YawDeg.Value == Catch::Approx(0.0f));
    CHECK(World.Get<world::TransformComponent>(Orbit).TeleportSerial == OrbitSerial + 1u);
    CHECK(World.Resolve(World.Get<gameplay::ThirdPersonCameraRuntimeComponent>(Orbit).Followed) == Second);
}

TEST_CASE(
    "A camera rig without a Target follows the character its player slot controls, and a Target wins",
    "[gameplay][camera][player]"
) {
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-camera-follow-player-slot")));
    world::World& World = Engine.GetWorld();
    const auto AddCharacter = [&World](const char* Name, f64 X) {
        const world::EntityId Character = World.Spawn(Name);
        World.AddOrReplace<world::TransformComponent>(
            Character,
            world::TransformComponent{.Position = core::WorldPosition64{X, 0.0, 0.0}}
        );
        return Character;
    };
    const world::EntityId First = AddCharacter("First", 0.0);
    const world::EntityId Second = AddCharacter("Second", 40.0);
    const world::EntityId Spectated = AddCharacter("Spectated", -40.0);
    const world::EntityId PlayerEntity = World.Spawn("SlotTwo");
    World.AddOrReplace<gameplay::PlayerComponent>(PlayerEntity) =
        gameplay::PlayerComponent{.Slot = 2, .Controlled = World.MakeRef(First)};
    const auto AddCamera = [&World](const char* Name) {
        const world::EntityId Camera = World.Spawn(Name);
        World.AddOrReplace<world::TransformComponent>(Camera);
        World.AddOrReplace<world::CameraComponent>(Camera);
        return Camera;
    };
    const world::EntityId Eyes = AddCamera("Eyes");
    World.AddOrReplace<gameplay::FirstPersonCameraComponent>(Eyes).FollowPlayerSlot = 2;
    const world::EntityId Spectator = AddCamera("Spectator");
    World.AddOrReplace<gameplay::FirstPersonCameraComponent>(Spectator) =
        gameplay::FirstPersonCameraComponent{.FollowPlayerSlot = 2, .Target = World.MakeRef(Spectated)};

    const auto XOf = [&World](world::EntityId Entity) {
        return World.Get<world::TransformComponent>(Entity).Position.X;
    };
    REQUIRE(Engine.StepFrame());
    CHECK(XOf(Eyes) == Catch::Approx(0.0));
    CHECK(XOf(Spectator) == Catch::Approx(-40.0));

    const u32 EyesSerial = World.Get<world::TransformComponent>(Eyes).TeleportSerial;
    World.Get<gameplay::PlayerComponent>(PlayerEntity).Controlled = World.MakeRef(Second);
    REQUIRE(Engine.StepFrame());
    CHECK(XOf(Eyes) == Catch::Approx(40.0));
    CHECK(World.Get<world::TransformComponent>(Eyes).TeleportSerial == EyesSerial + 1u);
    CHECK(XOf(Spectator) == Catch::Approx(-40.0));
}

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestPaths.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "plana/core/Assert.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/gameplay/CameraRigEngine.h"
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

// A world that knows every engine component and reads prefabs from a folder holding game://prefabs/hero.prefab.json.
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
        REQUIRE(Vfs.Initialize(Config));
        runtime::Runtime::RegisterEngineComponents(World);
        World.GetPrefabs().SetFileSystem(&Vfs);
        World.SetSceneName("arena");
    }

    world::EntityId AddStart(
        const core::WorldPosition64& Position,
        const core::Quat& Rotation = {1.0f, 0.0f, 0.0f, 0.0f}
    ) {
        const world::EntityId Start = World.Spawn("Start");
        World.AddOrReplace<world::TransformComponent>(Start) =
            world::TransformComponent{.Position = Position, .Rotation = Rotation};
        World.AddOrReplace<gameplay::PlayerStartComponent>(Start);
        return Start;
    }

    // A player of Slot steering a character standing at Position.
    gameplay::PlayerComponent& AddPlayerAt(u32 Slot, const core::WorldPosition64& Position) {
        const world::EntityId Character = World.Spawn("Character");
        World.AddOrReplace<world::TransformComponent>(Character).Position = Position;
        return World.AddOrReplace<gameplay::PlayerComponent>(World.Spawn("Player")) =
                   gameplay::PlayerComponent{.Slot = Slot, .Controlled = World.MakeRef(Character)};
    }
};

// Catches the asserts FindPlayerStart fails in builds with asserts; the messages, in order.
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

    // No start at all: none, with no assert (the scene has no players' characters), never a fallback place.
    CHECK_FALSE(gameplay::FindPlayerStart(View).has_value());

    const core::Quat Turned = glm::angleAxis(glm::radians(90.0f), core::Axis::Up);
    const world::EntityId First = Scene.AddStart({0.0, 0.0, 0.0}, Turned);
    const world::EntityId Second = Scene.AddStart({5.0, 0.0, 0.0});
    REQUIRE(gameplay::FindPlayerStart(View).has_value());
    CHECK(gameplay::FindPlayerStart(View) == First);

    // A player's character on the first start takes it.
    gameplay::PlayerComponent& Other = Scene.AddPlayerAt(1, {0.3, 0.0, 0.0});
    CHECK(gameplay::FindPlayerStart(View) == Second);
    // A player that controls nothing (a despawned character counts the same as none) takes no start.
    REQUIRE(Scene.World.Despawn(Scene.World.Resolve(Other.Controlled)));
    CHECK(gameplay::FindPlayerStart(View) == First);

    // Every start taken: none, and an assert naming the scene.
    (void)Scene.AddPlayerAt(2, {0.0, 0.0, 0.5});
    (void)Scene.AddPlayerAt(3, {5.0, 0.0, 0.5});
    CHECK_FALSE(gameplay::FindPlayerStart(View).has_value());
#if !defined(NDEBUG) || defined(PLANA_ENABLE_ASSERTS)
    REQUIRE(Asserts.Messages.size() == 1u);
    CHECK_THAT(Asserts.Messages[0], Catch::Matchers::ContainsSubstring("every PlayerStart of scene 'arena'"));
#endif
}

namespace {

using JoinWorld = gameplay::GameWorld<world::Reads<>, world::Writes<gameplay::PlayerComponent>>;

// What each joined player controlled when it arrived, one entry per call of the joined system. The test counts calls
// across scene loads, which put every game resource back to its default, so the record lives outside the World.
std::vector<world::EntityRef> ControlledOnJoin;

void RecordJoin(JoinWorld& /*World*/, gameplay::PlayerComponent& Player) {
    ControlledOnJoin.push_back(Player.Controlled);
}

// Counts the joined systems' calls and remembers what each joined player controlled when it arrived.
class JoinCountingModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "join_test";
    }

    [[nodiscard]] core::Result<void> OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) override {
        return Systems.AddOnPlayerJoined<JoinWorld>({.Name = "join_test.count_joins"}, RecordJoin);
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
        test::MakeHeadlessConfig("plana-player-join", PLANA_TEST_SCENE_DIR "/humanoid_showcase.scene.json");
    Config.GameModule = &Module;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    world::World& World = Engine.GetWorld();

    // Ready before any tick: the slot 0 Player exists and controls nothing yet.
    const world::EntityId Player = World.FindEntityByName("PlayerSlot0");
    REQUIRE(Player.IsValid());
    CHECK_FALSE(World.Resolve(World.TryGet<gameplay::PlayerComponent>(Player)->Controlled).IsValid());
    CHECK(ControlledOnJoin.empty());

    // While paused the player waits; the joined system runs on the first tick that moves, and only once. A scene
    // loaded meanwhile joins its player instead of the first one, not as well.
    Engine.SetSimulationPaused(true);
    REQUIRE(Engine.StepFrames(3) == 3u);
    REQUIRE(Engine.LoadScene(PLANA_TEST_SCENE_DIR "/humanoid_showcase.scene.json"));
    REQUIRE(Engine.StepFrame());
    CHECK(ControlledOnJoin.empty());
    Engine.SetSimulationPaused(false);
    REQUIRE(Engine.StepFrame());
    REQUIRE(ControlledOnJoin.size() == 1u);
    CHECK_FALSE(World.Resolve(ControlledOnJoin[0]).IsValid());
    REQUIRE(Engine.StepFrame());
    CHECK(ControlledOnJoin.size() == 1u);

    // A restart (SceneLoadRequest) loads the scene again and the player joins again.
    World.SendRequest(gameplay::SceneLoadRequest{});
    REQUIRE(Engine.StepFrame());
    CHECK(ControlledOnJoin.size() == 1u);
    CHECK(World.FindEntityByName("PlayerSlot0").IsValid());
    REQUIRE(Engine.StepFrame());
    CHECK(ControlledOnJoin.size() == 2u);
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
        World.AddOrReplace<world::TransformComponent>(Character).Position = core::WorldPosition64{X, 0.0, 0.0};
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
    // A rig without a Target idles where it is.
    const world::EntityId Idle = AddCamera("Idle");
    World.AddOrReplace<world::TransformComponent>(Idle).Position = core::WorldPosition64{-40.0, 0.0, 0.0};
    World.AddOrReplace<gameplay::ThirdPersonCameraComponent>(Idle);

    const auto XOf = [&World](world::EntityId Entity) {
        return World.TryGet<world::TransformComponent>(Entity)->Position.X;
    };
    REQUIRE(Engine.StepFrame());
    CHECK(XOf(Orbit) == Catch::Approx(0.0).margin(5.0));
    CHECK(XOf(Eyes) == Catch::Approx(0.0));
    CHECK(XOf(Idle) == Catch::Approx(-40.0));

    // Turn both rigs away from where they start, then give them another character to follow (a respawn).
    World.SendRequest(gameplay::CameraAimRequest{.Camera = World.MakeRef(Orbit), .YawDeg = core::Degrees{90.0f}});
    World.SendRequest(gameplay::CameraAimRequest{.Camera = World.MakeRef(Eyes), .YawDeg = core::Degrees{90.0f}});
    REQUIRE(Engine.StepFrame());
    CHECK(World.TryGet<gameplay::ThirdPersonCameraRuntimeComponent>(Orbit)->OrbitYawDeg.Value == Catch::Approx(90.0f));
    const u32 OrbitSerial = World.TryGet<world::TransformComponent>(Orbit)->TeleportSerial;
    World.TryGet<gameplay::ThirdPersonCameraComponent>(Orbit)->Target = World.MakeRef(Second);
    World.TryGet<gameplay::FirstPersonCameraComponent>(Eyes)->Target = World.MakeRef(Second);
    REQUIRE(Engine.StepFrame());
    CHECK(XOf(Orbit) == Catch::Approx(40.0).margin(5.0));
    CHECK(XOf(Eyes) == Catch::Approx(40.0));
    CHECK(XOf(Idle) == Catch::Approx(-40.0));
    CHECK(World.TryGet<gameplay::ThirdPersonCameraRuntimeComponent>(Orbit)->OrbitYawDeg.Value == Catch::Approx(0.0f));
    CHECK(World.TryGet<gameplay::FirstPersonCameraRuntimeComponent>(Eyes)->YawDeg.Value == Catch::Approx(0.0f));
    CHECK(World.TryGet<world::TransformComponent>(Orbit)->TeleportSerial == OrbitSerial + 1u);
    CHECK(World.Resolve(World.TryGet<gameplay::ThirdPersonCameraRuntimeComponent>(Orbit)->Followed) == Second);
}

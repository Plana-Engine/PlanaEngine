#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "PlayerJoin.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/PersonId.h"
#include "plana/core/Reflection.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/Multiplayer.h"
#include "plana/gameplay/Player.h"
#include "plana/gameplay/PlayerCharacterInput.h"
#include "plana/gameplay/PlayerSpawn.h"
#include "plana/net/LoopbackTransport.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/platform/InputFrame.h"
#include "plana/platform/Platform.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/Replication.h"
#include "plana/world/World.h"

using plana::operator""_id;

namespace {

using namespace plana;

const core::PersonId Ann{core::Uuid::FromName("plana://test/person/ann")};
const core::PersonId Ben{core::Uuid::FromName("plana://test/person/ben")};

constexpr std::string_view HeroPrefab = R"({
  "schema_version": 5,
  "entities": [
    {"uuid": "11111111-1111-4111-8111-111111111111", "name": "Hero",
     "components": {"Transform": {}, "CharacterController": {}, "CharacterMoveInput": {}, "Replicated": {}}}
  ]
})";

// Two starts 6 m apart on a floor whose top is at height 0.
constexpr std::string_view FieldScene = R"({
  "schema_version": 5,
  "scene_name": "field",
  "entities": [
    {"uuid": "00000000-0000-4000-8000-00000000000a", "name": "Floor",
     "components": {"Transform": {"position": [0.0, -0.5, 0.0]},
                    "Collider": {"shape": "Box", "half_extents_m": [100.0, 0.5, 100.0]}}},
    {"uuid": "00000000-0000-4000-8000-00000000000b", "name": "StartA",
     "components": {"Transform": {"position": [-3.0, 0.0, 0.0]}, "PlayerStart": {}}},
    {"uuid": "00000000-0000-4000-8000-00000000000c", "name": "StartB",
     "components": {"Transform": {"position": [3.0, 0.0, 0.0]}, "PlayerStart": {}}},
    {"uuid": "00000000-0000-4000-8000-00000000000d", "name": "Crate",
     "components": {"Transform": {"position": [0.0, 6.0, 20.0]}, "Collider": {"shape": "Box"},
                    "RigidBody": {"motion_kind": "Dynamic"}, "Replicated": {}}}
  ]
})";

// The field with much to load beside it.
[[nodiscard]] std::string MakeFurnishedScene() {
    core::Json Scene = *core::Json::Parse(FieldScene);
    Scene["entities"].PushBack(
        {{"name", "Props"},
         {"components",
          {{"Transform", {{"position", core::Json::MakeArray({0.0, 0.0, 60.0})}}},
           {"Prefab", {{"path", "engine://prefabs/lookdev_day/props.prefab.json"}}}}}}
    );
    return core::ToCanonicalJsonText(Scene);
}

using SpawnWorld = gameplay::GameWorld<
    world::Reads<gameplay::PlayerStartComponent, world::TransformComponent>,
    world::Writes<gameplay::PlayerComponent>>;

void SpawnHero(SpawnWorld& World, gameplay::PlayerComponent& Player) {
    Player.Controlled = gameplay::SpawnAtPlayerStart(World, core::PrefabPath::InGame("prefabs/hero.prefab.json"));
}

struct MatchResource {
    static constexpr std::string_view ResourceName = "Match";
    // Counted by a system of the host alone; the others are told.
    u32 HostTicks = 0;
    // Counted on every machine for itself.
    u32 OwnTicks = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<MatchResource>("Test game resource: ticks counted by the host and by every machine.")
                .Field("HostTicks", &MatchResource::HostTicks, core::Replicated{})
                .Field("OwnTicks", &MatchResource::OwnTicks)
                .Build();
        return Descriptor;
    }
};

using MatchWorld = gameplay::GameWorld<world::Reads<>, world::Writes<MatchResource>>;

void CountHostTicks(MatchWorld& World) {
    ++World.GetResource<MatchResource>().HostTicks;
}

void CountOwnTicks(MatchWorld& World) {
    ++World.GetResource<MatchResource>().OwnTicks;
}

class FieldGameModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "field";
    }
    void OnRegisterComponents(gameplay::GameComponentRegistrar& Components) override {
        Components.RegisterGameResource<MatchResource>();
    }
    void OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) override {
        Systems.Add(
            {.Name = "field.count_host_ticks",
             .Stage = world::SystemStage::Gameplay,
             .Machines = world::RunsOn::HostOnly},
            CountHostTicks
        );
        Systems.Add(
            {.Name = "field.count_own_ticks",
             .Stage = world::SystemStage::Gameplay,
             .After = {"field.count_host_ticks"}},
            CountOwnTicks
        );
        Systems.AddOnPlayerJoined({.Name = "field.spawn_hero"}, SpawnHero);
        Systems.Add(
            {.Name = "field.player_input", .Stage = world::SystemStage::Input},
            gameplay::ApplyPlayerCharacterInput
        );
    }
};

struct GameFolder {
    test::ScopedTemporaryDirectory Root{"plana_multiplayer"};

    GameFolder() {
        std::filesystem::create_directories(Root.Path / "scenes");
        std::filesystem::create_directories(Root.Path / "prefabs");
        std::ofstream(Root.Path / "prefabs" / "hero.prefab.json") << HeroPrefab;
        std::ofstream(Root.Path / "scenes" / "field.scene.json") << FieldScene;
        std::ofstream(Root.Path / "scenes" / "arena.scene.json") << FieldScene;
        std::ofstream(Root.Path / "scenes" / "yard.scene.json") << MakeFurnishedScene();
    }
};

enum class MachineClock : u8 { CountsTicks, RealTime };

struct Machine {
    FieldGameModule Module;
    runtime::Runtime Engine;
    core::PersonId Person;
    core::Vec2 Stick{0.0f, 0.0f};

    Machine(
        const GameFolder& Game,
        const char* Name,
        const core::PersonId& InPerson,
        std::string_view Scene,
        MachineClock Clock = MachineClock::CountsTicks
    )
        : Person(InPerson) {
        runtime::RuntimeConfig Config = test::MakeHeadlessConfig(Name, Scene);
        Config.GameContentRootDirectory = Game.Root.Path.string();
        Config.SaveDirectory = (Game.Root.Path / Name).string();
        Config.Person = InPerson;
        Config.DeterministicClock = Clock == MachineClock::CountsTicks;
        REQUIRE(Engine.Initialize(Config, &Module));
        REQUIRE(Engine.PatchTuning(
            "input_bindings",
            core::Json{{"contexts", {{"Default", {{"move", core::Json::MakeObject()}}}}}}
        ));
    }

    void StepFrame() {
        platform::InputFrame Frame{};
        Frame.DeltaSec = 1.0f / 60.0f;
        Frame.HasGamepadAnalog = true;
        Frame.RawLeftStick = Stick;
        Engine.GetPlatform().InjectInput(Frame);
        REQUIRE(Engine.StepFrame());
    }

    [[nodiscard]] const world::World& World() const {
        return Engine.GetWorld();
    }
    [[nodiscard]] world::EntityId HeroOf(const core::PersonId& Wanted) const {
        const auto* const Player = World().TryGet<gameplay::PlayerComponent>(runtime::FindPlayer(World(), Wanted));
        return Player != nullptr ? World().Resolve(Player->Controlled) : world::EntityId{};
    }
    [[nodiscard]] core::WorldPosition64 PlaceOf(const core::PersonId& Wanted) const {
        const world::EntityId Hero = HeroOf(Wanted);
        REQUIRE(Hero.IsValid());
        return World().Get<world::TransformComponent>(Hero).Position;
    }
    [[nodiscard]] bool WaitsForAssets() const {
        const core::Json State = test::ValueOf(Engine.InspectEngineState("runtime"));
        return *State.Find("scene_loading")->Find("stage")->AsString() != "Shown";
    }
    [[nodiscard]] gameplay::MultiplayerResource State() const {
        return *World().TryGetResource<gameplay::MultiplayerResource>();
    }
};

struct Table {
    GameFolder Game;
    net::LoopbackNetwork Network{{.LatencySec = 0.03, .JitterSec = 0.01, .LossRate = 0.03f}};
    std::vector<Machine*> Running;
    net::NetAddress HostAddress;

    void Host(Machine& By) {
        std::unique_ptr<net::LoopbackTransport> Transport = Network.MakeTransport();
        HostAddress = Transport->GetAddress();
        REQUIRE(By.Engine.HostGameOver(std::move(Transport), 4u));
    }
    void Join(Machine& By) {
        REQUIRE(By.Engine.JoinGameOver(Network.MakeTransport(), HostAddress));
    }
    void Step() {
        Network.AdvanceTime(1.0 / 60.0);
        for (Machine* const Each : Running) {
            Each->StepFrame();
        }
    }
    [[nodiscard]] bool RunUntil(const std::function<bool()>& Reached, u32 MaxFrames = 600) {
        for (u32 Frame = 0; Frame < MaxFrames; ++Frame) {
            Step();
            if (Reached()) {
                return true;
            }
        }
        return false;
    }
    void Run(u32 Frames) {
        for (u32 Frame = 0; Frame < Frames; ++Frame) {
            Step();
        }
    }
};

constexpr std::string_view Field = "game://scenes/field.scene.json";

[[nodiscard]] bool HasBothHeroes(const Machine& Seen) {
    return Seen.HeroOf(Ann).IsValid() && Seen.HeroOf(Ben).IsValid();
}

}  // namespace

TEST_CASE("Two machines play one game, each steering its own character", "[runtime][multiplayer]") {
    Table Net;
    Machine Host(Net.Game, "plana-net-host", Ann, Field);
    Machine Guest(Net.Game, "plana-net-guest", Ben, {});
    Net.Running = {&Host, &Guest};
    Net.Host(Host);
    CHECK(Host.State().State == gameplay::MultiplayerState::Hosting);
    Net.Join(Guest);
    CHECK(Guest.State().State == gameplay::MultiplayerState::Connecting);
    REQUIRE(Net.RunUntil([&] {
        return HasBothHeroes(Host) && HasBothHeroes(Guest);
    }));
    CHECK(Guest.State().State == gameplay::MultiplayerState::Joined);
    CHECK(Guest.World().GetSceneName() == "field");

    const auto& GuestPlayer = Host.World().Get<gameplay::PlayerComponent>(runtime::FindPlayer(Host.World(), Ben));
    CHECK_FALSE(GuestPlayer.Slot.has_value());
    CHECK(Host.World().IsSteeredElsewhere(Host.HeroOf(Ben)));
    CHECK_FALSE(Host.World().IsSteeredElsewhere(Host.HeroOf(Ann)));
    Net.Run(20u);
    CHECK_FALSE(Guest.World().IsSteeredElsewhere(Guest.HeroOf(Ben)));

    Guest.Stick = {1.0f, 0.0f};
    Net.Run(60u);
    const auto& SeenWalk = Host.World().Get<physics::CharacterControllerRuntimeComponent>(Host.HeroOf(Ben));
    CHECK(SeenWalk.HorizontalSpeedMps > 1.0f);
    CHECK(SeenWalk.IsGrounded);
    Guest.Stick = {0.0f, 0.0f};
    Host.Stick = {0.0f, 1.0f};
    Net.Run(60u);
    Host.Stick = {0.0f, 0.0f};
    Net.Run(60u);

    CHECK(Guest.PlaceOf(Ben).X > 4.0);
    CHECK(Host.PlaceOf(Ben).DistanceTo(Guest.PlaceOf(Ben)) < 0.02);
    CHECK(Host.PlaceOf(Ann).Z < -0.8);
    CHECK(Host.PlaceOf(Ann).DistanceTo(Guest.PlaceOf(Ann)) < 0.02);

    const auto CrateIn = [](const Machine& Seen) {
        return Seen.World().Get<world::TransformComponent>(Seen.World().FindEntityByName("Crate")).Position;
    };
    CHECK(CrateIn(Host).Y < 1.0);
    CHECK(CrateIn(Host).DistanceTo(CrateIn(Guest)) < 0.02);

    const auto& HostMatch = *Host.World().TryGetResource<MatchResource>();
    const auto& GuestMatch = *Guest.World().TryGetResource<MatchResource>();
    CHECK(HostMatch.HostTicks > GuestMatch.OwnTicks);
    CHECK(GuestMatch.HostTicks > GuestMatch.OwnTicks);
    CHECK(GuestMatch.HostTicks <= HostMatch.HostTicks);
    CHECK(GuestMatch.HostTicks + 30u > HostMatch.HostTicks);

    CHECK_FALSE(Host.Engine.RewindTo(0.1));
}

TEST_CASE("A guest who comes back steers the character they left", "[runtime][multiplayer]") {
    Table Net;
    Machine Host(Net.Game, "plana-net-host", Ann, Field);
    auto Guest = std::make_unique<Machine>(Net.Game, "plana-net-guest", Ben, std::string_view{});
    Net.Running = {&Host, Guest.get()};
    Net.Host(Host);
    Net.Join(*Guest);
    REQUIRE(Net.RunUntil([&] {
        return HasBothHeroes(*Guest);
    }));
    Net.Run(20u);
    Guest->Stick = {1.0f, 0.0f};
    Net.Run(60u);
    const world::EntityId Hero = Host.HeroOf(Ben);

    Net.Running = {&Host};
    Guest->Engine.Shutdown();
    Guest.reset();
    const auto IsConnected = [&] {
        return Host.World().Get<gameplay::PlayerComponent>(runtime::FindPlayer(Host.World(), Ben)).Connected;
    };
    REQUIRE(Net.RunUntil([&] {
        return !IsConnected();
    }));
    Net.Run(60u);
    const core::WorldPosition64 Left = Host.PlaceOf(Ben);
    Net.Run(30u);
    CHECK(Host.PlaceOf(Ben).DistanceTo(Left) < 0.01);
    CHECK(Left.X > 4.0);
    CHECK_FALSE(Host.World().IsSteeredElsewhere(Hero));

    Machine Again(Net.Game, "plana-net-again", Ben, {});
    Net.Running = {&Host, &Again};
    Net.Join(Again);
    REQUIRE(Net.RunUntil([&] {
        return IsConnected() && HasBothHeroes(Again);
    }));
    Net.Run(20u);
    CHECK(Host.HeroOf(Ben) == Hero);
    CHECK(Again.PlaceOf(Ben).DistanceTo(Left) < 0.02);
    Again.Stick = {-1.0f, 0.0f};
    Net.Run(90u);
    CHECK(Host.PlaceOf(Ben).X < Left.X - 1.0);
}

TEST_CASE("Everyone plays the scene the host chooses", "[runtime][multiplayer]") {
    Table Net;
    Machine Host(Net.Game, "plana-net-host", Ann, Field);
    Machine Guest(Net.Game, "plana-net-guest", Ben, {});
    Net.Running = {&Host, &Guest};
    Net.Host(Host);
    Net.Join(Guest);
    REQUIRE(Net.RunUntil([&] {
        return HasBothHeroes(Guest);
    }));

    const gameplay::SceneLoadRequest Arena{.Path = core::ScenePath::InGame("scenes/arena.scene.json")};
    Guest.Engine.GetWorld().SendRequest(Arena);
    Net.Run(30u);
    CHECK(Guest.Engine.GetLoadedScenePath() == Field);
    CHECK(Host.Engine.GetLoadedScenePath() == Field);

    Host.Engine.GetWorld().SendRequest(Arena);
    REQUIRE(Net.RunUntil([&] {
        return Guest.Engine.GetLoadedScenePath() == Arena.Path.GetPath() && HasBothHeroes(Guest);
    }));
    CHECK(HasBothHeroes(Host));

    Guest.Engine.GetWorld().SendRequest(gameplay::LeaveGameRequest{});
    Net.Run(30u);
    CHECK(Guest.State().State == gameplay::MultiplayerState::Offline);
    CHECK(Guest.State().EndReason == "Left"_id);
    CHECK(Guest.World().IsHost());
    const f64 Before = Guest.PlaceOf(Ben).X;
    Guest.Stick = {1.0f, 0.0f};
    Net.Run(60u);
    CHECK(Guest.PlaceOf(Ben).X > Before + 0.5);
    CHECK(Host.State().State == gameplay::MultiplayerState::Hosting);
}

TEST_CASE("A machine that still loads the scene stays in the game and catches up", "[runtime][multiplayer][loading]") {
    Table Net;
    Machine Host(Net.Game, "plana-net-host", Ann, Field, MachineClock::RealTime);
    Machine Guest(Net.Game, "plana-net-guest", Ben, {}, MachineClock::RealTime);
    Net.Running = {&Host, &Guest};
    Net.Host(Host);
    Net.Join(Guest);
    const auto Pace = [] {
        std::this_thread::sleep_for(std::chrono::duration<f64>(1.0 / 60.0));
    };
    REQUIRE(Net.RunUntil([&] {
        Pace();
        return HasBothHeroes(Host) && HasBothHeroes(Guest);
    }));

    // The guest waits this long between the first tick of the next scene and its second.
    REQUIRE(Guest.Engine.PatchTuning("loading_screen", {{"show_after_sec", 0.0}, {"min_shown_sec", 1.0}}));
    const gameplay::SceneLoadRequest Yard{.Path = core::ScenePath::InGame("scenes/yard.scene.json")};
    Host.Engine.GetWorld().SendRequest(Yard);
    u32 HeldFrames = 0;
    REQUIRE(Net.RunUntil(
        [&] {
            Pace();
            const bool InYard = Guest.Engine.GetLoadedScenePath() == Yard.Path.GetPath();
            const bool Waits = InYard && Guest.WaitsForAssets();
            HeldFrames += Waits ? 1u : 0u;
            return InYard && !Waits && HasBothHeroes(Host) && HasBothHeroes(Guest);
        },
        3600u
    ));
    CHECK(HeldFrames > 10u);
    CHECK(Guest.State().State == gameplay::MultiplayerState::Joined);

    const auto Walk = [&](Machine& Who, core::Vec2 Stick) {
        Who.Stick = Stick;
        CHECK_FALSE(Net.RunUntil(
            [&] {
                Pace();
                return Host.State().State != gameplay::MultiplayerState::Hosting ||
                    Guest.State().State != gameplay::MultiplayerState::Joined;
            },
            60u
        ));
    };
    Walk(Guest, {0.0f, 0.0f});
    Walk(Guest, {1.0f, 0.0f});
    Walk(Guest, {0.0f, 0.0f});
    Walk(Host, {0.0f, 1.0f});
    Walk(Host, {0.0f, 0.0f});
    CHECK(Guest.PlaceOf(Ben).X > 4.0);
    CHECK(Host.PlaceOf(Ben).DistanceTo(Guest.PlaceOf(Ben)) < 0.02);
    CHECK(Host.PlaceOf(Ann).Z < -0.8);
    CHECK(Host.PlaceOf(Ann).DistanceTo(Guest.PlaceOf(Ann)) < 0.02);
}

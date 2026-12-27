#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <thread>

#include "MultiplayerMachines.h"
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
#include "plana/gameplay/Interaction.h"
#include "plana/gameplay/KinematicMover.h"
#include "plana/gameplay/Multiplayer.h"
#include "plana/gameplay/Player.h"
#include "plana/gameplay/PlayerCharacterInput.h"
#include "plana/gameplay/PlayerSpawn.h"
#include "plana/gameplay/SaveGame.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/Replication.h"
#include "plana/world/World.h"

using plana::operator""_id;

namespace {

using namespace plana;
using test::Ann;
using test::Ben;

constexpr std::string_view HeroPrefab = R"({
  "schema_version": 5,
  "entities": [
    {"uuid": "11111111-1111-4111-8111-111111111111", "name": "Hero",
     "components": {"Transform": {}, "CharacterController": {}, "CharacterMoveInput": {},
                    "Interactor": {"probe_mode": "Proximity"}}}
  ]
})";

constexpr std::string_view MoveBindings = R"({
  "schema_version": 1,
  "values": {"contexts": {"Default": {"actions": {"interact": ["KeyE"]}, "move": {}}}}
})";

constexpr std::string_view EnemyPrefab = R"({
  "schema_version": 5,
  "entities": [
    {"uuid": "22222222-2222-4222-8222-222222222222", "name": "Enemy",
     "components": {"Transform": {}, "Enemy": {}}}
  ]
})";

constexpr std::string_view SparkPrefab = R"({
  "schema_version": 5,
  "entities": [
    {"uuid": "33333333-3333-4333-8333-333333333333", "name": "Spark", "components": {"Transform": {}}}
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
                    "RigidBody": {"motion_kind": "Dynamic"}}},
    {"uuid": "00000000-0000-4000-8000-00000000000e", "name": "Gate",
     "components": {"Transform": {"position": [3.0, 1.0, -1.5]}, "Collider": {"shape": "Box"},
                    "RigidBody": {"motion_kind": "Kinematic"}, "KinematicMover": {"move_duration_sec": 0.2},
                    "Interactable": {"actions": [{"action": "open"}]}}}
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
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;
    // Shared, so the count of the host is the one that everybody sees.
    u32 HostTicks = 0;
    // Counted on every machine for itself.
    u32 OwnTicks = 0;
    u32 GatesOpened = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<MatchResource>("Test game resource: ticks counted by the host and by every machine.")
                .Field("HostTicks", &MatchResource::HostTicks, core::Replicated{})
                .Field("OwnTicks", &MatchResource::OwnTicks)
                .Field("GatesOpened", &MatchResource::GatesOpened)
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

struct EnemyComponent {
    f32 Health = 1.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<EnemyComponent>("Test enemy that loses health all the time.")
                .Field("Health", &EnemyComponent::Health, core::Replicated{})
                .Build();
        return Descriptor;
    }
};

// Written as for a game of one machine.
using WaveWorld = gameplay::GameWorld<world::Reads<world::FixedTime>, world::Writes<EnemyComponent>>;

void RunWave(WaveWorld& World) {
    bool AnyEnemy = false;
    World.Each<EnemyComponent>([&](world::EntityId Entity, EnemyComponent& Enemy) {
        AnyEnemy = true;
        Enemy.Health -= World.GetResource<world::FixedTime>().DeltaSec;
        if (Enemy.Health <= 0.0f) {
            World.GetCommands().Despawn(Entity);
            World.GetCommands().SpawnPrefab(core::PrefabPath::InGame("prefabs/spark.prefab.json"));
        }
    });
    if (!AnyEnemy) {
        World.GetCommands().SpawnPrefab(core::PrefabPath::InGame("prefabs/enemy.prefab.json"));
    }
}

using GateWorld = gameplay::GameWorld<
    world::Reads<gameplay::InteractionMessage>,
    world::Writes<MatchResource>,
    world::Sends<gameplay::MoverMoveRequest>>;

void OpenGates(GateWorld& World) {
    for (const gameplay::InteractionMessage& Interaction : World.ReadMessages<gameplay::InteractionMessage>()) {
        ++World.GetResource<MatchResource>().GatesOpened;
        World.SendRequest(gameplay::MoverMoveRequest{.Mover = Interaction.Target, .OffsetM = {0.0f, 2.0f, 0.0f}});
    }
}

class FieldGameModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "field";
    }
    void OnRegisterComponents(gameplay::GameComponentRegistrar& Components) override {
        Components.RegisterGameResource<MatchResource>();
        Components.RegisterComponent<EnemyComponent>();
    }
    void OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) override {
        Systems.Add({.Name = "field.count_host_ticks", .Stage = world::SystemStage::Gameplay}, CountHostTicks);
        Systems.Add(
            {.Name = "field.count_own_ticks",
             .Stage = world::SystemStage::Gameplay,
             .After = {"field.count_host_ticks"}},
            CountOwnTicks
        );
        Systems.Add({.Name = "field.run_wave", .Stage = world::SystemStage::Gameplay}, RunWave);
        Systems.Add(
            {.Name = "field.open_gates", .Stage = world::SystemStage::Gameplay, .After = {"field.count_own_ticks"}},
            OpenGates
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
        std::filesystem::create_directories(Root.Path / "tuning");
        std::ofstream(Root.Path / "tuning" / "input_bindings.json") << MoveBindings;
        std::ofstream(Root.Path / "prefabs" / "hero.prefab.json") << HeroPrefab;
        std::ofstream(Root.Path / "prefabs" / "enemy.prefab.json") << EnemyPrefab;
        std::ofstream(Root.Path / "prefabs" / "spark.prefab.json") << SparkPrefab;
        std::ofstream(Root.Path / "scenes" / "field.scene.json") << FieldScene;
        std::ofstream(Root.Path / "scenes" / "arena.scene.json") << FieldScene;
        std::ofstream(Root.Path / "scenes" / "yard.scene.json") << MakeFurnishedScene();
    }
};

enum class MachineClock : u8 { CountsTicks, RealTime };

[[nodiscard]] runtime::RuntimeConfig FieldConfig(
    const GameFolder& Game,
    const char* Name,
    std::string_view Scene,
    MachineClock Clock = MachineClock::CountsTicks
) {
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig(Name, Scene);
    Config.GameContentRootDirectory = Game.Root.Path.string();
    Config.SaveDirectory = (Game.Root.Path / Name).string();
    Config.DeterministicClock = Clock == MachineClock::CountsTicks;
    return Config;
}

[[nodiscard]] bool WaitsForAssets(const test::GameMachine& Machine) {
    const core::Json State = test::ValueOf(Machine.Engine.InspectSubsystem("runtime"));
    return *State.Find("scene_loading")->Find("stage")->AsString() != "Shown";
}

constexpr std::string_view Field = "game://scenes/field.scene.json";

}  // namespace

TEST_CASE("Two machines play one game, each steering its own character", "[runtime][multiplayer]") {
    const GameFolder Game;
    test::GameTable Net;
    test::GameMachine Host(std::make_unique<FieldGameModule>(), Ann, FieldConfig(Game, "plana-net-host", Field));
    test::GameMachine Guest(std::make_unique<FieldGameModule>(), Ben, FieldConfig(Game, "plana-net-guest", {}));
    Net.Running = {&Host, &Guest};
    Net.Host(Host);
    CHECK(Host.State().State == gameplay::MultiplayerState::Hosting);
    Net.Join(Guest);
    CHECK(Guest.State().State == gameplay::MultiplayerState::Connecting);
    REQUIRE(Net.RunUntil([&] {
        return Host.HasBothCharacters() && Guest.HasBothCharacters();
    }));
    CHECK(Guest.State().State == gameplay::MultiplayerState::Joined);
    CHECK(Guest.World().GetSceneName() == "field");

    const auto& GuestPlayer = Host.World().Get<gameplay::PlayerComponent>(runtime::FindPlayer(Host.World(), Ben));
    CHECK_FALSE(GuestPlayer.Slot.has_value());
    CHECK(Host.World().IsSteeredElsewhere(Host.CharacterOf(Ben)));
    CHECK_FALSE(Host.World().IsSteeredElsewhere(Host.CharacterOf(Ann)));
    Net.Run(20u);
    CHECK_FALSE(Guest.World().IsSteeredElsewhere(Guest.CharacterOf(Ben)));

    Guest.Stick = {1.0f, 0.0f};
    Net.Run(60u);
    const auto& SeenWalk = Host.World().Get<physics::CharacterControllerRuntimeComponent>(Host.CharacterOf(Ben));
    CHECK(SeenWalk.SpeedOverGroundMps > 1.0f);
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

    const auto CrateIn = [](const test::GameMachine& Seen) {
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

TEST_CASE("Rules written for one machine give one game on all of them", "[runtime][multiplayer]") {
    const GameFolder Game;
    test::GameTable Net;
    test::GameMachine Host(std::make_unique<FieldGameModule>(), Ann, FieldConfig(Game, "plana-net-host", Field));
    test::GameMachine Guest(std::make_unique<FieldGameModule>(), Ben, FieldConfig(Game, "plana-net-guest", {}));
    Net.Running = {&Host, &Guest};
    Net.Host(Host);
    Net.Join(Guest);
    REQUIRE(Net.RunUntil([&] {
        return Guest.HasBothCharacters();
    }));
    Net.Run(20u);

    const auto ListEnemies = [](const test::GameMachine& Seen) {
        std::set<core::Uuid> Enemies;
        Seen.World().Each<EnemyComponent>([&](world::EntityId Entity, const EnemyComponent&) {
            Enemies.insert(Seen.World().GetUuid(Entity));
        });
        return Enemies;
    };
    std::set<core::Uuid> MadeByHost;
    std::set<core::Uuid> SeenByGuest;
    for (u32 Tick = 0; Tick < 200u; ++Tick) {
        Net.Step();
        MadeByHost.merge(ListEnemies(Host));
        SeenByGuest.merge(ListEnemies(Guest));
        CHECK(ListEnemies(Guest).size() <= 1u);
    }
    CHECK(SeenByGuest.size() >= 3u);
    CHECK(std::ranges::includes(MadeByHost, SeenByGuest));
    usize Sparks = 0;
    Guest.World().Each<world::NameComponent>([&](world::EntityId, const world::NameComponent& Named) {
        Sparks += Named.Name == "Spark" ? 1u : 0u;
    });
    const usize EndedOnGuest = SeenByGuest.size() - ListEnemies(Guest).size();
    CHECK(Sparks >= EndedOnGuest);

    const auto GateOf = [](const test::GameMachine& Seen) {
        return Seen.World().Get<world::TransformComponent>(Seen.World().FindEntityByName("Gate")).Position.Y;
    };
    CHECK(GateOf(Host) < 1.01);
    Guest.KeysDown.Add(platform::KeyCode::KeyE);
    Net.Run(5u);
    Guest.KeysDown.Remove(platform::KeyCode::KeyE);
    Net.Run(60u);
    for (const test::GameMachine* const Each : {&Host, &Guest}) {
        CHECK(GateOf(*Each) > 2.98);
        CHECK(Each->World().TryGetResource<MatchResource>()->GatesOpened == 1u);
    }
}

TEST_CASE("A guest who comes back steers the character they left", "[runtime][multiplayer]") {
    const GameFolder Game;
    test::GameTable Net;
    test::GameMachine Host(std::make_unique<FieldGameModule>(), Ann, FieldConfig(Game, "plana-net-host", Field));
    auto Guest = std::make_unique<test::GameMachine>(
        std::make_unique<FieldGameModule>(),
        Ben,
        FieldConfig(Game, "plana-net-guest", std::string_view{})
    );
    Net.Running = {&Host, Guest.get()};
    Net.Host(Host);
    Net.Join(*Guest);
    REQUIRE(Net.RunUntil([&] {
        return Guest->HasBothCharacters();
    }));
    Net.Run(20u);
    Guest->Stick = {1.0f, 0.0f};
    Net.Run(60u);
    const world::EntityId Hero = Host.CharacterOf(Ben);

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

    test::GameMachine Again(std::make_unique<FieldGameModule>(), Ben, FieldConfig(Game, "plana-net-again", {}));
    Net.Running = {&Host, &Again};
    Net.Join(Again);
    REQUIRE(Net.RunUntil([&] {
        return IsConnected() && Again.HasBothCharacters();
    }));
    Net.Run(20u);
    CHECK(Host.CharacterOf(Ben) == Hero);
    CHECK(Again.PlaceOf(Ben).DistanceTo(Left) < 0.02);
    Again.Stick = {-1.0f, 0.0f};
    Net.Run(90u);
    CHECK(Host.PlaceOf(Ben).X < Left.X - 1.0);
}

TEST_CASE("Everyone plays the scene the host chooses", "[runtime][multiplayer]") {
    const GameFolder Game;
    test::GameTable Net;
    test::GameMachine Host(std::make_unique<FieldGameModule>(), Ann, FieldConfig(Game, "plana-net-host", Field));
    test::GameMachine Guest(std::make_unique<FieldGameModule>(), Ben, FieldConfig(Game, "plana-net-guest", {}));
    Net.Running = {&Host, &Guest};
    Net.Host(Host);
    Net.Join(Guest);
    REQUIRE(Net.RunUntil([&] {
        return Guest.HasBothCharacters();
    }));

    const gameplay::SceneLoadRequest Arena{.Path = core::ScenePath::InGame("scenes/arena.scene.json")};
    Guest.Engine.GetWorld().SendRequest(Arena);
    Net.Run(30u);
    CHECK(Guest.Engine.GetLoadedScenePath() == Field);
    CHECK(Host.Engine.GetLoadedScenePath() == Field);

    Host.Engine.GetWorld().SendRequest(Arena);
    REQUIRE(Net.RunUntil([&] {
        return Guest.Engine.GetLoadedScenePath() == Arena.Path.GetPath() && Guest.HasBothCharacters();
    }));
    CHECK(Host.HasBothCharacters());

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
    const GameFolder Game;
    test::GameTable Net;
    test::GameMachine Host(
        std::make_unique<FieldGameModule>(),
        Ann,
        FieldConfig(Game, "plana-net-host", Field, MachineClock::RealTime)
    );
    test::GameMachine Guest(
        std::make_unique<FieldGameModule>(),
        Ben,
        FieldConfig(Game, "plana-net-guest", {}, MachineClock::RealTime)
    );
    Net.Running = {&Host, &Guest};
    Net.Host(Host);
    Net.Join(Guest);
    const auto Pace = [] {
        std::this_thread::sleep_for(std::chrono::duration<f64>(1.0 / 60.0));
    };
    REQUIRE(Net.RunUntil([&] {
        Pace();
        return Host.HasBothCharacters() && Guest.HasBothCharacters();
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
            const bool Waits = InYard && WaitsForAssets(Guest);
            HeldFrames += Waits ? 1u : 0u;
            return InYard && !Waits && Host.HasBothCharacters() && Guest.HasBothCharacters();
        },
        3600u
    ));
    CHECK(HeldFrames > 10u);
    CHECK(Guest.State().State == gameplay::MultiplayerState::Joined);

    const auto Walk = [&](test::GameMachine& Who, core::Vec2 Stick) {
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

TEST_CASE("A joined machine that saves or loads is told that the host does it", "[multiplayer][save]") {
    const GameFolder Game;
    test::GameTable Net;
    test::GameMachine Host(std::make_unique<FieldGameModule>(), Ann, FieldConfig(Game, "plana-net-host", Field));
    test::GameMachine Guest(std::make_unique<FieldGameModule>(), Ben, FieldConfig(Game, "plana-net-guest", {}));
    Net.Running = {&Host, &Guest};
    Net.Host(Host);
    Net.Join(Guest);
    REQUIRE(Net.RunUntil([&] {
        return Guest.HasBothCharacters();
    }));
    const core::StringId Slot = core::StringId::FromText("slot");
    Guest.Engine.GetWorld().SendRequest(gameplay::SaveGameRequest{.Slot = Slot});
    Guest.Engine.GetWorld().SendRequest(gameplay::LoadGameRequest{.Slot = Slot});
    std::vector<gameplay::SaveSlotResultMessage> Answers;
    REQUIRE(Net.RunUntil([&] {
        std::ranges::copy(Guest.World().ReadMessages<gameplay::SaveSlotResultMessage>(), std::back_inserter(Answers));
        return Answers.size() >= 2u;
    }));
    REQUIRE(Answers.size() == 2u);
    CHECK(Answers[0].Operation == gameplay::SaveSlotOperation::Save);
    CHECK(Answers[1].Operation == gameplay::SaveSlotOperation::Load);
    for (const gameplay::SaveSlotResultMessage& Answer : Answers) {
        CHECK(Answer.Slot == Slot);
        CHECK(Answer.Error.contains("host"));
    }
}

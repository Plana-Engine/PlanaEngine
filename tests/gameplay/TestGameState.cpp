#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestRecordedLog.h"
#include "TestResult.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "plana/core/Json.h"
#include "plana/core/LogHistory.h"
#include "plana/core/Reflection.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/Player.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/platform/InputFrame.h"
#include "plana/platform/Platform.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

using plana::operator""_id;

namespace {

using namespace plana;

enum class FlowState : u8 {
    Menu,
    Playing,
    GameOver,
};

struct FlowLogResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;
    u32 MenuEntered = 0;
    u32 MenuExited = 0;
    u32 PlayingTicks = 0;
    u32 GameOverEntered = 0;
    u32 MenuEntitiesSeenOnExit = 0;
    u32 PlayingEntered = 0;
    u32 MenuEntitiesSeenOnEnterPlaying = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<FlowLogResource>("Test game resource: what the flow game's systems saw.")
                .Field("MenuEntered", &FlowLogResource::MenuEntered)
                .Field("MenuExited", &FlowLogResource::MenuExited)
                .Field("PlayingTicks", &FlowLogResource::PlayingTicks)
                .Field("GameOverEntered", &FlowLogResource::GameOverEntered)
                .Field("MenuEntitiesSeenOnExit", &FlowLogResource::MenuEntitiesSeenOnExit)
                .Field("PlayingEntered", &FlowLogResource::PlayingEntered)
                .Field("MenuEntitiesSeenOnEnterPlaying", &FlowLogResource::MenuEntitiesSeenOnEnterPlaying)
                .Build();
        return Descriptor;
    }
};

using StateWorld = gameplay::GameWorld<
    world::Reads<gameplay::GameStateResource, gameplay::DespawnOnExitComponent>,
    world::Writes<FlowLogResource>>;

void EnterMenu(StateWorld& World) {
    ++World.GetResource<FlowLogResource>().MenuEntered;
}

void ExitMenu(StateWorld& World) {
    FlowLogResource& Log = World.GetResource<FlowLogResource>();
    ++Log.MenuExited;
    World.Each<gameplay::DespawnOnExitComponent>([&Log](world::EntityId, const gameplay::DespawnOnExitComponent&) {
        ++Log.MenuEntitiesSeenOnExit;
    });
}

void EnterPlaying(StateWorld& World) {
    FlowLogResource& Log = World.GetResource<FlowLogResource>();
    ++Log.PlayingEntered;
    World.Each<gameplay::DespawnOnExitComponent>(
        [&Log](world::EntityId, const gameplay::DespawnOnExitComponent& Despawn) {
            if (Despawn.State == "Menu"_id) {
                ++Log.MenuEntitiesSeenOnEnterPlaying;
            }
        }
    );
}

void Play(StateWorld& World) {
    CHECK(World.GetResource<gameplay::GameStateResource>().IsIn(FlowState::Playing));
    ++World.GetResource<FlowLogResource>().PlayingTicks;
}

void EnterGameOver(StateWorld& World) {
    ++World.GetResource<FlowLogResource>().GameOverEntered;
}

class FlowGameModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "flow_game";
    }

    void OnRegisterComponents(gameplay::GameComponentRegistrar& Components) override {
        Components.RegisterGameState(FlowState::Menu);
        Components.RegisterGameResource<FlowLogResource>();
    }

    void OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) override {
        Systems.AddOnEnter(FlowState::Menu, {.Name = "flow_game.enter_menu"}, EnterMenu);
        Systems.AddOnExit(FlowState::Menu, {.Name = "flow_game.exit_menu"}, ExitMenu);
        Systems.AddOnEnter(FlowState::Playing, {.Name = "flow_game.enter_playing"}, EnterPlaying);
        Systems
            .AddInState(FlowState::Playing, {.Name = "flow_game.play", .Stage = world::SystemStage::PrePhysics}, Play);
        Systems.AddOnEnter(FlowState::GameOver, {.Name = "flow_game.enter_game_over"}, EnterGameOver);
    }
};

[[nodiscard]] const FlowLogResource& FlowLogOf(const runtime::Runtime& Engine) {
    const auto* Log = std::as_const(Engine.GetWorld()).TryGetResource<FlowLogResource>();
    REQUIRE(Log != nullptr);
    return *Log;
}

}  // namespace

TEST_CASE(
    "Game state: OnEnter, OnExit and InState systems follow the state, DespawnOnExit entities leave with it",
    "[gameplay][runtime]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    FlowGameModule Module;
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-game-state");
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config, &Module));
    world::World& LiveWorld = Engine.GetWorld();

    const auto* State = std::as_const(LiveWorld).TryGetResource<gameplay::GameStateResource>();
    REQUIRE(State != nullptr);
    CHECK(State->States == std::vector<core::StringId>{"Menu"_id, "Playing"_id, "GameOver"_id});
    CHECK(State->Current.IsEmpty());

    LiveWorld.AddOrReplace<gameplay::GameStartComponent>(LiveWorld.Spawn("GameStart"));
    const world::EntityId MenuCamera = LiveWorld.Spawn("MenuCamera");
    LiveWorld.AddOrReplace<gameplay::DespawnOnExitComponent>(MenuCamera).State = "Menu"_id;
    const world::EntityId Level = LiveWorld.Spawn("Level");
    LiveWorld.AddOrReplace<gameplay::DespawnOnExitComponent>(Level).State = "GameOver"_id;

    REQUIRE(Engine.StepFrame());
    CHECK(State->Current == "Menu"_id);
    CHECK(State->Entered == "Menu"_id);
    CHECK(State->Exited.IsEmpty());
    CHECK(FlowLogOf(Engine).MenuEntered == 1);
    REQUIRE(Engine.StepFrame());
    CHECK(State->Entered.IsEmpty());
    CHECK(FlowLogOf(Engine).MenuEntered == 1);
    CHECK(FlowLogOf(Engine).PlayingTicks == 0);

    LiveWorld.SendRequest(gameplay::ChangeGameState(FlowState::Playing));
    REQUIRE(Engine.StepFrame());
    CHECK(State->Current == "Playing"_id);
    CHECK(State->Exited == "Menu"_id);
    CHECK(FlowLogOf(Engine).MenuExited == 1);
    CHECK(FlowLogOf(Engine).MenuEntitiesSeenOnExit == 2);
    CHECK_FALSE(LiveWorld.IsAlive(MenuCamera));
    CHECK(LiveWorld.IsAlive(Level));
    CHECK(FlowLogOf(Engine).PlayingEntered == 1);
    CHECK(FlowLogOf(Engine).MenuEntitiesSeenOnEnterPlaying == 0);
    CHECK(FlowLogOf(Engine).PlayingTicks == 0);
    REQUIRE(Engine.StepFrame());
    CHECK(FlowLogOf(Engine).PlayingTicks == 1);

    REQUIRE(LiveWorld.SendRequestJson("GameStateChangeRequest", {{"next", "Paused"}}));
    REQUIRE(Engine.StepFrame());
    CHECK(State->Current == "Playing"_id);
    LiveWorld.SendRequest(gameplay::ChangeGameState(FlowState::Playing));
    REQUIRE(Engine.StepFrame());
    CHECK(State->Exited == "Playing"_id);
    CHECK(State->Entered == "Playing"_id);
    CHECK(FlowLogOf(Engine).PlayingEntered == 2);
    CHECK(FlowLogOf(Engine).PlayingTicks == 3);
    LiveWorld.SendRequest(gameplay::ChangeGameState(FlowState::Menu));
    REQUIRE(LiveWorld.SendRequestJson("GameStateChangeRequest", {{"next", "GameOver"}}));
    REQUIRE(Engine.StepFrame());
    CHECK(State->Current == "GameOver"_id);
    CHECK(FlowLogOf(Engine).GameOverEntered == 1);
    CHECK(FlowLogOf(Engine).MenuEntered == 1);

    LiveWorld.SendRequest(gameplay::ChangeGameState(FlowState::Menu));
    REQUIRE(Engine.StepFrame());
    CHECK(FlowLogOf(Engine).MenuEntered == 2);
    CHECK_FALSE(LiveWorld.IsAlive(Level));

    Engine.Shutdown();
}

TEST_CASE("Game state: a request before the first tick enters the requested state instead", "[gameplay][runtime]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    FlowGameModule Module;
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-game-state-first-request");
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config, &Module));
    world::World& LiveWorld = Engine.GetWorld();
    const auto* State = std::as_const(LiveWorld).TryGetResource<gameplay::GameStateResource>();
    REQUIRE(State != nullptr);

    LiveWorld.SendRequest(gameplay::ChangeGameState(FlowState::Playing));
    REQUIRE(Engine.StepFrame());
    CHECK(State->Current == "Playing"_id);
    CHECK(State->Entered == "Playing"_id);
    CHECK(State->Exited.IsEmpty());
    CHECK(FlowLogOf(Engine).PlayingEntered == 1);
    CHECK(FlowLogOf(Engine).MenuEntered == 0);
    CHECK(FlowLogOf(Engine).MenuExited == 0);
    REQUIRE(Engine.StepFrame());
    CHECK(State->Entered.IsEmpty());
    CHECK(FlowLogOf(Engine).PlayingTicks == 1);

    FlowGameModule UnknownModule;
    runtime::RuntimeConfig UnknownConfig = test::MakeHeadlessConfig("plana-game-state-first-unknown");
    runtime::Runtime UnknownEngine;
    REQUIRE(UnknownEngine.Initialize(UnknownConfig, &UnknownModule));
    world::World& UnknownWorld = UnknownEngine.GetWorld();
    UnknownWorld.AddOrReplace<gameplay::GameStartComponent>(UnknownWorld.Spawn("GameStart"));
    REQUIRE(UnknownWorld.SendRequestJson("GameStateChangeRequest", {{"next", "Paused"}}));
    REQUIRE(UnknownEngine.StepFrame());
    const auto* UnknownState = std::as_const(UnknownWorld).TryGetResource<gameplay::GameStateResource>();
    REQUIRE(UnknownState != nullptr);
    CHECK(UnknownState->Current == "Menu"_id);
    CHECK(FlowLogOf(UnknownEngine).MenuEntered == 1);

    UnknownEngine.Shutdown();
    Engine.Shutdown();
}

TEST_CASE("Game state: a player's character stops when the state that moved it ends", "[gameplay][runtime]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    FlowGameModule Module;
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-game-state-stop");
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config, &Module));
    world::World& World = Engine.GetWorld();
    const auto AddWalker = [&World](const char* Name) {
        const world::EntityId Walker = World.Spawn(Name);
        World.AddOrReplace<world::TransformComponent>(Walker);
        World.AddOrReplace<physics::CharacterControllerComponent>(Walker);
        World.AddOrReplace<physics::CharacterMoveInputComponent>(Walker) =
            physics::CharacterMoveInputComponent{.MoveInput = {0.0f, 1.0f}, .Crouch = true};
        return Walker;
    };
    const world::EntityId Hero = AddWalker("Hero");
    const world::EntityId Npc = AddWalker("Npc");
    World.AddOrReplace<gameplay::PlayerComponent>(World.Spawn("Player")).Controlled = World.MakeRef(Hero);
    World.SendRequest(gameplay::ChangeGameState(FlowState::Playing));
    REQUIRE(Engine.StepFrame());
    World.Get<physics::CharacterMoveInputComponent>(Hero).MoveInput = core::Vec2{0.0f, 1.0f};
    REQUIRE(Engine.StepFrame());
    CHECK(World.Get<physics::CharacterMoveInputComponent>(Hero).MoveInput.y == 1.0f);

    World.SendRequest(gameplay::ChangeGameState(FlowState::GameOver));
    REQUIRE(Engine.StepFrame());
    CHECK(World.Get<physics::CharacterMoveInputComponent>(Hero).MoveInput == core::Vec2{0.0f, 0.0f});
    CHECK_FALSE(World.Get<physics::CharacterMoveInputComponent>(Hero).Crouch);
    CHECK(World.Get<physics::CharacterMoveInputComponent>(Npc).MoveInput.y == 1.0f);
    Engine.Shutdown();
}

TEST_CASE("Game state: a new level without a GameStart enters no state until the game asks", "[gameplay][runtime]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    FlowGameModule Module;
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-game-state-new-level");
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config, &Module));
    world::World& LiveWorld = Engine.GetWorld();
    const auto* State = std::as_const(LiveWorld).TryGetResource<gameplay::GameStateResource>();
    REQUIRE(State != nullptr);
    LiveWorld.AddOrReplace<gameplay::GameStartComponent>(LiveWorld.Spawn("GameStart"));
    REQUIRE(Engine.StepFrame());
    REQUIRE(State->Current == "Menu"_id);

    Engine.ClearWorldScene("empty");
    REQUIRE(Engine.StepFrames(3) == 3);
    CHECK(State->Current.IsEmpty());
    CHECK(FlowLogOf(Engine).MenuEntered == 0);

    LiveWorld.SendRequest(gameplay::ChangeGameState(FlowState::Playing));
    REQUIRE(Engine.StepFrame());
    CHECK(State->Current == "Playing"_id);
    CHECK(FlowLogOf(Engine).PlayingEntered == 1);
    Engine.Shutdown();
}

TEST_CASE("Game state registration and state systems refuse what cannot work", "[gameplay][guardrails]") {
    world::World TargetWorld;
    CHECK(gameplay::SetGameStates(TargetWorld, {}, "Menu"_id).error().Code == core::ErrorCode::InvalidData);
    CHECK(
        gameplay::SetGameStates(TargetWorld, {"Menu"_id, "Menu"_id}, "Menu"_id).error().Code ==
        core::ErrorCode::InvalidData
    );
    CHECK(gameplay::SetGameStates(TargetWorld, {"Menu"_id}, "Playing"_id).error().Code == core::ErrorCode::InvalidData);
    REQUIRE(gameplay::SetGameStates(TargetWorld, {"Menu"_id, "Playing"_id, "GameOver"_id}, "Menu"_id));
    CHECK(gameplay::SetGameStates(TargetWorld, {"Menu"_id}, "Menu"_id).error().Code == core::ErrorCode::Refused);

    void (*const Run)(StateWorld&) = [](StateWorld&) {};
    world::SystemScheduler Systems;
    gameplay::GameSystemRegistrar Stateless(Systems, "flow_game.");
    Stateless.AddInState(FlowState::Playing, {.Name = "flow_game.play", .Stage = world::SystemStage::Input}, Run);
    CHECK(test::FailureMessage(Stateless.Status()).find("RegisterGameState") != std::string::npos);

    const auto* const States = std::as_const(TargetWorld).TryGetResource<gameplay::GameStateResource>();
    gameplay::GameSystemRegistrar InTransition(Systems, "flow_game.", States);
    InTransition.Add({.Name = "flow_game.late", .Stage = world::SystemStage::StateTransition}, Run);
    CHECK(test::FailureMessage(InTransition.Status()).find("AddOnEnter") != std::string::npos);

    gameplay::GameSystemRegistrar Registrar(Systems, "flow_game.", States);
    Registrar.AddOnExit(FlowState::Menu, {.Name = "flow_game.exit_menu"}, Run);
    Registrar.AddInState(FlowState::Playing, {.Name = "flow_game.play", .Stage = world::SystemStage::PrePhysics}, Run);
    REQUIRE(Registrar.Status());
}

TEST_CASE(
    "A SceneLoadRequest loads the scene again once the tick ends; the state survives and NextState follows",
    "[gameplay][runtime]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    FlowGameModule Module;
    runtime::RuntimeConfig Config =
        test::MakeHeadlessConfig("plana-scene-load", "engine://scenes/default_sandbox.scene.json");
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config, &Module));
    world::World& LiveWorld = Engine.GetWorld();
    const auto* State = std::as_const(LiveWorld).TryGetResource<gameplay::GameStateResource>();
    REQUIRE(State != nullptr);
    const std::string ScenePath = Engine.GetLoadedScenePath();
    REQUIRE_FALSE(ScenePath.empty());

    REQUIRE(Engine.StepFrame());
    LiveWorld.SendRequest(gameplay::ChangeGameState(FlowState::Playing));
    REQUIRE(Engine.StepFrame());
    CHECK(State->Current == "Playing"_id);

    const auto CountWarnings = [&](u64 After) {
        const core::LogHistoryReadResult Logs = Engine.GetLogHistory().Read(After, core::LogLevel::Warn, 64);
        return std::ranges::count_if(Logs.Entries, [](const core::LogHistoryEntry& Entry) {
            return Entry.Message.find("SceneLoadRequests in one tick") != std::string::npos;
        });
    };
    const world::EntityId Spill = LiveWorld.Spawn("Spill");
    const u64 SingleStart = Engine.GetLogHistory().GetLastSequence();
    REQUIRE(LiveWorld.SendRequestJson("SceneLoadRequest", {{"next_state", "GameOver"}}));
    REQUIRE(Engine.StepFrame());
    CHECK(CountWarnings(SingleStart) == 0);
    CHECK_FALSE(LiveWorld.IsAlive(Spill));
    CHECK(Engine.GetLoadedScenePath() == ScenePath);
    CHECK(State->Current == "Playing"_id);
    CHECK(FlowLogOf(Engine).GameOverEntered == 0);
    REQUIRE(Engine.StepFrame());
    CHECK(State->Current == "GameOver"_id);
    CHECK(FlowLogOf(Engine).GameOverEntered == 1);

    const world::EntityId Kept = LiveWorld.Spawn("Kept");
    LiveWorld.SendRequest(
        gameplay::SceneLoadRequest{
            .Path = core::ScenePath("engine://scenes/missing.scene.json"),
            .NextState = "Menu"_id
        }
    );
    REQUIRE(Engine.StepFrame());
    REQUIRE(Engine.StepFrame());
    CHECK(LiveWorld.IsAlive(Kept));
    CHECK(State->Current == "GameOver"_id);
    CHECK(Engine.GetLoadedScenePath() == ScenePath);

    const u64 DoubleStart = Engine.GetLogHistory().GetLastSequence();
    LiveWorld.SendRequest(gameplay::SceneLoadRequest{.Path = core::ScenePath("engine://scenes/missing.scene.json")});
    LiveWorld.SendRequest(gameplay::SceneLoadRequest{.NextState = "Menu"_id});
    REQUIRE(Engine.StepFrame());
    REQUIRE(Engine.StepFrame());
    CHECK(CountWarnings(DoubleStart) == 1);
    CHECK_FALSE(LiveWorld.IsAlive(Kept));
    CHECK(State->Current == "Menu"_id);

    LiveWorld.SendRequest(gameplay::ChangeGameState(FlowState::Playing));
    REQUIRE(Engine.StepFrame());
    CHECK(State->Current == "Playing"_id);
    REQUIRE(Engine.LoadScene(ScenePath));
    CHECK(State->Current.IsEmpty());
    LiveWorld.AddOrReplace<gameplay::GameStartComponent>(LiveWorld.Spawn("GameStart"));
    REQUIRE(Engine.StepFrame());
    CHECK(State->Current == "Menu"_id);

    Engine.ClearWorldScene();
    CHECK(State->Current.IsEmpty());
    const world::EntityId Lone = LiveWorld.Spawn("Lone");
    LiveWorld.SendRequest(gameplay::SceneLoadRequest{});
    REQUIRE(Engine.StepFrame());
    CHECK(LiveWorld.IsAlive(Lone));

    Engine.Shutdown();
}

namespace {

enum class PauseFlowState : u8 {
    Playing,
};
enum class PauseState : u8 {
    Paused,
};

struct PauseLogResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;
    u32 PlayTicks = 0;
    u32 MenuTicks = 0;
    u32 OtherTicks = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<PauseLogResource>("Test game resource: ticks each pause game system ran.")
                .Field("PlayTicks", &PauseLogResource::PlayTicks)
                .Field("MenuTicks", &PauseLogResource::MenuTicks)
                .Field("OtherTicks", &PauseLogResource::OtherTicks)
                .Build();
        return Descriptor;
    }
};

using PauseWorld = gameplay::GameWorld<
    world::Reads<gameplay::GameStateResource, gameplay::PlayerInputs, world::FixedTime>,
    world::Writes<PauseLogResource>,
    world::Sends<gameplay::GamePauseRequest>>;

void PlayUntilPaused(PauseWorld& World) {
    ++World.GetResource<PauseLogResource>().PlayTicks;
    if (World.GetResource<gameplay::PlayerInputs>().Slots[0].WasActionPressed("jump"_id)) {
        World.SendRequest(gameplay::PauseGame(PauseState::Paused));
    }
}

void RunPauseMenu(PauseWorld& World) {
    ++World.GetResource<PauseLogResource>().MenuTicks;
    CHECK(World.GetResource<world::FixedTime>().DeltaSec == 0.0f);
    if (World.GetResource<gameplay::PlayerInputs>().Slots[0].WasActionPressed("interact"_id)) {
        World.SendRequest(gameplay::ResumeGame());
    }
}

void CountOtherTick(PauseWorld& World) {
    ++World.GetResource<PauseLogResource>().OtherTicks;
}

class PauseGameModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "pause_game";
    }

    void OnRegisterComponents(gameplay::GameComponentRegistrar& Components) override {
        Components.RegisterGameState(PauseFlowState::Playing);
        Components.RegisterPauseState<PauseState>();
        Components.RegisterGameResource<PauseLogResource>();
    }

    void OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) override {
        Systems.AddInState(
            PauseFlowState::Playing,
            {.Name = "pause_game.play", .Stage = world::SystemStage::Input},
            PlayUntilPaused
        );
        Systems.AddInState(
            PauseState::Paused,
            {.Name = "pause_game.menu", .Stage = world::SystemStage::Input},
            RunPauseMenu
        );
        Systems.Add({.Name = "pause_game.always", .Stage = world::SystemStage::PrePhysics}, CountOtherTick);
    }
};

constexpr std::string_view PauseScenePath = "game://scenes/pause.scene.json";
constexpr std::string_view PauseScene = R"({
  "schema_version": 5,
  "scene_name": "pause",
  "entities": [
    {"uuid": "00000000-0000-4000-8000-00000000000a", "name": "GameStart", "components": {"GameStart": {}}}
  ]
})";

struct PauseSession {
    test::ScopedTemporaryDirectory GameRoot{"plana_pause_game"};
    PauseGameModule Module;
    runtime::Runtime Engine;
    world::EntityId Crate{};

    explicit PauseSession(std::string_view Name) {
        runtime::RuntimeConfig Config = test::MakeHeadlessConfig(Name);
        std::filesystem::create_directories(GameRoot.Path / "scenes");
        std::ofstream(GameRoot.Path / "scenes" / "pause.scene.json", std::ios::binary) << PauseScene;
        Config.InitialScenePath = PauseScenePath;
        Config.GameContentRootDirectory = GameRoot.Path.string();
        REQUIRE(Engine.Initialize(Config, &Module));
        REQUIRE(Engine.PatchTuning(
            "input_bindings",
            {{"contexts", {{"Default", {{"actions", {{"jump", {"Space"}}, {"interact", {"KeyE"}}}}}}}}}
        ));
        world::World& LiveWorld = Engine.GetWorld();
        Crate = LiveWorld.Spawn("Crate");
        LiveWorld.AddOrReplace<world::TransformComponent>(
            Crate,
            world::TransformComponent{.Position = core::WorldPosition64{0.0, 100.0, 0.0}}
        );
        LiveWorld.AddOrReplace<physics::ColliderComponent>(Crate);
        LiveWorld.AddOrReplace<physics::RigidBodyComponent>(Crate).MotionKind = physics::BodyMotionKind::Dynamic;
        REQUIRE(Engine.StepFrame());
    }

    void Press(platform::KeyCode Key) {
        platform::InputFrame Frame{};
        Frame.SetKeyDown(Key, true);
        Engine.GetPlatform().InjectInput(Frame);
        REQUIRE(Engine.StepFrame());
        Engine.GetPlatform().InjectInput(platform::InputFrame{});
        REQUIRE(Engine.StepFrame());
    }

    [[nodiscard]] PauseLogResource& Log() {
        auto* Found = Engine.GetWorld().TryGetResource<PauseLogResource>();
        REQUIRE(Found != nullptr);
        return *Found;
    }

    [[nodiscard]] f64 CrateY() const {
        return Engine.GetWorld().Get<world::TransformComponent>(Crate).Position.Y;
    }
};

}  // namespace

TEST_CASE("A paused game state stops the game while its own systems and the frame clock go on", "[gameplay][runtime]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    PauseSession Session("plana-game-pause");
    runtime::Runtime& Engine = Session.Engine;
    REQUIRE(Engine.StepFrames(5) == 5);
    CHECK_FALSE(Engine.IsGamePaused());

    Session.Press(platform::KeyCode::Space);
    REQUIRE(Engine.IsGamePaused());
    CHECK_FALSE(Engine.IsSimulationPaused());
    const f64 HeldY = Session.CrateY();
    const u32 PlayTicks = Session.Log().PlayTicks;
    const u32 MenuTicks = Session.Log().MenuTicks;
    const u32 OtherTicks = Session.Log().OtherTicks;
    REQUIRE(Engine.StepFrames(10) == 10);
    CHECK(Session.CrateY() == HeldY);
    CHECK(Session.Log().PlayTicks == PlayTicks);
    CHECK(Session.Log().OtherTicks == OtherTicks);
    CHECK(Session.Log().MenuTicks == MenuTicks + 10);
    const auto* Tick = std::as_const(Engine.GetWorld()).TryGetResource<world::FixedTime>();
    REQUIRE(Tick != nullptr);
    CHECK(Tick->IsPaused());
    CHECK(Tick->IsPausedByGame());
    CHECK(Tick->RealTime);
    const auto* Frame = std::as_const(Engine.GetWorld()).TryGetResource<world::FrameTime>();
    REQUIRE(Frame != nullptr);
    CHECK(Frame->DeltaSec > 0.0);
    CHECK(Frame->GameDeltaSec == 0.0);
    CHECK(Frame->InterpolationAlpha == 1.0);
    CHECK(Engine.Inspect()["game_paused"] == true);
    CHECK(Engine.Inspect()["simulation_paused"] == false);

    Session.Press(platform::KeyCode::KeyE);
    CHECK_FALSE(Engine.IsGamePaused());
    REQUIRE(Engine.StepFrames(3) == 3);
    CHECK(Session.CrateY() < HeldY);
    CHECK(Session.Log().PlayTicks > PlayTicks);
    CHECK_FALSE(Tick->IsPausedByGame());
    Engine.Shutdown();
}

TEST_CASE("The pause of the game and the pause of tools do not end each other", "[gameplay][runtime]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    PauseSession Session("plana-two-pauses");
    runtime::Runtime& Engine = Session.Engine;
    Session.Press(platform::KeyCode::Space);
    REQUIRE(Engine.IsGamePaused());

    Engine.SetSimulationPaused(true);
    const f64 HeldY = Session.CrateY();
    const u32 MenuTicks = Session.Log().MenuTicks;
    REQUIRE(Engine.StepFrames(4) == 4);
    CHECK(Session.Log().MenuTicks == MenuTicks);
    Engine.RequestSimulationStep(1);
    REQUIRE(Engine.StepFrames(3) == 3);
    CHECK(Session.Log().MenuTicks == MenuTicks + 1);
    CHECK(Session.CrateY() == HeldY);

    Engine.SetSimulationPaused(false);
    REQUIRE(Engine.StepFrames(2) == 2);
    CHECK(Engine.IsGamePaused());
    CHECK(Session.Log().MenuTicks == MenuTicks + 3);
    CHECK(Session.CrateY() == HeldY);

    Engine.SetSimulationPaused(true);
    Engine.GetWorld().SendRequest(gameplay::ResumeGame());
    REQUIRE(Engine.StepFrames(3) == 3);
    CHECK(Engine.IsGamePaused());
    CHECK(Engine.IsSimulationPaused());
    CHECK(Session.CrateY() == HeldY);
    Engine.SetSimulationPaused(false);
    REQUIRE(Engine.StepFrames(3) == 3);
    CHECK_FALSE(Engine.IsGamePaused());
    CHECK(Session.CrateY() < HeldY);
    Engine.Shutdown();
}

TEST_CASE(
    "A replay pauses and resumes where the recorded game did, whatever state it starts from",
    "[gameplay][replay]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    PauseSession Session("plana-game-pause-replay");
    runtime::Runtime& Engine = Session.Engine;
    Engine.GetWorld().SendRequest(gameplay::SceneLoadRequest{.Path = core::ScenePath(PauseScenePath)});
    REQUIRE(Engine.StepFrame());
    REQUIRE(Engine.StepFrames(5) == 5);
    Session.Press(platform::KeyCode::Space);
    REQUIRE(Engine.StepFrames(7) == 7);
    Engine.SetSimulationPaused(true);
    REQUIRE(Engine.StepFrames(3) == 3);
    Engine.SetSimulationPaused(false);
    Session.Press(platform::KeyCode::KeyE);
    REQUIRE(Engine.StepFrames(5) == 5);
    const u32 RecordedPlayTicks = Session.Log().PlayTicks;
    const u32 RecordedMenuTicks = Session.Log().MenuTicks;
    const core::Result<core::Json> Recording = Engine.BuildReplay();
    REQUIRE(Recording);
    CHECK((*Recording)["start_game_state"] == "Playing");
    const u64 Ticks = (*Recording)["tick_count"].AsU64().value_or(0);

    Session.Press(platform::KeyCode::Space);
    REQUIRE(Engine.IsGamePaused());
    Session.Log().PlayTicks = 0;
    Session.Log().MenuTicks = 0;
    REQUIRE(Engine.StartReplay(*Recording));
    REQUIRE(Engine.StepFrames(Ticks) == Ticks);
    CHECK(Engine.InspectReplay()["phase"] == "finished");
    CHECK(Engine.InspectReplay()["result"]["matches"] == true);
    CHECK_FALSE(Engine.IsGamePaused());
    CHECK(Session.Log().PlayTicks == RecordedPlayTicks);
    CHECK(Session.Log().MenuTicks == RecordedMenuTicks);

    Engine.SetSimulationPaused(false);
    Session.Press(platform::KeyCode::Space);
    REQUIRE(Engine.IsGamePaused());
    REQUIRE(Engine.LoadScene(PauseScenePath));
    CHECK_FALSE(Engine.IsGamePaused());
    REQUIRE(Engine.StepFrames(4) == 4);
    const core::Result<core::Json> FreshRecording = Engine.BuildReplay();
    REQUIRE(FreshRecording);
    CHECK((*FreshRecording)["start_game_state"] == "");
    const u64 FreshTicks = (*FreshRecording)["tick_count"].AsU64().value_or(0);
    Session.Press(platform::KeyCode::Space);
    REQUIRE(Engine.IsGamePaused());
    REQUIRE(Engine.StartReplay(*FreshRecording));
    REQUIRE(Engine.StepFrames(FreshTicks) == FreshTicks);
    CHECK(Engine.InspectReplay()["result"]["matches"] == true);
    CHECK_FALSE(Engine.IsGamePaused());
    Engine.Shutdown();
}

TEST_CASE(
    "A state screen needs a registered state, a file, and is the only one of its state",
    "[gameplay][guardrails]"
) {
    world::World TargetWorld;
    const core::UiScreenPath Screen("game://ui/title.ui.json");
    CHECK(
        test::FailureMessage(gameplay::SetStateScreen(TargetWorld, "Title"_id, Screen)).contains("RegisterGameState")
    );
    REQUIRE(gameplay::SetGameStates(TargetWorld, {"Playing"_id, "Title"_id}, "Playing"_id));
    CHECK(test::FailureMessage(gameplay::SetStateScreen(TargetWorld, "Titel"_id, Screen)).contains("'Titel'"));
    CHECK_FALSE(gameplay::SetStateScreen(TargetWorld, "Title"_id, {}));
    REQUIRE(gameplay::SetStateScreen(TargetWorld, "Title"_id, Screen));
    CHECK(test::FailureMessage(gameplay::SetStateScreen(TargetWorld, "Title"_id, Screen)).contains("already"));
}

TEST_CASE("Pause states need a game state and names of their own", "[gameplay][guardrails]") {
    world::World TargetWorld;
    CHECK(
        test::FailureMessage(gameplay::SetPauseStates(TargetWorld, {"Menu"_id})).find("RegisterGameState") !=
        std::string::npos
    );
    REQUIRE(gameplay::SetGameStates(TargetWorld, {"Playing"_id, "Title"_id}, "Playing"_id));
    CHECK(
        test::FailureMessage(gameplay::SetPauseStates(TargetWorld, {"Title"_id})).find("'Title'") != std::string::npos
    );
    CHECK_FALSE(gameplay::SetPauseStates(TargetWorld, {}));
    REQUIRE(gameplay::SetPauseStates(TargetWorld, {"Menu"_id}));
    CHECK_FALSE(gameplay::SetPauseStates(TargetWorld, {"Settings"_id}));
    const auto* State = std::as_const(TargetWorld).TryGetResource<gameplay::GameStateResource>();
    REQUIRE(State != nullptr);
    CHECK(State->PauseStates == std::vector<core::StringId>{"Menu"_id});
    CHECK_FALSE(State->IsPaused());
}

TEST_CASE("A DespawnOnExit that names no state of the game says so", "[gameplay][runtime]") {
    const test::ScopedConsoleSilence Quiet;
    FlowGameModule Module;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-despawn-on-exit-test"), &Module));
    world::World& World = Engine.GetWorld();
    World.AddOrReplace<gameplay::GameStartComponent>(World.Spawn("GameStart"));
    const world::EntityId Misspelled = World.Spawn("Misspelled");
    World.AddOrReplace<gameplay::DespawnOnExitComponent>(Misspelled).State = "Meun"_id;
    const world::EntityId Later = World.Spawn("Later");
    World.AddOrReplace<gameplay::DespawnOnExitComponent>(Later).State = "Playing"_id;
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    test::RecordedLog Log(core::LogCategory::Gameplay, core::LogLevel::Error);
    World.SendRequest(gameplay::ChangeGameState(FlowState::Playing));
    REQUIRE(Engine.StepFrames(3) == 3ULL);
    CHECK(Log.Count(World.GetUuid(Misspelled).ToString(), "'Meun'") == 1);
    CHECK(Log.Count("DespawnOnExit", "") == 1);
}

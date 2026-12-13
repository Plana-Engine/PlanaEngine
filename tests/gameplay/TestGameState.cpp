// Game flow state (plana/gameplay/GameState.h): a game's state enum, systems that run in one state or on entering and
// leaving it, DespawnOnExit entities, and state changes by request.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestResult.h"
#include "TestRuntimeConfig.h"
#include "plana/core/Json.h"
#include "plana/core/LogHistory.h"
#include "plana/core/Reflection.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/Player.h"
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

// What ran: entering and leaving the menu, ticks played, and the menu entities its OnExit system still saw.
struct FlowLogResource {
    static constexpr std::string_view ResourceName = "FlowLog";
    u32 MenuEntered = 0;
    u32 MenuExited = 0;
    u32 PlayingTicks = 0;
    u32 GameOverEntered = 0;
    u32 MenuEntitiesSeenOnExit = 0;
    u32 PlayingEntered = 0;
    u32 MenuEntitiesSeenOnEnterPlaying = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<FlowLogResource>("FlowLog", "Test game resource: what the flow game's systems saw.")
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

    core::Result<void> OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) override {
        if (core::Result<void> Added =
                Systems.AddOnEnter<StateWorld>(FlowState::Menu, {.Name = "flow_game.enter_menu"}, EnterMenu);
            !Added) {
            return Added;
        }
        if (core::Result<void> Added =
                Systems.AddOnExit<StateWorld>(FlowState::Menu, {.Name = "flow_game.exit_menu"}, ExitMenu);
            !Added) {
            return Added;
        }
        if (core::Result<void> Added =
                Systems.AddOnEnter<StateWorld>(FlowState::Playing, {.Name = "flow_game.enter_playing"}, EnterPlaying);
            !Added) {
            return Added;
        }
        if (core::Result<void> Added = Systems.AddInState<StateWorld>(
                FlowState::Playing,
                {.Name = "flow_game.play", .Stage = world::SystemStage::PrePhysics},
                Play
            );
            !Added) {
            return Added;
        }
        return Systems
            .AddOnEnter<StateWorld>(FlowState::GameOver, {.Name = "flow_game.enter_game_over"}, EnterGameOver);
    }
};

// The flow game's log in a running engine.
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
    Config.GameModule = &Module;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    world::World& LiveWorld = Engine.GetWorld();

    const auto* State = std::as_const(LiveWorld).TryGetResource<gameplay::GameStateResource>();
    REQUIRE(State != nullptr);
    CHECK(State->States == std::vector<core::StringId>{"Menu"_id, "Playing"_id, "GameOver"_id});
    CHECK(State->Current.IsEmpty());

    // Something that exists only in the menu, and something that stays.
    const world::EntityId MenuCamera = LiveWorld.Spawn("MenuCamera");
    LiveWorld.AddOrReplace<gameplay::DespawnOnExitComponent>(MenuCamera).State = "Menu"_id;
    const world::EntityId Level = LiveWorld.Spawn("Level");
    LiveWorld.AddOrReplace<gameplay::DespawnOnExitComponent>(Level).State = "GameOver"_id;

    // The first tick enters the initial state.
    REQUIRE(Engine.StepFrame());
    CHECK(State->Current == "Menu"_id);
    CHECK(State->Entered == "Menu"_id);
    CHECK(State->Exited.IsEmpty());
    CHECK(FlowLogOf(Engine).MenuEntered == 1);
    REQUIRE(Engine.StepFrame());
    CHECK(State->Entered.IsEmpty());
    CHECK(FlowLogOf(Engine).MenuEntered == 1);
    CHECK(FlowLogOf(Engine).PlayingTicks == 0);

    // Leaving the menu: its OnExit system still sees its entities, then they go; the other state's stay.
    LiveWorld.SendRequest(gameplay::ChangeGameState(FlowState::Playing));
    REQUIRE(Engine.StepFrame());
    CHECK(State->Current == "Playing"_id);
    CHECK(State->Exited == "Menu"_id);
    CHECK(FlowLogOf(Engine).MenuExited == 1);
    CHECK(FlowLogOf(Engine).MenuEntitiesSeenOnExit == 2);
    CHECK_FALSE(LiveWorld.IsAlive(MenuCamera));
    CHECK(LiveWorld.IsAlive(Level));
    // The state entered never sees them: they are gone before its OnEnter systems run.
    CHECK(FlowLogOf(Engine).PlayingEntered == 1);
    CHECK(FlowLogOf(Engine).MenuEntitiesSeenOnEnterPlaying == 0);
    // The tick that changed state ran its systems in the old state; the next tick plays.
    CHECK(FlowLogOf(Engine).PlayingTicks == 0);
    REQUIRE(Engine.StepFrame());
    CHECK(FlowLogOf(Engine).PlayingTicks == 1);

    // An unknown state is refused; the same state changes nothing; of two requests in one tick the last wins.
    REQUIRE(LiveWorld.SendRequestJson("GameStateChangeRequest", {{"next", "Paused"}}));
    REQUIRE(Engine.StepFrame());
    CHECK(State->Current == "Playing"_id);
    LiveWorld.SendRequest(gameplay::ChangeGameState(FlowState::Playing));
    REQUIRE(Engine.StepFrame());
    CHECK(State->Exited.IsEmpty());
    CHECK(FlowLogOf(Engine).PlayingTicks == 3);
    LiveWorld.SendRequest(gameplay::ChangeGameState(FlowState::Menu));
    REQUIRE(LiveWorld.SendRequestJson("GameStateChangeRequest", {{"next", "GameOver"}}));
    REQUIRE(Engine.StepFrame());
    CHECK(State->Current == "GameOver"_id);
    CHECK(FlowLogOf(Engine).GameOverEntered == 1);
    CHECK(FlowLogOf(Engine).MenuEntered == 1);

    // Leaving GameOver takes its entities.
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
    Config.GameModule = &Module;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    world::World& LiveWorld = Engine.GetWorld();
    const auto* State = std::as_const(LiveWorld).TryGetResource<gameplay::GameStateResource>();
    REQUIRE(State != nullptr);

    // The initial state is never entered nor left: only the requested one is entered.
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

    // A first request to an unknown state is refused and the initial state entered.
    FlowGameModule UnknownModule;
    runtime::RuntimeConfig UnknownConfig = test::MakeHeadlessConfig("plana-game-state-first-unknown");
    UnknownConfig.GameModule = &UnknownModule;
    runtime::Runtime UnknownEngine;
    REQUIRE(UnknownEngine.Initialize(UnknownConfig));
    REQUIRE(UnknownEngine.GetWorld().SendRequestJson("GameStateChangeRequest", {{"next", "Paused"}}));
    REQUIRE(UnknownEngine.StepFrame());
    const auto* UnknownState = std::as_const(UnknownEngine.GetWorld()).TryGetResource<gameplay::GameStateResource>();
    REQUIRE(UnknownState != nullptr);
    CHECK(UnknownState->Current == "Menu"_id);
    CHECK(FlowLogOf(UnknownEngine).MenuEntered == 1);

    UnknownEngine.Shutdown();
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

    const auto Run = [](StateWorld&) {};
    world::SystemScheduler Systems;
    // A game without a game state has no state to run in.
    gameplay::GameSystemRegistrar Stateless(Systems, "flow_game.");
    const std::string NoState =
        test::FailureMessage(Stateless.AddInState<StateWorld>(FlowState::Playing, {.Name = "flow_game.play"}, Run));
    CHECK(NoState.find("RegisterGameState") != std::string::npos);

    gameplay::GameSystemRegistrar Registrar(
        Systems,
        "flow_game.",
        std::as_const(TargetWorld).TryGetResource<gameplay::GameStateResource>()
    );
    // StateTransition holds only the systems OnEnter and OnExit add.
    const std::string InTransition = test::FailureMessage(
        Registrar.Add<StateWorld>({.Name = "flow_game.late", .Stage = world::SystemStage::StateTransition}, Run)
    );
    CHECK(InTransition.find("AddOnEnter") != std::string::npos);
    REQUIRE(Registrar.AddOnExit<StateWorld>(FlowState::Menu, {.Name = "flow_game.exit_menu"}, Run));
    REQUIRE(Registrar.AddInState<StateWorld>(
        FlowState::Playing,
        {.Name = "flow_game.play", .Stage = world::SystemStage::PrePhysics},
        Run
    ));
}

TEST_CASE(
    "A SceneLoadRequest loads the scene again once the tick ends; the state survives and NextState follows",
    "[gameplay][runtime]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    FlowGameModule Module;
    runtime::RuntimeConfig Config =
        test::MakeHeadlessConfig("plana-scene-load", "engine://scenes/default_sandbox.scene.json");
    Config.GameModule = &Module;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    world::World& LiveWorld = Engine.GetWorld();
    const auto* State = std::as_const(LiveWorld).TryGetResource<gameplay::GameStateResource>();
    REQUIRE(State != nullptr);
    const std::string ScenePath = Engine.GetLoadedScenePath();
    REQUIRE_FALSE(ScenePath.empty());

    // The first tick enters Menu; the request moves the game on in the next.
    REQUIRE(Engine.StepFrame());
    LiveWorld.SendRequest(gameplay::ChangeGameState(FlowState::Playing));
    REQUIRE(Engine.StepFrame());
    CHECK(State->Current == "Playing"_id);

    // Restart into GameOver: what the tick left in the world goes with the reload, the state stays until the next tick.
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

    // A scene that does not load leaves the world as it is.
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

    // Two requests in one tick: the last one wins, with a warning.
    const u64 DoubleStart = Engine.GetLogHistory().GetLastSequence();
    LiveWorld.SendRequest(gameplay::SceneLoadRequest{.Path = core::ScenePath("engine://scenes/missing.scene.json")});
    LiveWorld.SendRequest(gameplay::SceneLoadRequest{.NextState = "Menu"_id});
    REQUIRE(Engine.StepFrame());
    REQUIRE(Engine.StepFrame());
    CHECK(CountWarnings(DoubleStart) == 1);
    CHECK_FALSE(LiveWorld.IsAlive(Kept));
    CHECK(State->Current == "Menu"_id);

    // Without a loaded scene there is nothing to load again.
    Engine.ClearWorldScene();
    const world::EntityId Lone = LiveWorld.Spawn("Lone");
    LiveWorld.SendRequest(gameplay::SceneLoadRequest{});
    REQUIRE(Engine.StepFrame());
    CHECK(LiveWorld.IsAlive(Lone));

    Engine.Shutdown();
}

namespace {

enum class PauseState : u8 {
    Playing,
    Paused,
};

// How many ticks each of the pause game's systems ran.
struct PauseLogResource {
    static constexpr std::string_view ResourceName = "PauseLog";
    u32 PlayTicks = 0;
    u32 MenuTicks = 0;
    u32 OtherTicks = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<PauseLogResource>("PauseLog", "Test game resource: ticks each pause game system ran.")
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
    world::Sends<gameplay::GameStateChangeRequest>>;

// "jump" opens the pause menu and "interact" closes it, each read by a system of its own state.
void PlayUntilPaused(PauseWorld& World) {
    ++World.GetResource<PauseLogResource>().PlayTicks;
    if (World.GetResource<gameplay::PlayerInputs>().Slots[0].WasActionPressed("jump"_id)) {
        World.SendRequest(gameplay::ChangeGameState(PauseState::Paused));
    }
}

void RunPauseMenu(PauseWorld& World) {
    ++World.GetResource<PauseLogResource>().MenuTicks;
    CHECK(World.GetResource<world::FixedTime>().DeltaSec == 0.0);
    if (World.GetResource<gameplay::PlayerInputs>().Slots[0].WasActionPressed("interact"_id)) {
        World.SendRequest(gameplay::ChangeGameState(PauseState::Playing));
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
        Components.RegisterGameState(PauseState::Playing, {PauseState::Paused});
        Components.RegisterGameResource<PauseLogResource>();
    }

    core::Result<void> OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) override {
        if (core::Result<void> Added = Systems.AddInState<PauseWorld>(
                PauseState::Playing,
                {.Name = "pause_game.play", .Stage = world::SystemStage::Input},
                PlayUntilPaused
            );
            !Added) {
            return Added;
        }
        if (core::Result<void> Added = Systems.AddInState<PauseWorld>(
                PauseState::Paused,
                {.Name = "pause_game.menu", .Stage = world::SystemStage::Input},
                RunPauseMenu
            );
            !Added) {
            return Added;
        }
        return Systems.Add<PauseWorld>(
            {.Name = "pause_game.always", .Stage = world::SystemStage::PrePhysics},
            CountOtherTick
        );
    }
};

// A crate falling from 100 m, and the keys of the pause game's two actions.
struct PauseSession {
    PauseGameModule Module;
    runtime::Runtime Engine;
    world::EntityId Crate{};

    explicit PauseSession(std::string_view Name) {
        runtime::RuntimeConfig Config = test::MakeHeadlessConfig(Name);
        Config.GameModule = &Module;
        REQUIRE(Engine.Initialize(Config));
        world::World& LiveWorld = Engine.GetWorld();
        Crate = LiveWorld.Spawn("Crate");
        LiveWorld.AddOrReplace<world::TransformComponent>(Crate).Position = core::WorldPosition64{0.0, 100.0, 0.0};
        LiveWorld.AddOrReplace<physics::ColliderComponent>(Crate);
        LiveWorld.AddOrReplace<physics::RigidBodyComponent>(Crate).MotionKind = physics::BodyMotionKind::Dynamic;
        // The first tick enters Playing.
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
        return Engine.GetWorld().TryGet<world::TransformComponent>(Crate)->Position.Y;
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
    CHECK(Tick->PausedByGame);
    CHECK_FALSE(Tick->RealTime);
    // What the UI runs on goes on; what moves with the game does not.
    const auto* Frame = std::as_const(Engine.GetWorld()).TryGetResource<world::FrameTime>();
    REQUIRE(Frame != nullptr);
    CHECK(Frame->DeltaSec > 0.0);
    CHECK(Frame->GameDeltaSec == 0.0);
    CHECK(Frame->InterpolationAlpha == 1.0);
    CHECK(Engine.Inspect()["game_paused"] == true);
    CHECK(Engine.Inspect()["simulation_paused"] == false);

    // The menu's own system ends the pause.
    Session.Press(platform::KeyCode::KeyE);
    CHECK_FALSE(Engine.IsGamePaused());
    REQUIRE(Engine.StepFrames(3) == 3);
    CHECK(Session.CrateY() < HeldY);
    CHECK(Session.Log().PlayTicks > PlayTicks);
    CHECK_FALSE(Tick->PausedByGame);
    Engine.Shutdown();
}

TEST_CASE("The pause of the game and the pause of tools do not end each other", "[gameplay][runtime]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    PauseSession Session("plana-two-pauses");
    runtime::Runtime& Engine = Session.Engine;
    Session.Press(platform::KeyCode::Space);
    REQUIRE(Engine.IsGamePaused());

    // Tools pause on top: the menu stands still too, except on a requested step, which still moves nothing.
    Engine.SetSimulationPaused(true);
    const f64 HeldY = Session.CrateY();
    const u32 MenuTicks = Session.Log().MenuTicks;
    REQUIRE(Engine.StepFrames(4) == 4);
    CHECK(Session.Log().MenuTicks == MenuTicks);
    Engine.RequestSimulationStep(1);
    REQUIRE(Engine.StepFrames(3) == 3);
    CHECK(Session.Log().MenuTicks == MenuTicks + 1);
    CHECK(Session.CrateY() == HeldY);

    // Tools let go: the game is still paused.
    Engine.SetSimulationPaused(false);
    REQUIRE(Engine.StepFrames(2) == 2);
    CHECK(Engine.IsGamePaused());
    CHECK(Session.Log().MenuTicks == MenuTicks + 3);
    CHECK(Session.CrateY() == HeldY);

    // A state asked for while tools hold the game waits, however long, until they let go.
    Engine.SetSimulationPaused(true);
    Engine.GetWorld().SendRequest(gameplay::ChangeGameState(PauseState::Playing));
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
    // From a scene file, which the replay loads again.
    REQUIRE(Engine.LoadScene("engine://scenes/default_sandbox.scene.json"));
    REQUIRE(Engine.StepFrames(5) == 5);
    Session.Press(platform::KeyCode::Space);
    REQUIRE(Engine.StepFrames(7) == 7);
    // Tools pausing inside the game's pause is recorded as no time given; the game's pause is not.
    Engine.SetSimulationPaused(true);
    REQUIRE(Engine.StepFrames(3) == 3);
    Engine.SetSimulationPaused(false);
    Session.Press(platform::KeyCode::KeyE);
    REQUIRE(Engine.StepFrames(5) == 5);
    const u32 RecordedPlayTicks = Session.Log().PlayTicks;
    const u32 RecordedMenuTicks = Session.Log().MenuTicks;
    const core::Result<core::Json> Recording = Engine.BuildInputRecording();
    REQUIRE(Recording);
    CHECK((*Recording)["start_game_state"] == "Playing");
    const u64 Ticks = (*Recording)["tick_count"].AsU64().value_or(0);

    // Played from the pause menu.
    Session.Press(platform::KeyCode::Space);
    REQUIRE(Engine.IsGamePaused());
    Session.Log().PlayTicks = 0;
    Session.Log().MenuTicks = 0;
    REQUIRE(Engine.StartReplay(*Recording, -1.0));
    REQUIRE(Engine.StepFrames(Ticks) == Ticks);
    CHECK(Engine.InspectReplay()["phase"] == "finished");
    CHECK(Engine.InspectReplay()["result"]["matches"] == true);
    CHECK_FALSE(Engine.IsGamePaused());
    CHECK(Session.Log().PlayTicks == RecordedPlayTicks);
    CHECK(Session.Log().MenuTicks == RecordedMenuTicks);
    Engine.Shutdown();
}

TEST_CASE("Paused game states must be states of the game", "[gameplay][guardrails]") {
    world::World TargetWorld;
    const std::string Unknown = test::FailureMessage(
        gameplay::SetGameStates(TargetWorld, {"Playing"_id, "Menu"_id}, "Playing"_id, {"Paused"_id})
    );
    CHECK(Unknown.find("Paused") != std::string::npos);
    REQUIRE(gameplay::SetGameStates(TargetWorld, {"Playing"_id, "Paused"_id}, "Playing"_id, {"Paused"_id}));
    const auto* State = std::as_const(TargetWorld).TryGetResource<gameplay::GameStateResource>();
    REQUIRE(State != nullptr);
    CHECK(State->PausedStates == std::vector<core::StringId>{"Paused"_id});
    CHECK_FALSE(State->IsPaused());
}

// Game flow state (plana/gameplay/GameState.h): a game's state enum, systems that run in one state or on entering and
// leaving it, DespawnOnExit entities, and state changes by request.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestResult.h"
#include "TestRuntimeConfig.h"
#include "plana/core/Json.h"
#include "plana/core/LogHistory.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/GameState.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/World.h"

using plana::operator""_id;

namespace {

using namespace plana;

enum class FlowState : u8 {
    Menu,
    Playing,
    GameOver,
};

using StateWorld =
    gameplay::GameWorld<world::Reads<gameplay::GameStateResource, gameplay::DespawnOnExitComponent>, world::Writes<>>;

// Counts what ran: entering and leaving the menu, ticks played, and the menu entities its OnExit system still saw.
class FlowGameModule final : public gameplay::IGameModule {
public:
    u32 MenuEntered = 0;
    u32 MenuExited = 0;
    u32 PlayingTicks = 0;
    u32 GameOverEntered = 0;
    usize MenuEntitiesSeenOnExit = 0;

    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "flow_game";
    }

    void OnRegisterComponents(gameplay::GameComponentRegistrar& Components) override {
        Components.RegisterGameState(FlowState::Menu);
    }

    core::Result<void> OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) override {
        if (core::Result<void> Added = Systems.AddOnEnter<StateWorld>(
                FlowState::Menu,
                {.Name = "flow_game.enter_menu"},
                [this](StateWorld&) {
                    ++MenuEntered;
                }
            );
            !Added) {
            return Added;
        }
        if (core::Result<void> Added = Systems.AddOnExit<StateWorld>(
                FlowState::Menu,
                {.Name = "flow_game.exit_menu"},
                [this](StateWorld& World) {
                    ++MenuExited;
                    World.Each<gameplay::DespawnOnExitComponent>(
                        [this](world::EntityId, const gameplay::DespawnOnExitComponent&) {
                            ++MenuEntitiesSeenOnExit;
                        }
                    );
                }
            );
            !Added) {
            return Added;
        }
        if (core::Result<void> Added = Systems.AddInState<StateWorld>(
                FlowState::Playing,
                {.Name = "flow_game.play", .Stage = world::SystemStage::PrePhysics},
                [this](StateWorld& World) {
                    CHECK(World.GetResource<gameplay::GameStateResource>().IsIn(FlowState::Playing));
                    ++PlayingTicks;
                }
            );
            !Added) {
            return Added;
        }
        return Systems
            .AddOnEnter<StateWorld>(FlowState::GameOver, {.Name = "flow_game.enter_game_over"}, [this](StateWorld&) {
                ++GameOverEntered;
            });
    }
};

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
    CHECK(Module.MenuEntered == 1);
    REQUIRE(Engine.StepFrame());
    CHECK(State->Entered.IsEmpty());
    CHECK(Module.MenuEntered == 1);
    CHECK(Module.PlayingTicks == 0);

    // Leaving the menu: its OnExit system still sees its entities, then they go; the other state's stay.
    LiveWorld.SendRequest(gameplay::ChangeGameState(FlowState::Playing));
    REQUIRE(Engine.StepFrame());
    CHECK(State->Current == "Playing"_id);
    CHECK(State->Exited == "Menu"_id);
    CHECK(Module.MenuExited == 1);
    CHECK(Module.MenuEntitiesSeenOnExit == 2);
    CHECK_FALSE(LiveWorld.IsAlive(MenuCamera));
    CHECK(LiveWorld.IsAlive(Level));
    // The tick that changed state ran its systems in the old state; the next tick plays.
    CHECK(Module.PlayingTicks == 0);
    REQUIRE(Engine.StepFrame());
    CHECK(Module.PlayingTicks == 1);

    // An unknown state is refused; the same state changes nothing; of two requests in one tick the last wins.
    REQUIRE(LiveWorld.SendRequestJson("GameStateChangeRequest", {{"next", "Paused"}}));
    REQUIRE(Engine.StepFrame());
    CHECK(State->Current == "Playing"_id);
    LiveWorld.SendRequest(gameplay::ChangeGameState(FlowState::Playing));
    REQUIRE(Engine.StepFrame());
    CHECK(State->Exited.IsEmpty());
    CHECK(Module.PlayingTicks == 3);
    LiveWorld.SendRequest(gameplay::ChangeGameState(FlowState::Menu));
    REQUIRE(LiveWorld.SendRequestJson("GameStateChangeRequest", {{"next", "GameOver"}}));
    REQUIRE(Engine.StepFrame());
    CHECK(State->Current == "GameOver"_id);
    CHECK(Module.GameOverEntered == 1);
    CHECK(Module.MenuEntered == 1);

    // Leaving GameOver takes its entities.
    LiveWorld.SendRequest(gameplay::ChangeGameState(FlowState::Menu));
    REQUIRE(Engine.StepFrame());
    CHECK(Module.MenuEntered == 2);
    CHECK_FALSE(LiveWorld.IsAlive(Level));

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
    CHECK(Module.GameOverEntered == 0);
    REQUIRE(Engine.StepFrame());
    CHECK(State->Current == "GameOver"_id);
    CHECK(Module.GameOverEntered == 1);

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

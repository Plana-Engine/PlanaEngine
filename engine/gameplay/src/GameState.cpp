#include "plana/gameplay/GameState.h"

#include <algorithm>
#include <format>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#include "plana/core/Log.h"
#include "plana/core/Math.h"
#include "plana/gameplay/Player.h"
#include "plana/gameplay/UiScreen.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/World.h"

namespace plana::gameplay {

bool GameStateResource::Has(core::StringId State) const {
    return std::ranges::contains(States, State);
}

bool GameStateResource::HasPause(core::StringId State) const {
    return std::ranges::contains(PauseStates, State);
}

core::UiScreenPath GameStateResource::ScreenOf(core::StringId State) const {
    const auto Found = std::ranges::find(Screens, State, &StateScreenItem::State);
    return Found == Screens.end() ? core::UiScreenPath{} : Found->Screen;
}

const core::TypeDescriptor& StateScreenItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<StateScreenItem>("The UI screen that is open while the game is in a state or pause")
            .Field("State", &StateScreenItem::State)
            .Describe("Game state or pause")
            .Field("Screen", &StateScreenItem::Screen)
            .Describe("The screen file (.ui.json)")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& GameStateResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<GameStateResource>("The game's flow state (menu, playing, game over)")
            .Field("States", &GameStateResource::States)
            .Describe("Every state of the game, in order")
            .Field("Initial", &GameStateResource::Initial)
            .Describe("State a scene with a GameStart enters on its first tick")
            .Field("Current", &GameStateResource::Current)
            .Describe("State the game is in")
            .Field("Exited", &GameStateResource::Exited)
            .Describe("State left this tick")
            .Field("Entered", &GameStateResource::Entered)
            .Describe("State entered this tick")
            .Field("PauseStates", &GameStateResource::PauseStates)
            .Describe("Every pause of the game (its menu, settings), in order")
            .Field("Pause", &GameStateResource::Pause)
            .Describe("The pause over the state; empty while the game runs")
            .Field("PauseExited", &GameStateResource::PauseExited)
            .Describe("Pause left this tick")
            .Field("PauseEntered", &GameStateResource::PauseEntered)
            .Describe("Pause entered this tick")
            .Field("Screens", &GameStateResource::Screens)
            .Describe("The UI screen of each state and pause that has one")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& GameStartComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<GameStartComponent>(
            "Starts the game in this scene: the first tick enters the game's initial state (its title, for example). A "
            "scene without one stays in no game state until the game asks for one."
        )
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& GameStateChangeRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<GameStateChangeRequest>(
            "Leaves the game's flow state and enters the next one, also when it is the same state (a restart). A pause "
            "ends with the state it is over"
        )
            .Field("Next", &GameStateChangeRequest::Next)
            .Describe("State to enter: a name from GameState.States")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& GamePauseRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<GamePauseRequest>("Pauses the game, changes its pause, or resumes it; its flow state stays")
            .Field("Next", &GamePauseRequest::Next)
            .Describe("Pause to enter: a name from GameState.PauseStates; empty resumes the game")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& DespawnOnExitComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<DespawnOnExitComponent>(
            "Despawns the entity and its children when the game leaves a flow state"
        )
            .Field("State", &DespawnOnExitComponent::State)
            .Describe("Game state or pause (a name from GameState.States or PauseStates) whose end removes the entity")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& SceneLoadRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SceneLoadRequest>("Loads a scene, or the current one again, once the tick ends")
            .Field("Path", &SceneLoadRequest::Path)
            .Describe("Scene to load (engine:// or game://); empty loads the current scene again")
            .Field("NextState", &SceneLoadRequest::NextState)
            .Describe("Game state entered on the tick after the load; empty keeps the state")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& GameQuitRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<GameQuitRequest>(
            "Quits the game, as a menu's Quit button does: the program ends after the frame; in the Editor play stops"
        )
            .Build();
    return Descriptor;
}

void RegisterGameStateTypes(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<GameStartComponent>();
    TargetWorld.RegisterComponent<DespawnOnExitComponent>();
    TargetWorld.RegisterRequest<GameStateChangeRequest>();
    TargetWorld.RegisterRequest<GamePauseRequest>();
    TargetWorld.RegisterRequest<SceneLoadRequest>();
    TargetWorld.RegisterRequest<GameQuitRequest>();
}

namespace {

[[nodiscard]] core::Result<void> CheckStateNames(const std::vector<core::StringId>& StateNames) {
    if (StateNames.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "a game state enum needs at least one state");
    }
    if (const std::set<core::StringId> Unique(StateNames.begin(), StateNames.end());
        Unique.size() != StateNames.size()) {
        return core::Fail(core::ErrorCode::InvalidData, "game state names repeat");
    }
    return {};
}

}  // namespace

core::Result<void> SetGameStates(
    world::World& TargetWorld,
    std::vector<core::StringId> StateNames,
    core::StringId Initial
) {
    if (TargetWorld.TryGetResource<GameStateResource>() != nullptr) {
        return core::Fail(core::ErrorCode::Refused, "the game already registered its game state; a game has one");
    }
    if (core::Result<void> Checked = CheckStateNames(StateNames); !Checked) {
        return Checked;
    }
    if (!std::ranges::contains(StateNames, Initial)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("initial game state '{}' is not one of the states", Initial.GetText())
        );
    }
    TargetWorld.SetResource(GameStateResource{.States = std::move(StateNames), .Initial = Initial});
    return {};
}

core::Result<void> SetPauseStates(world::World& TargetWorld, std::vector<core::StringId> StateNames) {
    auto* const State = TargetWorld.TryGetResource<GameStateResource>();
    if (State == nullptr) {
        return core::Fail(
            core::ErrorCode::Refused,
            "a pause is over a game state; register the game state (RegisterGameState) first"
        );
    }
    if (!State->PauseStates.empty()) {
        return core::Fail(
            core::ErrorCode::Refused,
            "the game already registered its pause states; a game has one enum"
        );
    }
    if (core::Result<void> Checked = CheckStateNames(StateNames); !Checked) {
        return Checked;
    }
    for (const core::StringId Name : StateNames) {
        if (State->Has(Name)) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("'{}' names a game state and a pause; systems are added by that name", Name.GetText())
            );
        }
    }
    State->PauseStates = std::move(StateNames);
    return {};
}

core::Result<void> SetStateScreen(world::World& TargetWorld, core::StringId StateOrPause, core::UiScreenPath Screen) {
    auto* const State = TargetWorld.TryGetResource<GameStateResource>();
    if (State == nullptr || (!State->Has(StateOrPause) && !State->HasPause(StateOrPause))) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format(
                "'{}' is no state or pause of the game; register its enum (RegisterGameState, RegisterPauseState) "
                "first",
                StateOrPause.GetText()
            )
        );
    }
    if (!Screen.IsSet()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("the screen of '{}' names no file", StateOrPause.GetText())
        );
    }
    if (State->ScreenOf(StateOrPause).IsSet()) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format("'{}' already has a screen; a state has one", StateOrPause.GetText())
        );
    }
    State->Screens.push_back(StateScreenItem{.State = StateOrPause, .Screen = std::move(Screen)});
    return {};
}

namespace {

using StateTransitionWorld = world::SystemWorld<
    world::Reads<GameStartComponent, PlayerComponent>,
    world::Writes<GameStateResource, physics::CharacterMoveInputComponent>,
    world::Sends<>,
    world::Takes<GameStateChangeRequest, GamePauseRequest>>;

void EnterPause(GameStateResource& State, core::StringId Next) {
    if (State.IsPaused()) {
        State.PauseExited = State.Pause;
    }
    State.Pause = Next;
    State.PauseEntered = Next;
}

void ChangePause(GameStateResource& State, core::StringId Next) {
    if (!Next.IsEmpty() && !State.HasPause(Next)) {
        PLANA_LOG_ERROR("GamePauseRequest to unknown pause '{}' refused", Next.GetText());
    } else if (State.Current.IsEmpty()) {
        PLANA_LOG_ERROR("GamePauseRequest '{}' refused: the game is in no state to pause", Next.GetText());
    } else {
        EnterPause(State, Next);
    }
}

// The state that read the player's input may have ended with it, so nobody would let go of the stick for them. A state
// that reads it too writes the input again before the next physics step.
void StopPlayerCharacters(StateTransitionWorld& World) {
    World.Each<PlayerComponent>([&World](world::EntityId, const PlayerComponent& Player) {
        if (auto* const Move = World.TryGet<physics::CharacterMoveInputComponent>(World.Resolve(Player.Controlled))) {
            Move->MoveInput = core::Vec2{0.0f, 0.0f};
            Move->Crouch = false;
        }
    });
}

void TransitionGameState(StateTransitionWorld& World) {
    const std::optional<GameStateChangeRequest> Asked = World.TakeLastRequest<GameStateChangeRequest>();
    const std::optional<GamePauseRequest> AskedPause = World.TakeLastRequest<GamePauseRequest>();
    GameStateResource* const State = World.TryGetResource<GameStateResource>();
    if (State == nullptr) {
        if (Asked.has_value() || AskedPause.has_value()) {
            PLANA_LOG_WARN("Game state request dropped: the game registered no game state");
        }
        return;
    }
    State->Exited = {};
    State->Entered = {};
    State->PauseExited = {};
    State->PauseEntered = {};
    core::StringId Next;
    if (State->Current.IsEmpty() && World.Find<GameStartComponent>().IsValid()) {
        Next = State->Initial;
    }
    if (Asked.has_value()) {
        if (State->Has(Asked->Next)) {
            Next = Asked->Next;
        } else {
            PLANA_LOG_ERROR("GameStateChangeRequest to unknown state '{}' refused", Asked->Next.GetText());
        }
    }
    if (!Next.IsEmpty()) {
        EnterPause(*State, {});
        State->Exited = std::exchange(State->Current, Next);
        State->Entered = Next;
        StopPlayerCharacters(World);
    }
    if (AskedPause.has_value()) {
        ChangePause(*State, AskedPause->Next);
    }
}

using DespawnOnExitWorld = world::SystemWorld<world::Reads<GameStateResource, DespawnOnExitComponent>, world::Writes<>>;

void DespawnOnExit(DespawnOnExitWorld& World) {
    const GameStateResource* const State = World.TryGetResource<GameStateResource>();
    if (State == nullptr || (State->Exited.IsEmpty() && State->PauseExited.IsEmpty())) {
        return;
    }
    World.Each<DespawnOnExitComponent>([&](world::EntityId Entity, const DespawnOnExitComponent& Despawn) {
        if (Despawn.State.IsEmpty()) {
            return;
        }
        if (Despawn.State == State->Exited || Despawn.State == State->PauseExited) {
            World.GetCommands().Despawn(Entity);
        } else if (!State->Has(Despawn.State) && !State->HasPause(Despawn.State)) {
            PLANA_LOG_ERROR(
                "DespawnOnExit of entity {} never despawns it: the game has no state or pause '{}'",
                World.GetUuid(Entity).ToString(),
                Despawn.State.GetText()
            );
        }
    });
}

using StateScreensWorld = world::
    SystemWorld<world::Reads<GameStateResource>, world::Writes<>, world::Sends<OpenScreenRequest, CloseScreenRequest>>;

// A screen that the next state also has stays as it is; a state entered again opens its screen anew.
void ChangeScreen(
    StateScreensWorld& World,
    const GameStateResource& State,
    core::StringId Exited,
    core::StringId Entered
) {
    core::UiScreenPath Closed = State.ScreenOf(Exited);
    core::UiScreenPath Opened = State.ScreenOf(Entered);
    if (Exited != Entered && Closed == Opened) {
        return;
    }
    if (Closed.IsSet()) {
        World.SendRequest(CloseScreenRequest{.Path = std::move(Closed)});
    }
    if (Opened.IsSet()) {
        World.SendRequest(OpenScreenRequest{.Path = std::move(Opened)});
    }
}

void ChangeStateScreens(StateScreensWorld& World) {
    if (const GameStateResource* const State = World.TryGetResource<GameStateResource>()) {
        ChangeScreen(World, *State, State->Exited, State->Entered);
        ChangeScreen(World, *State, State->PauseExited, State->PauseEntered);
    }
}

}  // namespace

core::Result<void> AddGameStateSystems(world::SystemScheduler& Systems) {
    core::Result<void> Added = Systems.AddSystems({
        world::MakeSystem(
            {.Name = "gameplay.state_transition",
             .Stage = world::SystemStage::StateTransition,
             .InPause = world::WhilePaused::RunsInGamePause},
            &TransitionGameState
        ),
        world::MakeSystem(
            {.Name = "gameplay.despawn_on_exit",
             .Stage = world::SystemStage::StateTransition,
             .Before = {"gameplay.apply_state_exit"},
             .InPause = world::WhilePaused::RunsInGamePause},
            &DespawnOnExit
        ),
        world::MakeSystem(
            {.Name = "gameplay.state_screens",
             .Stage = world::SystemStage::StateTransition,
             .InPause = world::WhilePaused::RunsInGamePause},
            &ChangeStateScreens
        ),
    });
    if (!Added) {
        return Added;
    }
    for (const char* const Name : {
             "gameplay.apply_pause_exit",
             "gameplay.apply_state_exit",
             "gameplay.apply_state_enter",
         }) {
        if (Added = Systems.AddSyncPoint(Name, world::SystemStage::StateTransition); !Added) {
            return Added;
        }
    }
    return {};
}

}  // namespace plana::gameplay

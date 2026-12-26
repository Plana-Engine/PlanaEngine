#pragma once

#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "plana/core/AssetPath.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::gameplay {

template <typename StateEnum>
    requires std::is_enum_v<StateEnum>
[[nodiscard]] core::StringId GameStateName(StateEnum State) {
    return core::StringId::FromText(core::EnumName(State));
}

struct StateScreenItem {
    core::StringId State;
    core::UiScreenPath Screen;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Two states side by side: the flow state the game is in, and the pause over it (its menu, settings or bag), if any. A
// paused game is still in its flow state, so pausing and resuming run only the pause's own OnEnter and OnExit. A pause
// lives inside a flow state and ends when that state changes.
struct GameStateResource {
    static constexpr std::string_view ResourceName = "GameState";

    std::vector<core::StringId> States;
    core::StringId Initial;
    core::StringId Current;
    core::StringId Exited;
    core::StringId Entered;

    std::vector<core::StringId> PauseStates;
    core::StringId Pause;  // empty while the game runs
    core::StringId PauseExited;
    core::StringId PauseEntered;

    std::vector<StateScreenItem> Screens;

    [[nodiscard]] bool Has(core::StringId State) const;
    [[nodiscard]] bool HasPause(core::StringId State) const;
    [[nodiscard]] core::UiScreenPath ScreenOf(core::StringId State) const;  // not set: the state has none
    [[nodiscard]] bool IsPaused() const noexcept {
        return !Pause.IsEmpty();
    }
    template <typename StateEnum>
        requires std::is_enum_v<StateEnum>
    [[nodiscard]] bool IsIn(StateEnum State) const {
        return Current == GameStateName(State) || Pause == GameStateName(State);
    }

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Only a scene with one runs the game's flow (title, rounds) by itself: a new level stays empty.
struct GameStartComponent {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct GameStateChangeRequest {
    core::StringId Next;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

template <typename StateEnum>
    requires std::is_enum_v<StateEnum>
[[nodiscard]] GameStateChangeRequest ChangeGameState(StateEnum Next) {
    return GameStateChangeRequest{.Next = GameStateName(Next)};
}

struct GamePauseRequest {
    core::StringId Next;  // empty resumes

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

template <typename PauseEnum>
    requires std::is_enum_v<PauseEnum>
[[nodiscard]] GamePauseRequest PauseGame(PauseEnum Next) {
    return GamePauseRequest{.Next = GameStateName(Next)};
}

[[nodiscard]] inline GamePauseRequest ResumeGame() {
    return GamePauseRequest{};
}

struct SceneLoadRequest {
    core::ScenePath Path;
    core::StringId NextState;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct GameQuitRequest {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct DespawnOnExitComponent {
    core::StringId State;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterGameStateTypes(world::World& TargetWorld);

[[nodiscard]] core::Result<void> SetGameStates(
    world::World& TargetWorld,
    std::vector<core::StringId> StateNames,
    core::StringId Initial
);

[[nodiscard]] core::Result<void> SetPauseStates(world::World& TargetWorld, std::vector<core::StringId> StateNames);

[[nodiscard]] core::Result<void> SetStateScreen(
    world::World& TargetWorld,
    core::StringId StateOrPause,
    core::UiScreenPath Screen
);

[[nodiscard]] core::Result<void> AddGameStateSystems(world::SystemScheduler& Systems);

}  // namespace plana::gameplay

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

struct GameStateResource {
    static constexpr std::string_view ResourceName = "GameState";

    std::vector<core::StringId> States;
    core::StringId Initial;
    std::vector<core::StringId> PausedStates;
    core::StringId Current;
    core::StringId Exited;
    core::StringId Entered;

    [[nodiscard]] bool Has(core::StringId State) const;
    [[nodiscard]] bool IsPaused() const;
    template <typename StateEnum>
        requires std::is_enum_v<StateEnum>
    [[nodiscard]] bool IsIn(StateEnum State) const {
        return Current == GameStateName(State);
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
    core::StringId Initial,
    std::vector<core::StringId> PausedStates = {}
);

[[nodiscard]] core::Result<void> AddGameStateSystems(world::SystemScheduler& Systems);

}  // namespace plana::gameplay

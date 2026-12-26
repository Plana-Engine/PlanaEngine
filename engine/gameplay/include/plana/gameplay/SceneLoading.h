#pragma once

#include <string_view>
#include <type_traits>

#include "plana/core/AssetPath.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/world/GameResource.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::gameplay {

// The scene has loaded and the player sees it. It comes in the second tick in which time moves, whatever the loading
// took, so a replay and a headless run get it in the same tick.
struct SceneReadyMessage {
    using IsMessage = std::true_type;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// What the loading screen shows. No tick runs while a scene loads, so every system reads 1.
struct SceneLoadingResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;

    f32 Progress = 1.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct LoadingScreenParams {
    static constexpr std::string_view TuningName = "loading_screen";

    core::UiScreenPath Screen = core::UiScreenPath("engine://ui/loading.ui.json");
    f32 ShowAfterSec = 0.3f;
    f32 MinShownSec = 0.5f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterSceneLoadingTypes(world::World& TargetWorld);

}  // namespace plana::gameplay

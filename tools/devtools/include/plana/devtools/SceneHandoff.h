#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Json.h"
#include "plana/runtime/Runtime.h"

namespace plana::devtools {

[[nodiscard]] std::string FindProjectExecutable(const core::Json& Registry, std::string_view GameName);

struct GameProjectScene {
    std::string Project;
    std::string ScenePath;
};

[[nodiscard]] std::vector<GameProjectScene> ListRegisteredGameScenes(
    const core::Json& Registry,
    std::string_view ExcludeProject
);

[[nodiscard]] std::vector<std::string> BuildSceneHandoffArguments(
    const runtime::RuntimeConfig& Config,
    std::string_view ScenePath
);

}  // namespace plana::devtools

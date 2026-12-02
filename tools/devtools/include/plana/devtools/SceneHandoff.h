#pragma once

#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "plana/runtime/Runtime.h"

namespace plana::devtools {

// Scene handoff: a scene whose `required_game_module` this executable lacks belongs to another game
// project, so DevTools reopens itself in that project's executable (like switching projects in a DCC
// tool) instead of running the scene without its game rules. Same-project scenes never hand off.

// Executable file name of the registered project providing GameModule in a `<bin>/projects.json`
// registry (cmake/PlanaGameProject.cmake); empty when no project provides it.
[[nodiscard]] std::string FindProjectExecutableForGameModule(
    const nlohmann::json& Registry,
    std::string_view GameModule
);

// A scene in another registered game project's own content root, listed by DevTools for handoff. ScenePath is
// the path that project's executable loads it by ('game://scenes/...').
struct GameProjectScene {
    std::string Project;
    std::string GameModule;
    std::string ScenePath;
};

// Every `*.scene.json` under `<content_dir>/scenes/` (subdirectories included) of each registered project whose
// name is not ExcludeProject, grouped by project in registry order, each group sorted. Projects without a
// `content_dir` entry or folder are skipped.
[[nodiscard]] std::vector<GameProjectScene> ListRegisteredGameScenes(
    const nlohmann::json& Registry,
    std::string_view ExcludeProject
);

// Arguments that reopen DevTools with this runtime's session settings (content root, agent port,
// instance, window, validation) on ScenePath in a game executable (plana::cli::RunGameCli flags).
[[nodiscard]] std::vector<std::string> BuildSceneHandoffArguments(
    const runtime::RuntimeConfig& Config,
    std::string_view ScenePath
);

}  // namespace plana::devtools

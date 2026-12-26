#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Types.h"
#include "plana/runtime/Runtime.h"

namespace plana::editor {

inline constexpr std::string_view SceneFileSuffix = ".scene.json";

[[nodiscard]] std::string FindProjectExecutable(const core::Json& Registry, std::string_view GameName);

struct GameProjectScene {
    std::string Project;
    std::string ScenePath;
    // The scene file on disk; ScenePath is in the other game's content.
    std::string FilePath;
};

[[nodiscard]] std::vector<GameProjectScene> ListRegisteredGameScenes(
    const core::Json& Registry,
    std::string_view ExcludeProject
);

[[nodiscard]] std::vector<std::string> BuildSceneHandoffArguments(
    const runtime::RuntimeConfig& Config,
    std::string_view ScenePath
);

// A file that says that the Editor started to take Process's place is up.
[[nodiscard]] std::filesystem::path GetTakeOverMark(u32 Process);
// Leaves that mark and waits until Process has ended, whose agent port and chat this Editor goes on with.
void TakeOver(u32 Process);

}  // namespace plana::editor

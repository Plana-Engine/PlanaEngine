#include "plana/devtools/SceneHandoff.h"

#include <algorithm>
#include <filesystem>

#include "plana/core/Json.h"
#include "plana/platform/FileUtility.h"

namespace plana::devtools {

std::string FindProjectExecutable(const core::Json& Registry, std::string_view GameName) {
    if (GameName.empty() || !Registry.IsObject() || !Registry.Contains("projects") || !Registry["projects"].IsArray()) {
        return {};
    }
    for (const core::Json& Project : Registry["projects"].Elements()) {
        if (!Project.IsObject()) {
            continue;
        }
        const std::string Name = Project.StringOr("name");
        const std::string Executable = Project.StringOr("executable");
        if (Name == GameName && !Executable.empty()) {
            return Executable;
        }
    }
    return {};
}

std::vector<GameProjectScene> ListRegisteredGameScenes(const core::Json& Registry, std::string_view ExcludeProject) {
    std::vector<GameProjectScene> Out;
    if (!Registry.IsObject() || !Registry.Contains("projects") || !Registry["projects"].IsArray()) {
        return Out;
    }
    for (const core::Json& Project : Registry["projects"].Elements()) {
        if (!Project.IsObject()) {
            continue;
        }
        const std::string Name = Project.StringOr("name");
        const std::string ContentDirectory = Project.StringOr("content_dir");
        if (Name.empty() || Name == ExcludeProject || ContentDirectory.empty()) {
            continue;
        }
        std::error_code Ec;
        const std::u8string ContentDirectoryU8(ContentDirectory.begin(), ContentDirectory.end());
        const std::filesystem::path ScenesDirectory = std::filesystem::path(ContentDirectoryU8) / "scenes";
        if (!std::filesystem::is_directory(ScenesDirectory, Ec)) {
            continue;
        }
        std::vector<std::string> Scenes;
        for (const auto& Entry : std::filesystem::recursive_directory_iterator(
                 ScenesDirectory,
                 std::filesystem::directory_options::skip_permission_denied,
                 Ec
             )) {
            if (Ec) {
                break;
            }
            const std::string FileName = platform::PathToUtf8(Entry.path().filename());
            if (Entry.is_regular_file(Ec) && FileName.ends_with(".scene.json")) {
                Scenes.push_back(
                    "game://scenes/" + platform::PathToUtf8(Entry.path().lexically_relative(ScenesDirectory))
                );
            }
        }
        std::ranges::sort(Scenes);
        for (std::string& ScenePath : Scenes) {
            Out.push_back(GameProjectScene{.Project = Name, .ScenePath = std::move(ScenePath)});
        }
    }
    return Out;
}

std::vector<std::string> BuildSceneHandoffArguments(const runtime::RuntimeConfig& Config, std::string_view ScenePath) {
    std::vector<std::string> Args{"--devtools", "--scene", std::string(ScenePath)};
    if (!Config.ContentRootDirectory.empty()) {
        Args.insert(Args.end(), {"--content-root", Config.ContentRootDirectory});
    }
    if (Config.EnableAgentIpc && Config.AgentIpcPort != 0) {
        Args.insert(Args.end(), {"--agent-port", std::to_string(Config.AgentIpcPort)});
    }
    if (!Config.InstanceName.empty()) {
        Args.insert(Args.end(), {"--instance", Config.InstanceName});
    }
    if (Config.Window.Maximized) {
        Args.emplace_back("--maximized");
    }
    if (!Config.EnableGpuValidation) {
        Args.emplace_back("--no-validation");
    }
    return Args;
}

}  // namespace plana::devtools

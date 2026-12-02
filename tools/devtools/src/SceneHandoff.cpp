#include "plana/devtools/SceneHandoff.h"

#include <algorithm>
#include <filesystem>
#include <nlohmann/json.hpp>

namespace plana::devtools {

namespace {

[[nodiscard]] std::string PathToUtf8(const std::filesystem::path& Path) {
    const std::u8string Utf8 = Path.generic_u8string();
    return {reinterpret_cast<const char*>(Utf8.data()), Utf8.size()};
}

}  // namespace

std::string FindProjectExecutableForGameModule(const nlohmann::json& Registry, std::string_view GameModule) {
    if (GameModule.empty() || !Registry.is_object() || !Registry.contains("projects") ||
        !Registry["projects"].is_array()) {
        return {};
    }
    for (const nlohmann::json& Project : Registry["projects"]) {
        if (!Project.is_object()) {
            continue;
        }
        const std::string Module = Project.value("game_module", std::string{});
        const std::string Executable = Project.value("executable", std::string{});
        if (Module == GameModule && !Executable.empty()) {
            return Executable;
        }
    }
    return {};
}

std::vector<GameProjectScene> ListRegisteredGameScenes(
    const nlohmann::json& Registry,
    std::string_view ExcludeProject
) {
    std::vector<GameProjectScene> Out;
    if (!Registry.is_object() || !Registry.contains("projects") || !Registry["projects"].is_array()) {
        return Out;
    }
    for (const nlohmann::json& Project : Registry["projects"]) {
        if (!Project.is_object()) {
            continue;
        }
        const std::string Name = Project.value("name", std::string{});
        const std::string Module = Project.value("game_module", std::string{});
        const std::string ContentDir = Project.value("content_dir", std::string{});
        if (Name.empty() || Name == ExcludeProject || Module.empty() || ContentDir.empty()) {
            continue;
        }
        std::error_code Ec;
        const std::u8string ContentDirU8(ContentDir.begin(), ContentDir.end());
        const std::filesystem::path ScenesDir = std::filesystem::path(ContentDirU8) / "scenes";
        if (!std::filesystem::is_directory(ScenesDir, Ec)) {
            continue;
        }
        std::vector<std::string> Scenes;
        for (const auto& Entry : std::filesystem::recursive_directory_iterator(
                 ScenesDir,
                 std::filesystem::directory_options::skip_permission_denied,
                 Ec
             )) {
            if (Ec) {
                break;
            }
            const std::string FileName = PathToUtf8(Entry.path().filename());
            if (Entry.is_regular_file(Ec) && FileName.ends_with(".scene.json")) {
                Scenes.push_back("game://scenes/" + PathToUtf8(Entry.path().lexically_relative(ScenesDir)));
            }
        }
        std::ranges::sort(Scenes);
        for (std::string& ScenePath : Scenes) {
            Out.push_back(GameProjectScene{.Project = Name, .GameModule = Module, .ScenePath = std::move(ScenePath)});
        }
    }
    return Out;
}

std::vector<std::string> BuildSceneHandoffArguments(const runtime::RuntimeConfig& Config, std::string_view ScenePath) {
    std::vector<std::string> Args{"--devtools", "--scene", std::string(ScenePath)};
    if (!Config.ContentRootDir.empty()) {
        Args.insert(Args.end(), {"--content-root", Config.ContentRootDir});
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

#include "plana/devtools/SceneHandoff.h"

#include <nlohmann/json.hpp>

namespace plana::devtools {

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

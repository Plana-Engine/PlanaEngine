#include "CrashRelaunch.h"

#include <utility>

#include "plana/agent/AiChatRestart.h"
#include "plana/platform/CrashHandler.h"
#include "plana/platform/Process.h"

namespace plana::editor {

std::vector<std::string> BuildCrashRelaunchArguments(
    std::vector<std::string> CurrentArguments,
    std::string_view ScenePath,
    std::string_view ChatDirectory,
    u16 AgentPort,
    u32 ProcessIdentifier
) {
    std::vector<std::string> Arguments =
        agent::ReplaceFlagArgument(std::move(CurrentArguments), "--ai-chat-dir", ChatDirectory);
    Arguments = agent::ReplaceFlagArgument(std::move(Arguments), "--takes-over", {});
    if (!ScenePath.empty()) {
        Arguments = agent::ReplaceFlagArgument(std::move(Arguments), "--scene", ScenePath);
    }
    if (AgentPort != 0) {
        Arguments = agent::ReplaceFlagArgument(std::move(Arguments), "--agent-port", std::to_string(AgentPort));
    }
    Arguments = agent::ReplaceFlagArgument(std::move(Arguments), "--after-restart", {});
    return agent::ReplaceFlagArgument(std::move(Arguments), "--after-crash", std::to_string(ProcessIdentifier));
}

void CrashRelaunch::Start(std::string InChatDirectory, u16 InAgentPort, bool StartedAfterCrash, TimePoint Now) {
    ChatDirectory = std::move(InChatDirectory);
    AgentPort = InAgentPort;
    ReadyAt = StartedAfterCrash ? Now + ProvenRunTime : Now;
}

void CrashRelaunch::Update(std::string_view ScenePath, TimePoint Now) {
    if (!ReadyAt.has_value() || Now < *ReadyAt || ReadyScene == ScenePath) {
        return;
    }
    ReadyScene = std::string(ScenePath);
    platform::SetCrashRelaunch(
        platform::ProcessLaunchRequest{
            .ExecutablePath = platform::GetCurrentExecutablePath(),
            .Arguments = BuildCrashRelaunchArguments(
                platform::GetCurrentProcessArguments(),
                ScenePath,
                ChatDirectory,
                AgentPort,
                platform::GetCurrentProcessIdentifier()
            ),
        }
    );
}

void CrashRelaunch::Stop() {
    platform::SetCrashRelaunch(std::nullopt);
    *this = {};
}

}  // namespace plana::editor

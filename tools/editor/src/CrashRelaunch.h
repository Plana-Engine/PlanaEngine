#pragma once

#include <chrono>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Types.h"

namespace plana::editor {

// The arguments that open this Editor again on the scene, chat state and agent port it has now.
[[nodiscard]] std::vector<std::string> BuildCrashRelaunchArguments(
    std::vector<std::string> CurrentArguments,
    std::string_view ScenePath,
    std::string_view ChatDirectory,
    u16 AgentPort,
    u32 ProcessIdentifier
);

// Keeps the crash handler ready to start this Editor again (platform::SetCrashRelaunch).
class CrashRelaunch {
public:
    using TimePoint = std::chrono::steady_clock::time_point;

    // A run started after a crash has to last this long before another crash starts the Editor again, so a crash that
    // comes back at every start does not go round for ever.
    static constexpr std::chrono::seconds ProvenRunTime{60};

    void Start(std::string InChatDirectory, u16 InAgentPort, bool StartedAfterCrash, TimePoint Now);
    // Every frame.
    void Update(std::string_view ScenePath, TimePoint Now);
    // A crash now would start the Editor again.
    [[nodiscard]] bool IsReady() const noexcept {
        return ReadyScene.has_value();
    }
    void Stop();

private:
    std::string ChatDirectory;
    u16 AgentPort = 0;
    std::optional<TimePoint> ReadyAt;
    std::optional<std::string> ReadyScene;
};

}  // namespace plana::editor

#pragma once

#include <chrono>
#include <map>
#include <optional>
#include <string>

#include "plana/core/Types.h"

namespace plana::agent {

// Decides when the engine speaks first because changed files failed to load.
class AiChatReloadNotice {
public:
    using TimePoint = std::chrono::steady_clock::time_point;

    // Long enough for a half-written file to be finished and for failures to come together.
    static constexpr std::chrono::milliseconds SettleTime{2000};
    // The AI's own fixes can fail too; it is not woken forever while the person is away.
    static constexpr u32 MaxNoticesPerPersonMessage = 3;

    // Failures: Runtime::GetReloadFailures. The text to send, or nothing: each failure is told once.
    [[nodiscard]] std::optional<std::string> Update(
        const std::map<std::string, std::string>& Failures,
        bool AgentIsIdle,
        TimePoint Now
    );
    void OnPersonMessage() noexcept {
        NoticesSent = 0;
    }

private:
    std::map<std::string, std::string> Told;
    std::map<std::string, std::string> Waiting;
    TimePoint WaitingSince;
    u32 NoticesSent = 0;
};

}  // namespace plana::agent

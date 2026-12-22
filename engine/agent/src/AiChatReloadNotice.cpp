#include "plana/agent/AiChatReloadNotice.h"

#include <format>
#include <string>
#include <utility>

#include "plana/core/Types.h"

namespace plana::agent {

std::optional<std::string> AiChatReloadNotice::Update(
    const std::map<std::string, std::string>& Failures,
    bool AgentIsIdle,
    TimePoint Now
) {
    std::erase_if(Told, [&](const auto& Failure) {
        return !Failures.contains(Failure.first);
    });
    std::map<std::string, std::string> New;
    for (const auto& [Path, Message] : Failures) {
        const auto Known = Told.find(Path);
        if (Known == Told.end() || Known->second != Message) {
            New.emplace(Path, Message);
        }
    }
    if (New != Waiting) {
        Waiting = std::move(New);
        WaitingSince = Now;
    }
    if (Waiting.empty() || !AgentIsIdle || Now - WaitingSince < SettleTime ||
        NoticesSent >= MaxNoticesPerPersonMessage) {
        return std::nullopt;
    }

    constexpr usize MaxFiles = 10;
    std::string Text = std::format(
        "[Plana Editor] {} changed file(s) failed to load; the game keeps the old version:",
        Waiting.size()
    );
    usize Listed = 0;
    for (const auto& [Path, Message] : Waiting) {
        if (Listed++ == MaxFiles) {
            Text += "\n- more: engine_state hot_reload";
            break;
        }
        Text += std::format("\n- {}: {}", Path, Message);
    }
    Text +=
        "\nIf your own change broke a file, fix it. Otherwise the person may be editing it: tell them briefly what is "
        "wrong and offer to fix it.";
    for (auto& [Path, Message] : std::exchange(Waiting, {})) {
        Told.insert_or_assign(Path, std::move(Message));
    }
    ++NoticesSent;
    return Text;
}

}  // namespace plana::agent

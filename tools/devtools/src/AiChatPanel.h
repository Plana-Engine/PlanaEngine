#pragma once

#include <array>
#include <memory>
#include <string>

#include "plana/agent/AgentIpcServer.h"
#include "plana/agent/AiChatSession.h"
#include "plana/core/Types.h"

namespace plana::runtime {
class Runtime;
}

namespace plana::devtools {

// Engine state put in front of every chat message so the AI knows what the person is looking at.
struct AiChatContextInfo {
    std::string GameProject;
    std::string ScenePath;
    std::string SelectedName;
    std::string SelectedUuid;
    u64 SimTick = 0;
    bool SimulationPaused = false;
};

// One line, e.g. `[Plana DevTools] game=third_person_sample; scene=game://scenes/main.scene.json; ...`.
[[nodiscard]] std::string BuildAiChatContextHeader(const AiChatContextInfo& Info);

// The "AI Chat" DevTools window: a conversation with a local Claude Code CLI that reaches this running engine
// through its MCP bridge. Started on the first message; the conversation id is kept next to the executable so the
// next DevTools run continues it until "New Chat".
class AiChatPanel {
public:
    explicit AiChatPanel(runtime::Runtime& TargetRuntime);
    ~AiChatPanel();

    AiChatPanel(const AiChatPanel&) = delete;
    AiChatPanel& operator=(const AiChatPanel&) = delete;

    // Shows the window and puts the keyboard focus in its input line (the Enter shortcut).
    void RequestInputFocus() noexcept;
    // Reads new AI output and draws the window. Visible is the window's close flag.
    void Draw(bool& Visible, const AiChatContextInfo& Info);
    // Stops the CLI and the agent server it talks to.
    void Shutdown();

private:
    [[nodiscard]] bool StartChat();
    void SendInput(const AiChatContextInfo& Info);
    void StartNewChat();
    void SaveSessionIdIfChanged();
    void DrawEntries();

    runtime::Runtime* RuntimePtr = nullptr;
    agent::AiChatSession Chat;
    std::unique_ptr<agent::AgentIpcServer> IpcServer;
    std::array<char, 4096> InputBuffer{};
    std::string SavedSessionId;
    bool SavedSessionLoaded = false;
    bool FocusInput = false;
    std::size_t DrawnEntryCount = 0;
    std::size_t DrawnLastEntrySize = 0;
};

}  // namespace plana::devtools

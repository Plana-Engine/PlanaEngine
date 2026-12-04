#pragma once

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "plana/agent/AgentIpcServer.h"
#include "plana/agent/AgentUndoJournal.h"
#include "plana/agent/AiChatCodeCheckpoint.h"
#include "plana/agent/AiChatRestart.h"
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
    f64 PlaySpeed = 1.0;
};

// One line, e.g. `[Plana DevTools] game=third_person_sample; scene=game://scenes/main.scene.json; ...`.
[[nodiscard]] std::string BuildAiChatContextHeader(const AiChatContextInfo& Info);

// The "AI Chat" DevTools window: a conversation with a local AI coding agent (Claude Code, Codex, Gemini CLI or one
// listed in ai_chat/agents.json, all over the Agent Client Protocol) that reaches this running engine through its
// MCP bridge. Started on the first message; the agent and conversation id are kept next to the executable so the
// next DevTools run continues it until "New Chat" or another agent is picked. It also carries out
// `engine.rebuild_restart`: once the AI's reply ends it starts scripts/rebuild_and_restart.* and quits; the restarted
// engine tells the AI the build result. Every AI reply is recorded (world edits through the chat's agent server, and
// the repository files it changed) so the Undo button can take the last reply back.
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
    void LoadAgents();
    [[nodiscard]] bool StartChat();
    void SendInput(const AiChatContextInfo& Info);
    void StartNewChat();
    void SelectAgent(std::size_t Index);
    void SaveSessionIdIfChanged();
    void DrawToolbar();
    void DrawUndoAndLogStatus();
    void DrawEntries();
    void DrawPermissionRequest(std::size_t Index, const agent::AiChatEntry& Entry);
    // Rebuild and restart: waits for the AI's reply to end, then hands over to the restart script and quits.
    void UpdateRebuildRestart();
    void StartRebuildRestart();
    // After a restart: resumes the conversation and sends the build result to the AI.
    void SendRestartResult(const AiChatContextInfo& Info);
    // The context line plus anything the AI should hear once (problems in the log, an undo the person did).
    [[nodiscard]] std::string MakeContextHeader(const AiChatContextInfo& Info);
    // Starts or ends recording a reply when the chat starts or stops working.
    void UpdateTurnRecording();
    void BeginUndoTurn();
    void EndUndoTurn();
    void UndoLastReply();
    void ForgetUndoTurns();
    void SaveCodeCheckpoints();
    [[nodiscard]] std::string DescribeLastUndoTurn() const;

    // One AI reply that can be undone: world edits (kept by UndoJournal) and/or changed repository files.
    struct UndoTurn {
        bool HasWorldEdits = false;
        std::optional<agent::AiChatCodeCheckpoint> Code;
    };

    runtime::Runtime* RuntimePtr = nullptr;
    // Declared before IpcServer: the agent server's dispatcher points at it.
    agent::AgentUndoJournal UndoJournal;
    std::vector<UndoTurn> UndoTurns;
    bool TurnOpen = false;
    std::optional<agent::AiChatCodeCheckpoint> OpenCodeCheckpoint;
    u64 NextCheckpointNumber = 1;
    // Told to the AI with the next message (multi-line `[Plana DevTools]` text), then cleared.
    std::string PendingNotice;
    // Log sequence the AI was last told about.
    u64 LogSequenceSeen = 0;
    agent::AiChatSession Chat;
    std::unique_ptr<agent::AgentIpcServer> IpcServer;
    std::array<char, 4096> InputBuffer{};
    std::vector<agent::AiChatAgentConfig> Agents;
    std::size_t SelectedAgent = 0;
    bool AgentsLoaded = false;
    std::string SavedSessionId;
    bool FocusInput = false;
    bool RestartRequested = false;
    std::optional<agent::AiChatRestartInfo> PendingRestartResult;
    std::size_t DrawnEntryCount = 0;
    std::size_t DrawnLastEntrySize = 0;
};

}  // namespace plana::devtools

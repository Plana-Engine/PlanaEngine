#pragma once

#include <array>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "plana/agent/AgentDispatcher.h"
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

// `<executable directory>/ai_chat`: agents.json, the saved conversation, undo copies and restart files.
[[nodiscard]] std::filesystem::path GetDefaultAiChatStateDirectory();

// The "AI Chat" DevTools window: a conversation with a local AI coding agent (Claude Code, Codex, Gemini CLI or one
// listed in ai_chat/agents.json, all over the Agent Client Protocol) that reaches this running engine through its
// MCP bridge. With ConnectAtStart the agent starts as soon as DevTools opens (and again after "New Chat" or picking
// another agent); otherwise on the first message or the Connect button. An agent that is missing or fails shows its
// setup hint in the window and the game keeps running. The agent and conversation id are kept in the state directory:
// the next DevTools run starts with the same agent and an empty chat; only a rebuild and restart continues the
// conversation (and the Undo of its file changes). It also carries out
// `engine_rebuild_restart`: once the AI's reply ends it writes the game as it is (Runtime::WriteFastRestart), starts
// scripts/rebuild_and_restart.* and quits; the restarted engine loads that file instead of the scene, so play goes on
// where it was, and tells the AI the build result and what did not carry over. Every AI reply is recorded (world edits
// through the chat's agent server, and the repository files it changed) so the Undo button can take the last reply
// back.
class AiChatPanel {
public:
    AiChatPanel(runtime::Runtime& TargetRuntime, std::filesystem::path ChatStateDirectory, bool ConnectAtStart);
    ~AiChatPanel();

    AiChatPanel(const AiChatPanel&) = delete;
    AiChatPanel& operator=(const AiChatPanel&) = delete;

    // The agent is running and its conversation is open.
    [[nodiscard]] bool IsConnected() const noexcept;
    [[nodiscard]] const std::shared_ptr<agent::RebuildRestartSwitch>& GetRebuildRestartSwitch() const noexcept {
        return RebuildRestart;
    }
    // This run went on where the game was before a rebuild and restart (a Fast Restart loaded).
    [[nodiscard]] bool IsContinuingGame() const noexcept {
        return ContinuesGame;
    }
    // Reads new AI output and draws the window. Visible is the window's close flag.
    void Draw(bool& Visible, const AiChatContextInfo& Info);
    // Stops the CLI and the agent server it talks to.
    void Shutdown();
    // Same as the "New Chat" button (DevTools Ctrl+N), then puts the cursor in the message box.
    void StartNewChatAndFocus();

private:
    void LoadAgents();
    [[nodiscard]] bool StartChat();
    // Starts the agent once per chat when ConnectAtStart was given.
    void ConnectIfWanted();
    void SendInput(const AiChatContextInfo& Info);
    void StartNewChat();
    void SelectAgent(std::size_t Index);
    void SaveSessionIdIfChanged();
    void DrawToolbar();
    void DrawUndoAndLogStatus();
    void DrawEntries();
    void DrawPermissionRequest(std::size_t Index, const agent::AiChatEntry& Entry);
    // Rebuild and restart: waits for the AI's reply to end (holding the person's newer messages), then hands over to
    // the restart script and quits.
    void UpdateRebuildRestart();
    // False when the script could not be started (the chat says why) and the engine keeps running.
    [[nodiscard]] bool StartRebuildRestart(agent::RebuildRestartOptions Options);
    // After a restart: loads the game the engine quit with (Info.FastRestartPath) and notes how that went in Info.
    void LoadRestartedGame(agent::AiChatRestartInfo& Info);
    // After a restart: resumes the conversation, sends the build result to the AI, then the held messages.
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
    std::filesystem::path StateDirectory;
    bool AutoConnect = false;
    bool AutoConnectDone = false;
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
    // Shared with every agent connection of the process (DevToolsSession::GetRebuildRestartSwitch).
    std::shared_ptr<agent::RebuildRestartSwitch> RebuildRestart = std::make_shared<agent::RebuildRestartSwitch>();
    std::array<char, 4096> InputBuffer{};
    std::vector<agent::AiChatAgentConfig> Agents;
    std::size_t SelectedAgent = 0;
    bool AgentsLoaded = false;
    std::string SavedSessionId;
    // This run follows a rebuild and restart: the saved conversation and its undoable file changes continue.
    bool ContinueSavedChat = false;
    bool FocusInput = false;
    std::optional<agent::RebuildRestartOptions> RestartRequested;
    bool ContinuesGame = false;
    std::optional<agent::AiChatRestartInfo> PendingRestartResult;
    std::size_t DrawnEntryCount = 0;
    std::size_t DrawnLastEntrySize = 0;
};

}  // namespace plana::devtools

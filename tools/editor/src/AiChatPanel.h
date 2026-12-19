#pragma once

#include <filesystem>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/AgentIpcServer.h"
#include "plana/agent/AgentUndoJournal.h"
#include "plana/agent/AiChatCodeCheckpoint.h"
#include "plana/agent/AiChatRestart.h"
#include "plana/agent/AiChatSession.h"
#include "plana/core/Types.h"
#include "plana/ui/UiWorld.h"

namespace plana::runtime {
class Runtime;
}

namespace plana::editor {

class EditorShell;
struct EditorShellResource;

struct AiChatContextInfo {
    std::string GameProject;
    std::string ScenePath;
    std::string SelectedName;
    std::string SelectedUuid;
    u64 SimTick = 0;
    bool SimulationPaused = false;
    f64 PlaySpeed = 1.0;
};

[[nodiscard]] std::string BuildAiChatContextHeader(const AiChatContextInfo& Info);

[[nodiscard]] std::filesystem::path GetDefaultAiChatStateDirectory();

class AiChatPanel {
public:
    static constexpr std::size_t MaxShownEntries = 120;

    AiChatPanel(runtime::Runtime& TargetRuntime, std::filesystem::path ChatStateDirectory, bool ConnectAtStart);
    ~AiChatPanel();

    AiChatPanel(const AiChatPanel&) = delete;
    AiChatPanel& operator=(const AiChatPanel&) = delete;

    [[nodiscard]] bool IsConnected() const noexcept;
    [[nodiscard]] const std::shared_ptr<agent::RebuildRestartSwitch>& GetRebuildRestartSwitch() const noexcept {
        return RebuildRestart;
    }
    [[nodiscard]] bool IsContinuingGame() const noexcept {
        return ContinuesGame;
    }
    // Talks to the agent and writes the page's toolbar and rows into Shell; Shown: its tab is selected.
    void Update(bool Shown, const AiChatContextInfo& Info, EditorShell& Shell);
    // The page's buttons, answer buttons, opened details and the field's Enter.
    void RunAction(const ui::UiRequestedAction& Action, const AiChatContextInfo& Info, EditorShell& Shell);
    void Shutdown();
    void StartNewChatAndFocus();

private:
    void LoadAgents();
    [[nodiscard]] bool StartChat();
    void ConnectIfWanted();
    // Sends Typed; false when it did not go out (no agent could start).
    [[nodiscard]] bool SendInput(const AiChatContextInfo& Info, std::string_view Typed);
    void StartNewChat();
    void SelectAgent(std::size_t Index);
    void SaveSessionIdIfChanged();
    void UpdateToolbar(EditorShellResource& State);
    void UpdateRows(EditorShellResource& State);
    void UpdateRebuildRestart();
    [[nodiscard]] bool StartRebuildRestart(agent::RebuildRestartOptions Options);
    void LoadRestartedGame(agent::AiChatRestartInfo& Info);
    void SendRestartResult(const AiChatContextInfo& Info);
    [[nodiscard]] std::string MakeContextHeader(const AiChatContextInfo& Info);
    void UpdateTurnRecording();
    void BeginUndoTurn();
    void EndUndoTurn();
    void UndoLastReply();
    void ForgetUndoTurns();
    void SaveCodeCheckpoints();
    [[nodiscard]] std::string DescribeLastUndoTurn() const;

    struct UndoTurn {
        bool HasWorldEdits = false;
        std::optional<agent::AiChatCodeCheckpoint> Code;
    };

    runtime::Runtime* RuntimePtr = nullptr;
    std::filesystem::path StateDirectory;
    bool AutoConnect = false;
    bool AutoConnectDone = false;
    agent::AgentUndoJournal UndoJournal;
    std::vector<UndoTurn> UndoTurns;
    bool TurnOpen = false;
    std::optional<agent::AiChatCodeCheckpoint> OpenCodeCheckpoint;
    u64 NextCheckpointNumber = 1;
    std::string PendingNotice;
    u64 LogSequenceSeen = 0;
    agent::AiChatSession Chat;
    std::unique_ptr<agent::AgentIpcServer> IpcServer;
    std::shared_ptr<agent::RebuildRestartSwitch> RebuildRestart = std::make_shared<agent::RebuildRestartSwitch>();
    std::vector<agent::AiChatAgentConfig> Agents;
    std::size_t SelectedAgent = 0;
    bool AgentsLoaded = false;
    std::string SavedSessionId;
    bool ContinueSavedChat = false;
    bool FocusInput = false;
    std::optional<agent::RebuildRestartOptions> RestartRequested;
    bool ContinuesGame = false;
    std::optional<agent::AiChatRestartInfo> PendingRestartResult;
    // Rows (entry indexes) whose tool details are opened.
    std::set<std::size_t> OpenDetails;
    std::optional<u64> ShownEntriesRevision;
};

}  // namespace plana::editor

#pragma once

#include <array>
#include <filesystem>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "AiChatUndo.h"
#include "ShellPanel.h"
#include "plana/agent/AgentIpcServer.h"
#include "plana/agent/AiAgentInstaller.h"
#include "plana/agent/AiChatReloadNotice.h"
#include "plana/agent/AiChatRestart.h"
#include "plana/agent/AiChatSession.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/Process.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/GameResource.h"

namespace plana::runtime {
class GameLibrary;
class Runtime;
}  // namespace plana::runtime

#include "plana/core/StringId.h"

namespace plana::editor {

class EditorShell;
// One AI Chat row. Template names its row file: empty for a line of text, or a message (Title the speaker), a tool
// call, permission question or error with details or a finished reply's steps (detail, detail_open: Title shown, Text
// once opened) or an answer button of the question above it (choice). Style is the text style of the line or Title.
struct EditorChatItem {
    std::string Template;
    std::string Title;
    std::string Text;
    std::string Style = "editor_body";

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct EditorChatResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;

    // AI Chat: the agent and mode buttons, the status (string key, its {text}, style), the Stop or Connect button,
    // Undo, how full the agent's context is, the new log errors and warnings, and the conversation rows.
    std::string Agent;
    bool ShowAgent = false;
    std::string Mode;
    bool ShowMode = false;
    std::string Status = "editor.chat.not_connected";
    std::string StatusText;
    std::string StatusStyle = "editor_question";
    std::string StatusIconStyle = "editor_icon_muted";
    std::string Button = "editor.chat.connect";
    std::string ButtonTip = "editor.chat.connect_tip";
    bool ButtonDisabled = false;
    bool UndoDisabled = true;
    std::string UndoTip;
    bool ShowContext = false;
    u64 ContextPercent = 0;
    bool ShowLog = false;
    u64 LogErrors = 0;
    u64 LogWarnings = 0;
    std::string LogStyle = "editor_question";
    std::vector<EditorChatItem> Rows;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct AiChatSelectedEntity {
    std::string Name;
    std::string Uuid;
};

struct AiChatContextInfo {
    std::string GameProject;
    std::string ScenePath;
    // Set while a prefab is open by itself.
    std::string PrefabRootUuid;
    // ScenePath is a particle effect open by itself, and the emitter its Details page shows alone.
    bool ParticleEffectOpen = false;
    std::string SelectedEmitter;
    // The active one last.
    std::vector<AiChatSelectedEntity> Selected;
    u64 SimTick = 0;
    bool SimulationPaused = false;
    f64 PlaySpeed = 1.0;
};

[[nodiscard]] std::string BuildAiChatContextHeader(const AiChatContextInfo& Info);

[[nodiscard]] std::filesystem::path GetDefaultAiChatStateDirectory();

struct ClaimedAiChatDirectory {
    std::filesystem::path Directory;
    // The first Editor's directory: the agents that a person added and the one they picked count in every window.
    std::filesystem::path Shared;
    // Held while the Editor runs; empty only when no lock file could be made there.
    std::optional<platform::ExclusiveFileLock> Lock;
};

// The first of Preferred, Preferred_2, Preferred_3... that no other running Editor holds, so two Editors never share
// undo checkpoints or a restart plan.
// Preferred and its numbered copies, in the order that Editors take them.
[[nodiscard]] std::vector<std::filesystem::path> ListAiChatStateDirectories(const std::filesystem::path& Preferred);
// Refused while an Editor uses it.
[[nodiscard]] core::Result<platform::ExclusiveFileLock> MarkAiChatStateDirectory(
    const std::filesystem::path& Directory
);
[[nodiscard]] ClaimedAiChatDirectory ClaimAiChatStateDirectory(const std::filesystem::path& Preferred);

struct AiChatAgentChoice {
    std::string Name;
    bool Installed = false;
    bool Selected = false;
};

class AiChatPanel {
public:
    [[nodiscard]] static ShellPanel DescribePanel();
    static constexpr std::array Actions = {
        "editor.chat_button"_id,
        "editor.chat_log"_id,
        "editor.chat_input"_id,
        "editor.chat_toggle"_id,
        "editor.chat_choice"_id,
    };

    // The newest rows; the row above them shows as many more.
    static constexpr std::size_t MaxShownRows = 120;

    AiChatPanel(
        agent::EditorCommandRegistry& InCommands,
        ClaimedAiChatDirectory ChatState,
        u16 RestartAgentPort,
        bool ConnectAtStart,
        std::shared_ptr<agent::AiAgentInstaller> AiAgents,
        runtime::GameLibrary* GameLibrary,
        std::optional<u32> CrashedProcessId,
        bool StoppedRestartedProcess,
        EditorShell& InShell
    );
    ~AiChatPanel();

    AiChatPanel(const AiChatPanel&) = delete;
    AiChatPanel& operator=(const AiChatPanel&) = delete;

    [[nodiscard]] bool IsConnected() const noexcept;
    // Talks to the agent and writes the page's toolbar and rows into the shell; Shown: its tab is selected.
    void Update(bool Shown, const AiChatContextInfo& Info);
    // The page's buttons, answer buttons, opened details and the field's Enter.
    void RunAction(const ui::UiRequestedAction& Action, const AiChatContextInfo& Info);
    // This run took over where the one before the restart was, with its unsaved edits.
    [[nodiscard]] bool WentOnAfterRestart() const noexcept {
        return PendingRestart.has_value() && !PendingRestart->FastRestartPath.empty() &&
            PendingRestart->RestoreError.empty();
    }
    // New game code is built and waits for SwapGameCode, which the Editor calls between frames.
    [[nodiscard]] bool IsSwapReady() const noexcept {
        return SwapBuild.has_value();
    }
    [[nodiscard]] bool SwapGameCode();
    // True once after a row was opened or closed: the conversation keeps its place then.
    [[nodiscard]] bool TakeRowToggled() noexcept {
        return std::exchange(RowToggled, false);
    }
    [[nodiscard]] const AiChatUndo& GetUndo() const noexcept {
        return Undo;
    }
    void UndoLastReply();
    // Goes to the agent with the person's next message.
    void TellAgent(const std::string& Text);
    // For the next run of the Editor: what the AI is not told yet and what is typed but not sent.
    void KeepForNextRun() const;
    // Into the message that is being written.
    void TypeFilePaths(const std::vector<std::string>& Files);
    // A message was sent or a question came, which the conversation scrolls down to.
    [[nodiscard]] bool TakeScrollToEnd() noexcept {
        return std::exchange(ScrollsToEnd, false);
    }
    void Shutdown();
    [[nodiscard]] std::vector<AiChatAgentChoice> ListAgents();
    // A reply, a build or an agent's download goes on.
    [[nodiscard]] bool IsBusy() const noexcept {
        return IsRebuildPending() || Chat.IsBusy();
    }
    [[nodiscard]] const agent::AiChatSession& GetSession() const noexcept {
        return Chat;
    }
    // Kept for new chats and the next start.
    void PickMode(const std::string& ModeId);
    // A new chat would end a conversation, a reply or a build.
    [[nodiscard]] bool HasConversation() const;
    // With another agent when AgentIndex, one of ListAgents, is given.
    void StartNewChat(std::optional<std::size_t> AgentIndex);

private:
    void LoadAgents();
    // agents.json may have changed since; the selected agent stays.
    void ReadAgents();
    void SelectAgent(std::size_t AgentIndex);
    void SaveChat() const;
    // Shows a person who looks elsewhere that a reply ended or a question waits.
    void UpdateAttention(bool Shown);
    // Starts the selected agent; asks which one the person wants when its program is not on this PC.
    void StartChat();
    [[nodiscard]] std::optional<platform::ProcessLaunchOptions> FindProgram(
        const agent::AiChatAgentConfig& Agent
    ) const;
    void AskWhichAgent();
    // The person asked for the selected agent: starts it, downloading it first when it is missing.
    void ConnectOrDownload();
    [[nodiscard]] bool IsDownloading() const noexcept {
        return DownloadNote.has_value();
    }
    void StopDownload();
    void UpdateDownload();
    void ShowDownloadProgress(std::size_t Note);
    void UpdateSessionClaim();
    void AnswerEntry(std::size_t EntryIndex, const agent::AiChatChoice& Choice);
    // Starts the chat when it is not running; false when it could not start, which the chat says.
    [[nodiscard]] bool EnsureChatRuns();
    void ConnectIfWanted();
    // Sends Typed; false when it did not go out (no agent could start).
    [[nodiscard]] bool SendInput(const AiChatContextInfo& Info, std::string_view Typed);
    // The person's message sent before or after the one in the input field, as Up and Down in a terminal.
    void RecallMessage(bool Before, const std::string& Typed);
    [[nodiscard]] std::vector<std::string> ListSentMessages() const;
    void SaveSessionIdIfChanged();
    void UpdateToolbar(EditorChatResource& State);
    enum class ChatRowKind : u8 { Entry, Choice, Steps, Omitted, Waiting };
    // Index: of the chat entry; the finished turn whose steps the row stands for; how many rows are left out; the place
    // in the line of messages that wait. Choice: which answer of the entry.
    struct ChatRow {
        ChatRowKind Kind = ChatRowKind::Entry;
        std::size_t Index = 0;
        std::size_t Choice = 0;
    };
    [[nodiscard]] std::vector<ChatRow> ListRows() const;
    [[nodiscard]] EditorChatItem MakeRow(const ChatRow& Source) const;
    [[nodiscard]] EditorChatItem MakeEntryRow(const agent::AiChatEntry& Entry, bool Toggled) const;
    void UpdateRows(EditorChatResource& State);
    void RequestRebuild(agent::RebuildRestartOptions Options, std::string_view Note);
    // The AI's new code is waiting for its reply to end, being built or about to be taken over.
    [[nodiscard]] bool IsRebuildPending() const noexcept {
        return RestartRequested.has_value() || Rebuilding.has_value() || SwapBuild.has_value();
    }
    void CancelRebuild();
    void UpdateRebuildRestart();
    [[nodiscard]] bool StartRebuild();
    void FinishRebuild(agent::AiChatRebuildResult Build);
    // The chat says why when no restart could start, and the engine keeps running.
    void RestartEngine(agent::RebuildRestartOptions Options, f64 BuildSec);
    void LoadRestartedGame(agent::AiChatRestart& Restart);
    void SendRestart(const AiChatContextInfo& Info);
    void SendEngineNotice(const AiChatContextInfo& Info);
    void SendReloadNotice(const AiChatContextInfo& Info);
    [[nodiscard]] std::string MakeContextHeader(const AiChatContextInfo& Info);
    void UpdateReplies();

    agent::EditorCommandRegistry& Commands;
    EditorShell& Shell;
    runtime::Runtime* RuntimePtr = nullptr;
    std::filesystem::path StateDirectory;
    std::filesystem::path SharedDirectory;
    std::optional<platform::ExclusiveFileLock> StateLock;
    u16 AgentPort = 0;
    bool AutoConnect = false;
    bool AutoConnectDone = false;
    u64 SessionClaimId = 0;
    bool HoldsSessionClaim = false;
    bool ScrollsToEnd = false;
    std::shared_ptr<agent::AiAgentInstaller> Installer;
    // Chat entries: the open question which agent to use, and the progress of the wanted download.
    std::optional<std::size_t> AgentQuestion;
    std::optional<std::size_t> DownloadNote;
    AiChatUndo Undo;
    std::string PendingNotice;
    std::string KeptDraft;
    u64 LogSequenceSeen = 0;
    agent::AiChatSession Chat;
    std::unique_ptr<agent::AgentIpcServer> IpcServer;
    std::vector<agent::AiChatAgentConfig> Agents;
    std::size_t SelectedAgent = 0;
    bool AgentsLoaded = false;
    std::string SavedSessionId;
    std::string PickedModeId;
    bool ContinueSavedChat = false;
    bool FocusInput = false;
    // The sent message the input field shows again, and what was typed there before.
    std::optional<std::size_t> RecalledMessage;
    std::string TypedBeforeRecall;
    runtime::GameLibrary* Library = nullptr;
    std::optional<agent::RebuildRestartOptions> RestartRequested;
    // The build that runs now and what was asked for it.
    agent::AiChatRebuild Rebuild{platform::Utf8ToPath(platform::GetCurrentExecutablePath())};
    std::optional<agent::RebuildRestartOptions> Rebuilding;
    std::optional<agent::AiChatRebuildResult> SwapBuild;
    std::string EngineNotice;
    agent::AiChatReloadNotice ReloadNotice;
    std::optional<agent::AiChatRestart> PendingRestart;
    // Entry indexes whose details were opened (of an unanswered question: closed), and finished turns whose steps are.
    std::set<std::size_t> OpenDetails;
    std::set<std::size_t> OpenTurns;
    std::vector<ChatRow> ShownRows;
    std::size_t RowLimit = MaxShownRows;
    bool WasAnswering = false;
    bool WasAsking = false;
    bool HasNewReply = false;
    std::optional<std::chrono::steady_clock::time_point> LastReplyEnd;
    bool RowToggled = false;
    std::optional<u64> ShownEntriesRevision;
    std::string ShownLanguage;
};

}  // namespace plana::editor

#include "AiChatPanel.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <ranges>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "EditorShell.h"
#include "plana/agent/AiAgentInstaller.h"
#include "plana/agent/EditSource.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/AsciiText.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/LogHistory.h"
#include "plana/core/Utf8Text.h"
#include "plana/platform/CrashHandler.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/Process.h"
#include "plana/runtime/GameLibrary.h"
#include "plana/runtime/Runtime.h"

namespace plana::editor {

const core::TypeDescriptor& EditorChatItem::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<EditorChatItem>("One row of the Editor's AI Chat")
                                                       .Field("Template", &EditorChatItem::Template)
                                                       .Field("Title", &EditorChatItem::Title)
                                                       .Field("Text", &EditorChatItem::Text)
                                                       .Field("Style", &EditorChatItem::Style)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& EditorChatResource::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<EditorChatResource>("What the AI Chat page shows")
                                                       .Field("Agent", &EditorChatResource::Agent)
                                                       .Field("ShowAgent", &EditorChatResource::ShowAgent)
                                                       .Field("Mode", &EditorChatResource::Mode)
                                                       .Field("ShowMode", &EditorChatResource::ShowMode)
                                                       .Field("Status", &EditorChatResource::Status)
                                                       .Field("StatusText", &EditorChatResource::StatusText)
                                                       .Field("StatusStyle", &EditorChatResource::StatusStyle)
                                                       .Field("StatusIconStyle", &EditorChatResource::StatusIconStyle)
                                                       .Field("Button", &EditorChatResource::Button)
                                                       .Field("ButtonTip", &EditorChatResource::ButtonTip)
                                                       .Field("ButtonDisabled", &EditorChatResource::ButtonDisabled)
                                                       .Field("UndoDisabled", &EditorChatResource::UndoDisabled)
                                                       .Field("UndoTip", &EditorChatResource::UndoTip)
                                                       .Field("ShowContext", &EditorChatResource::ShowContext)
                                                       .Field("ContextPercent", &EditorChatResource::ContextPercent)
                                                       .Field("ShowLog", &EditorChatResource::ShowLog)
                                                       .Field("LogErrors", &EditorChatResource::LogErrors)
                                                       .Field("LogWarnings", &EditorChatResource::LogWarnings)
                                                       .Field("LogStyle", &EditorChatResource::LogStyle)
                                                       .Field("Rows", &EditorChatResource::Rows)
                                                       .Build();
    return Descriptor;
}

ShellPanel AiChatPanel::DescribePanel() {
    return {
        .Screen = "engine://editor/ui/panels/ai_chat.ui.json",
        .Parent = "tools",
        .RegisterResource = &RegisterPanelResource<EditorChatResource>,
    };
}

namespace {

constexpr std::string_view ChatInstructions =
    "You are the AI chat inside Plana Engine Editor. The person plays the game in it and talks to you from it. "
    "Editor opens each scene paused until the person presses Play (F8); sim_step still advances it. The MCP "
    "server named plana controls exactly this running engine instance (world_query, entity_patch, "
    "sim_step, render_capture, tuning_patch, scene_save and the rest); use it to look at and change the game, and "
    "capture a frame to check visual changes, and log_read to see warnings and errors after a change. Each message "
    "starts with [Plana Editor] lines describing the current game, scene, selection, simulation tick and speed, new "
    "log problems, and an undo the person did (the Undo button takes back your last reply: its world edits and the "
    "files it changed). When the person says something just looked wrong, call replay_save right away (the engine "
    "keeps the input since the scene started), then replay_play it with watch_last_sec (e.g. 10) to see it again "
    "and inspect the paused end; replay_inspect tells whether it reproduced. Follow AGENTS.md. Save the scene only "
    "when the person asks. Do not call engine_quit unless the person asks. Actions that need approval show buttons to "
    "the person. This executable is running, so do not build it yourself (the link would fail): after changing "
    "C++ call the plana tool engine_rebuild_restart and end your reply; the engine rebuilds while the game runs, goes "
    "on where the game was with the new code and sends you the build result.\n"
    "How to reply: in the person's language, the result first, one to three sentences for a simple question or change; "
    "the chat panel is small. Do not announce what you are about to do, narrate your steps or repeat at the end what "
    "you did: the panel lists your tool calls. Name files, code and internal names only when asked or when the person "
    "has to act on them. Write plain text: the panel shows Markdown marks, tables and code fences as they are typed. "
    "Say in full what failed, what you did not check and any risk, however long that makes the "
    "reply.";

// Added to ChatInstructions in an engine that came from the installer.
constexpr std::string_view InstalledEngineInstructions =
    "\nThis is an installed engine without its C++ source and AGENTS.md: change the game through the MCP server and "
    "the "
    "JSON files in content/ and games/*/content/, and never call engine_rebuild_restart.";

constexpr std::string_view MessageRow = "engine://editor/ui/chat_rows/message.ui.json";
constexpr std::string_view DetailRow = "engine://editor/ui/chat_rows/detail.ui.json";
constexpr std::string_view DetailOpenRow = "engine://editor/ui/chat_rows/detail_open.ui.json";
constexpr std::string_view ChoiceRow = "engine://editor/ui/chat_rows/choice.ui.json";
constexpr std::string_view InputField = "chat_input";
constexpr std::size_t MaxStepCharacters = 60;

[[nodiscard]] std::filesystem::path GetExecutableDirectory() {
    return platform::Utf8ToPath(platform::VirtualFileSystem::GetExecutableDirectory());
}

[[nodiscard]] std::filesystem::path FindRepositoryRoot(const std::filesystem::path& Start) {
    std::error_code Error;
    for (std::filesystem::path Directory = Start; !Directory.empty(); Directory = Directory.parent_path()) {
        if (std::filesystem::is_regular_file(Directory / "AGENTS.md", Error) &&
            std::filesystem::is_regular_file(Directory / "CMakePresets.json", Error)) {
            return Directory;
        }
        if (Directory == Directory.parent_path()) {
            break;
        }
    }
    return {};
}

[[nodiscard]] std::filesystem::path GetRestartPlanPath(const std::filesystem::path& StateDirectory) {
    return StateDirectory / "restart_plan.json";
}

[[nodiscard]] std::filesystem::path GetFastRestartPath(const std::filesystem::path& StateDirectory) {
    return StateDirectory / "fast_restart.json";
}

[[nodiscard]] i64 GetUnixTimeMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

[[nodiscard]] std::filesystem::path GetUndoDirectory(const std::filesystem::path& StateDirectory) {
    return StateDirectory / "undo";
}

[[nodiscard]] std::filesystem::path GetPendingNoticePath(const std::filesystem::path& StateDirectory) {
    return GetUndoDirectory(StateDirectory) / "pending_notice.txt";
}

[[nodiscard]] std::filesystem::path GetDraftPath(const std::filesystem::path& StateDirectory) {
    return GetUndoDirectory(StateDirectory) / "draft.txt";
}

void KeepText(const std::filesystem::path& Path, const std::string& Text) {
    if (Text.empty()) {
        return;
    }
    std::error_code FileError;
    std::filesystem::create_directories(Path.parent_path(), FileError);
    if (const core::Result<void> Kept = platform::WriteFileAtomic(Path, std::vector<u8>(Text.begin(), Text.end()));
        !Kept) {
        PLANA_LOG_WARN("AI chat: a text for the next run was not kept: {}", Kept.error().Message);
    }
}

[[nodiscard]] std::string TakeKeptText(const std::filesystem::path& Path) {
    std::string Text = platform::ReadFileText(Path).value_or(std::string());
    std::error_code Error;
    std::filesystem::remove(Path, Error);
    return Text;
}

struct SavedChat {
    std::string AgentId;
    std::string SessionId;
    std::string ModeId;
};

[[nodiscard]] SavedChat ReadSavedChat(const std::filesystem::path& StateDirectory) {
    const core::Result<std::string> Text = platform::ReadFileText(StateDirectory / "session.json");
    if (!Text) {
        return {};
    }
    const core::Result<core::Json> Root = core::Json::Parse(*Text);
    if (!Root) {
        PLANA_LOG_WARN("The last AI chat cannot be continued, session.json is damaged: {}", Root.error().Message);
        return {};
    }
    return SavedChat{
        .AgentId = Root->StringOr("agent"),
        .SessionId = Root->StringOr("session_id"),
        .ModeId = Root->StringOr("mode")
    };
}

void WriteSavedChat(const std::filesystem::path& StateDirectory, const SavedChat& Chat) {
    std::error_code Error;
    std::filesystem::create_directories(StateDirectory, Error);
    const std::string Text = core::ToCanonicalJsonText(
        core::Json{{"agent", Chat.AgentId}, {"session_id", Chat.SessionId}, {"mode", Chat.ModeId}}
    );
    if (const core::Result<void> Done =
            platform::WriteFileAtomic(StateDirectory / "session.json", std::vector<u8>(Text.begin(), Text.end()));
        !Done) {
        PLANA_LOG_WARN("The AI chat cannot be continued after a restart: {}", Done.error().Message);
    }
}

[[nodiscard]] std::string DescribeSteps(
    const EditorShell& Shell,
    const std::vector<agent::AiChatEntry>& Entries,
    u32 Turn
) {
    std::size_t Calls = 0;
    std::size_t Messages = 0;
    std::size_t Failed = 0;
    for (const agent::AiChatEntry& Entry : Entries) {
        if (Entry.StepOfTurn == Turn) {
            Calls += Entry.Kind == agent::AiChatEntryKind::ToolCall ? 1u : 0u;
            Messages += Entry.Kind == agent::AiChatEntryKind::Assistant ? 1u : 0u;
            Failed += Entry.IsError ? 1u : 0u;
        }
    }
    return Shell.Translate(
        Failed > 0u ? "editor.chat.steps_failed" : "editor.chat.steps",
        {{"calls", Calls}, {"messages", Messages}, {"failed", Failed}}
    );
}

}  // namespace

std::string BuildAiChatContextHeader(const AiChatContextInfo& Info) {
    std::string Selection;
    for (const AiChatSelectedEntity& Entity : Info.Selected) {
        Selection += std::format(
            "{}{} (uuid {})",
            Selection.empty() ? "" : ", ",
            Entity.Name.empty() ? std::string_view("unnamed") : std::string_view(Entity.Name),
            Entity.Uuid
        );
    }
    const std::string Simulation = Info.SimulationPaused ? std::string("paused")
        : (std::abs(Info.PlaySpeed - 1.0) < 1.0e-6)      ? std::string("running")
                                                         : std::format("running at {:g}x speed", Info.PlaySpeed);
    std::string Document = std::format("scene={}", Info.ScenePath.empty() ? std::string("none") : Info.ScenePath);
    if (!Info.PrefabRootUuid.empty()) {
        Document = std::format(
            "open prefab={} (root uuid {}; edits and scene_save go to this file, render_turnaround shows it)",
            Info.ScenePath,
            Info.PrefabRootUuid
        );
    } else if (Info.ParticleEffectOpen) {
        Document = std::format(
            "open particle effect={} (particle_inspect reads it, particle_patch changes it live, render_record shows "
            "it "
            "over time, scene_save writes it){}",
            Info.ScenePath,
            Info.SelectedEmitter.empty() ? std::string() : std::format("; selected emitter={}", Info.SelectedEmitter)
        );
    }
    return std::format(
        "[Plana Editor] game={}; {}; selected={}; tick={}; simulation={}",
        Info.GameProject.empty() ? std::string("none (engine viewer)") : Info.GameProject,
        Document,
        Selection.empty() ? std::string("none") : Selection,
        Info.SimTick,
        Simulation
    );
}

std::filesystem::path GetDefaultAiChatStateDirectory() {
    return GetExecutableDirectory() / "ai_chat";
}

std::vector<std::filesystem::path> ListAiChatStateDirectories(const std::filesystem::path& Preferred) {
    constexpr u32 MaxEditors = 16;
    std::vector<std::filesystem::path> Directories{Preferred};
    for (u32 Number = 2; Number <= MaxEditors; ++Number) {
        Directories.push_back(Preferred);
        Directories.back() += std::format("_{}", Number);
    }
    return Directories;
}

core::Result<platform::ExclusiveFileLock> MarkAiChatStateDirectory(const std::filesystem::path& Directory) {
    return platform::ExclusiveFileLock::TryAcquire(Directory / "in_use.lock");
}

ClaimedAiChatDirectory ClaimAiChatStateDirectory(const std::filesystem::path& Preferred) {
    const std::vector<std::filesystem::path> Directories = ListAiChatStateDirectories(Preferred);
    for (const std::filesystem::path& Directory : Directories) {
        core::Result<platform::ExclusiveFileLock> Lock = MarkAiChatStateDirectory(Directory);
        if (Lock) {
            ClaimedAiChatDirectory Claimed{.Directory = Directory, .Shared = Preferred, .Lock = std::nullopt};
            Claimed.Lock.emplace(std::move(*Lock));
            return Claimed;
        }
        if (Lock.error().Code != core::ErrorCode::Refused) {
            PLANA_LOG_WARN("AI chat state is not locked: {}", Lock.error().Message);
            return {.Directory = Preferred, .Shared = Preferred, .Lock = std::nullopt};
        }
    }
    PLANA_LOG_WARN(
        "AI chat: {} Editors already hold '{}' and its numbered copies",
        Directories.size(),
        platform::PathToUtf8(Preferred)
    );
    return {.Directory = Preferred, .Shared = Preferred, .Lock = std::nullopt};
}

AiChatPanel::AiChatPanel(
    agent::EditorCommandRegistry& InCommands,
    ClaimedAiChatDirectory ChatState,
    u16 RestartAgentPort,
    bool ConnectAtStart,
    std::shared_ptr<agent::AiAgentInstaller> AiAgents,
    runtime::GameLibrary* GameLibrary,
    std::optional<u32> CrashedProcess,
    EditorShell& InShell
)
    : Commands(InCommands)
    , Shell(InShell)
    , RuntimePtr(&InCommands.GetRuntime())
    , StateDirectory(std::move(ChatState.Directory))
    , SharedDirectory(std::move(ChatState.Shared))
    , StateLock(std::move(ChatState.Lock))
    , AgentPort(RestartAgentPort)
    , AutoConnect(ConnectAtStart)
    , SessionClaimId(InCommands.GetAgentSessionClaim().MakeConnectionId())
    , Installer(
          AiAgents != nullptr ? std::move(AiAgents)
                              : std::make_shared<agent::AiAgentInstaller>(
                                    GetExecutableDirectory() / "ai_agents",
                                    agent::MakeInternetAiAgentSource()
                                )
      )
    , Undo(InCommands, InShell, FindRepositoryRoot(GetExecutableDirectory()), GetUndoDirectory(StateDirectory))
    , Library(GameLibrary) {
    Commands.GetRebuildRestartSwitch().SetAvailable(true);
    PendingRestartResult = agent::TakeAiChatRestartResult(GetRestartPlanPath(StateDirectory).string());
    if (PendingRestartResult.has_value()) {
        LoadRestartedGame(*PendingRestartResult);
    }
    LogSequenceSeen = RuntimePtr->GetLogHistory().GetLastSequence();

    if (CrashedProcess.has_value()) {
        EngineNotice = agent::BuildAiChatCrashMessage(platform::FindCrashReport(*CrashedProcess));
    }
    ContinueSavedChat = PendingRestartResult.has_value() || CrashedProcess.has_value();
    if (!ContinueSavedChat) {
        Undo.Forget();
        return;
    }
    Undo.ContinueSaved();
    PendingNotice = TakeKeptText(GetPendingNoticePath(StateDirectory));
    KeptDraft = TakeKeptText(GetDraftPath(StateDirectory));
}

AiChatPanel::~AiChatPanel() {
    Shutdown();
}

bool AiChatPanel::IsConnected() const noexcept {
    return Chat.IsReady();
}

void AiChatPanel::Shutdown() {
    Commands.GetRebuildRestartSwitch().SetAvailable(false);
    Installer->Cancel();
    Chat.Stop();
    Commands.GetAgentSessionClaim().Release(SessionClaimId);
    if (IpcServer != nullptr) {
        IpcServer->Stop();
        IpcServer.reset();
    }
}

void AiChatPanel::LoadAgents() {
    if (AgentsLoaded) {
        return;
    }
    AgentsLoaded = true;
    ReadAgents();
    SavedChat Saved = ReadSavedChat(StateDirectory);
    if (Saved.AgentId.empty()) {
        Saved.AgentId = ReadSavedChat(SharedDirectory).AgentId;
    }
    const auto Found = std::ranges::find(Agents, Saved.AgentId, &agent::AiChatAgentConfig::Id);
    SelectedAgent = (Found != Agents.end()) ? static_cast<std::size_t>(Found - Agents.begin()) : 0u;
    SavedSessionId = (ContinueSavedChat && Found != Agents.end()) ? Saved.SessionId : std::string();
    PickedModeId = Found != Agents.end() ? Saved.ModeId : std::string();
}

void AiChatPanel::ReadAgents() {
    const std::string SelectedId = Agents.empty() ? std::string() : Agents[SelectedAgent].Id;
    core::Result<std::vector<agent::AiChatAgentConfig>> Loaded =
        agent::LoadAiChatAgents((SharedDirectory / "agents.json").string());
    if (Loaded) {
        Agents = *std::move(Loaded);
    } else {
        Chat.AddNote(agent::AiChatEntryKind::Error, Loaded.error().Message);
        Agents = agent::GetBuiltinAiChatAgents();
    }
    const auto Found = std::ranges::find(Agents, SelectedId, &agent::AiChatAgentConfig::Id);
    SelectedAgent = Found != Agents.end() ? static_cast<std::size_t>(Found - Agents.begin()) : 0u;
}

void AiChatPanel::StartChat() {
    LoadAgents();
    if (Agents.empty() || IsDownloading()) {
        return;
    }
    const agent::AiChatAgentConfig& Agent = Agents[SelectedAgent];
    std::optional<platform::ProcessLaunchRequest> Program = FindProgram(Agent);
    if (!Program.has_value()) {
        if (Agent.RegistryId.empty()) {
            Chat.AddNote(
                agent::AiChatEntryKind::Error,
                Shell.Translate("editor.chat.agent_not_found", {{"name", Agent.DisplayName}, {"hint", Agent.SetupHint}})
            );
        } else {
            AskWhichAgent();
        }
        return;
    }
    if (IpcServer == nullptr) {
        IpcServer = std::make_unique<agent::AgentIpcServer>(Commands, std::string(AiChatSessionId));
        // Not announced: a session outside the chat that attached here would be taken for the chat.
        const agent::AgentIpcServerConfig ServerConfig{.Port = 0, .WriteTokenFile = false};
        if (const core::Result<void> Started = IpcServer->Start(ServerConfig); !Started) {
            IpcServer.reset();
            Chat.AddNote(
                agent::AiChatEntryKind::Error,
                Shell.Translate("editor.chat.server_failed", {{"reason", Started.error().Message}})
            );
            return;
        }
    }

    agent::AiChatConfig Config;
    Config.Agent = Agent;
    Config.Program = *std::move(Program);
    const std::filesystem::path RepositoryRoot = FindRepositoryRoot(GetExecutableDirectory());
    Config.WorkingDirectory = platform::PathToUtf8(RepositoryRoot.empty() ? GetExecutableDirectory() : RepositoryRoot);
    Config.McpServers = {agent::MakeEngineMcpServer(IpcServer->GetBoundPort(), IpcServer->GetAuthToken())};
    Config.ResumeSessionId = SavedSessionId;
    Config.PickedModeId = PickedModeId;
    Config.Instructions = std::string(ChatInstructions);
    if (RepositoryRoot.empty()) {
        Config.Instructions += InstalledEngineInstructions;
    }
    if (const core::Result<void> Started = Chat.Start(Config); !Started) {
        PLANA_LOG_ERROR("AI chat: {}", Started.error().Message);
        return;
    }
    Chat.SetHoldQueuedTurns(true);
    if (StateDirectory != SharedDirectory && Config.ResumeSessionId.empty()) {
        Chat.AddNote(agent::AiChatEntryKind::Status, Shell.Translate("editor.chat.own_conversation"));
    }
    PLANA_LOG_INFO(
        "AI chat started with {} (agent port {}, repository '{}')",
        Config.Agent.DisplayName,
        IpcServer->GetBoundPort(),
        Config.WorkingDirectory
    );
}

std::optional<platform::ProcessLaunchRequest> AiChatPanel::FindProgram(const agent::AiChatAgentConfig& Agent) const {
    std::optional<platform::ProcessLaunchRequest> OnPath = agent::FindAiChatAgentOnPath(Agent);
    return OnPath.has_value() || Agent.RegistryId.empty() ? std::move(OnPath)
                                                          : Installer->FindInstalled(Agent.RegistryId);
}

void AiChatPanel::AskWhichAgent() {
    if (AgentQuestion.has_value()) {
        return;
    }
    std::vector<agent::AiChatChoice> Choices;
    Choices.reserve(Agents.size());
    for (const agent::AiChatAgentConfig& Agent : Agents) {
        Choices.push_back({.Id = Agent.Id, .Name = Agent.DisplayName});
    }
    AgentQuestion = Chat.AddQuestion(Shell.Translate("editor.chat.which_agent"), std::move(Choices));
}

void AiChatPanel::ConnectOrDownload() {
    LoadAgents();
    if (Agents.empty() || Chat.IsRunning() || IsDownloading()) {
        return;
    }
    const agent::AiChatAgentConfig& Agent = Agents[SelectedAgent];
    if (const std::optional<std::size_t> Question = std::exchange(AgentQuestion, std::nullopt)) {
        Chat.CloseQuestion(*Question, Agent.DisplayName);
    }
    if (Agent.RegistryId.empty() || FindProgram(Agent).has_value()) {
        StartChat();
        return;
    }
    DownloadNote = Chat.AddNote(
        agent::AiChatEntryKind::Status,
        Shell.Translate("editor.chat.downloading_agent", {{"name", Agent.DisplayName}})
    );
}

void AiChatPanel::StopDownload() {
    if (const std::optional<std::size_t> Note = std::exchange(DownloadNote, std::nullopt)) {
        Chat.ChangeNote(*Note, Shell.Translate("editor.chat.download_stopped"));
        Installer->Cancel();
    }
}

void AiChatPanel::UpdateDownload() {
    const std::optional<core::Result<void>> Result = Installer->TakeResult();
    if (!DownloadNote.has_value()) {
        return;
    }
    const std::size_t Note = *DownloadNote;
    if (Installer->IsRunning()) {
        ShowDownloadProgress(Note);
        return;
    }
    const agent::AiChatAgentConfig& Agent = Agents[SelectedAgent];
    // One that was stopped ends a little later than its note, and the next one starts after it.
    const bool Stopped = Result.has_value() && !*Result && Result->error().Code == core::ErrorCode::Cancelled;
    if (!Result.has_value() || Stopped) {
        Installer->Start(Agent.RegistryId, Agent.DisplayName);
        return;
    }
    DownloadNote.reset();
    if (!*Result) {
        Chat.ChangeNote(Note, Shell.Translate("editor.chat.download_failed", {{"name", Agent.DisplayName}}));
        Chat.AddNote(
            agent::AiChatEntryKind::Error,
            Shell.Translate("editor.chat.download_retry", {{"reason", Result->error().Message}})
        );
        return;
    }
    Chat.ChangeNote(Note, Shell.Translate("editor.chat.downloaded_agent", {{"name", Agent.DisplayName}}));
    StartChat();
}

void AiChatPanel::ShowDownloadProgress(std::size_t Note) {
    const agent::AiAgentInstallProgress Progress = Installer->GetProgress();
    if (Progress.TotalBytes == 0u) {
        Chat.ChangeNote(
            Note,
            Progress.Name.empty() ? Shell.Translate("editor.chat.downloading")
                                  : Shell.Translate("editor.chat.downloading_agent", {{"name", Progress.Name}})
        );
        return;
    }
    constexpr u64 Megabyte = 1'000'000;
    const u64 Total = std::max<u64>(1u, Progress.TotalBytes / Megabyte);
    Chat.ChangeNote(
        Note,
        Progress.DownloadedBytes == Progress.TotalBytes
            ? Shell.Translate("editor.chat.unpacking_agent", {{"name", Progress.Name}})
            : Shell.Translate(
                  "editor.chat.downloading_amount",
                  {{"name", Progress.Name},
                   {"done", std::format("{}", Progress.DownloadedBytes / Megabyte)},
                   {"total", std::format("{}", Total)}}
              )
    );
}

void AiChatPanel::UpdateSessionClaim() {
    // Agent sessions outside the Editor look for an engine that no chat works on.
    agent::AgentSessionClaim& Claim = Commands.GetAgentSessionClaim();
    if (!Chat.IsRunning()) {
        Claim.Release(SessionClaimId);
        HoldsSessionClaim = false;
    } else if (!HoldsSessionClaim) {
        HoldsSessionClaim = Claim.TryTake(SessionClaimId);
    }
}

void AiChatPanel::AnswerEntry(std::size_t EntryIndex, const agent::AiChatChoice& Choice) {
    if (!Chat.Answer(EntryIndex, Choice.Id) || EntryIndex != AgentQuestion) {
        return;
    }
    AgentQuestion.reset();
    const auto Chosen = std::ranges::find(Agents, Choice.Id, &agent::AiChatAgentConfig::Id);
    if (Chosen == Agents.end()) {
        return;
    }
    SelectAgent(static_cast<std::size_t>(Chosen - Agents.begin()));
    ConnectOrDownload();
}

bool AiChatPanel::EnsureChatRuns() {
    if (!Chat.IsRunning()) {
        StartChat();
    }
    return Chat.IsRunning();
}

bool AiChatPanel::SendInput(const AiChatContextInfo& Info, std::string_view Typed) {
    const std::string Text(core::TrimAscii(Typed));
    if (Text.empty()) {
        return true;
    }
    if (!EnsureChatRuns()) {
        return false;
    }
    Chat.Send(Text, agent::IsAiChatCommand(Text) ? std::string() : MakeContextHeader(Info));
    ScrollsToEnd = true;
    ReloadNotice.OnPersonMessage();
    return true;
}

std::vector<std::string> AiChatPanel::ListSentMessages() const {
    std::vector<std::string> Sent;
    for (const agent::AiChatEntry& Entry : Chat.GetEntries()) {
        if (Entry.Kind == agent::AiChatEntryKind::User) {
            Sent.push_back(Entry.Text);
        }
    }
    std::ranges::move(Chat.GetQueuedPersonMessages(), std::back_inserter(Sent));
    return Sent;
}

void AiChatPanel::RecallMessage(bool Before, const std::string& Typed) {
    const std::vector<std::string> Sent = ListSentMessages();
    const std::size_t From = std::min(RecalledMessage.value_or(Sent.size()), Sent.size());
    if (From == (Before ? 0u : Sent.size())) {
        return;
    }
    if (!RecalledMessage.has_value()) {
        TypedBeforeRecall = Typed;
    }
    const std::size_t To = Before ? From - 1u : From + 1u;
    RecalledMessage = To < Sent.size() ? std::optional(To) : std::nullopt;
    Shell.EditText(InputField, To < Sent.size() ? Sent[To] : TypedBeforeRecall);
}

std::string AiChatPanel::MakeContextHeader(const AiChatContextInfo& Info) {
    std::string Header = BuildAiChatContextHeader(Info);
    const core::LogHistory& History = RuntimePtr->GetLogHistory();
    const u64 Errors = History.CountOfLevelAfter(LogSequenceSeen, core::LogLevel::Error) +
        History.CountOfLevelAfter(LogSequenceSeen, core::LogLevel::Fatal);
    const u64 Warnings = History.CountOfLevelAfter(LogSequenceSeen, core::LogLevel::Warn);
    if (Errors + Warnings > 0u) {
        Header += std::format(
            "\n[Plana Editor] log: {} new errors, {} new warnings (log_read after_sequence={})",
            Errors,
            Warnings,
            LogSequenceSeen
        );
    }
    LogSequenceSeen = History.GetLastSequence();
    if (Commands.GetUnsavedEditsFile().GetLeftover().has_value()) {
        Header +=
            "\n[Plana Editor] unsaved edits from before a crash wait for the person's answer (Restore in the "
            "dialog, or scene_recover); edits made before that are not kept";
    }
    if (!PendingNotice.empty()) {
        Header += "\n" + PendingNotice;
        PendingNotice.clear();
    }
    return Header;
}

void AiChatPanel::UpdateReplies() {
    Undo.Update();
    if (Undo.IsReplyOpen() && !Chat.IsAnswering()) {
        Undo.EndReply();
    }
    if (!Chat.HasHeldTurn() || IsRebuildPending()) {
        Undo.DropPreparedReply();
    } else if (Undo.PrepareReply()) {
        Undo.BeginReply();
        Chat.SendHeldTurn();
    }
}

void AiChatPanel::UndoLastReply() {
    if (!Undo.CanUndo() || Chat.IsBusy()) {
        return;
    }
    const UndoneAiChatReply Undone = Undo.Undo();
    Chat.AddNote(agent::AiChatEntryKind::Status, Shell.Translate("editor.chat.undone", {{"summary", Undone.Summary}}));
    std::string Notice = std::format("[Plana Editor] undo: the person undid your previous reply ({})", Undone.Summary);
    for (const std::string& Problem : Undone.Problems) {
        Chat.AddNote(agent::AiChatEntryKind::Error, Problem);
        Notice += std::format("\n[Plana Editor] undo problem: {}", Problem);
    }
    TellAgent(Notice);

    if (Undone.NeedsRebuild) {
        Chat.AddNote(agent::AiChatEntryKind::Status, Shell.Translate("editor.chat.rebuild_after_undo"));
        RestartRequested = agent::RebuildRestartOptions{};
    }
}

void AiChatPanel::KeepForNextRun() const {
    KeepText(GetPendingNoticePath(StateDirectory), PendingNotice);
    KeepText(GetDraftPath(StateDirectory), Shell.GetFieldText(InputField));
}

void AiChatPanel::TypeFilePaths(const std::vector<std::string>& Files) {
    for (const std::string& File : Files) {
        Shell.AddFieldLine(InputField, File);
        FocusInput = true;
    }
}

void AiChatPanel::TellAgent(const std::string& Text) {
    // Every line says whose it is, so a continued conversation does not show it as the person's.
    constexpr std::string_view LineStart = "[Plana Editor";
    for (const auto Part : std::views::split(Text, '\n')) {
        const std::string_view Line(Part);
        PendingNotice += PendingNotice.empty() ? "" : "\n";
        PendingNotice += Line.starts_with(LineStart) ? std::string(Line) : std::format("{}] {}", LineStart, Line);
    }
}

std::vector<AiChatAgentChoice> AiChatPanel::ListAgents() {
    LoadAgents();
    ReadAgents();
    std::vector<AiChatAgentChoice> Choices;
    Choices.reserve(Agents.size());
    for (std::size_t Index = 0; Index < Agents.size(); ++Index) {
        Choices.push_back({
            .Name = Agents[Index].DisplayName,
            .Installed = FindProgram(Agents[Index]).has_value(),
            .Selected = Index == SelectedAgent,
        });
    }
    return Choices;
}

bool AiChatPanel::HasConversation() const {
    return IsBusy() || Undo.CanUndo() ||
        std::ranges::contains(Chat.GetEntries(), agent::AiChatEntryKind::User, &agent::AiChatEntry::Kind);
}

void AiChatPanel::StartNewChat(std::optional<std::size_t> AgentIndex) {
    LoadAgents();
    CancelRebuild();
    StopDownload();
    AgentQuestion.reset();
    Chat.Stop();
    Chat.ClearEntries();
    Undo.Forget();
    PendingNotice.clear();
    if (!AgentIndex.has_value()) {
        ReadAgents();
    }
    SelectAgent(AgentIndex.value_or(SelectedAgent));
    RowLimit = MaxShownRows;
    HasNewReply = false;
    LastReplyEnd.reset();
    OpenDetails.clear();
    OpenTurns.clear();
    ShownEntriesRevision.reset();
    AutoConnectDone = false;  // the window stays connected: the new chat starts right away
    FocusInput = true;
}

void AiChatPanel::SaveSessionIdIfChanged() {
    const std::string& Current = Chat.GetSessionId();
    // A chat that ended may have been another agent's.
    if (Chat.IsRunning() && Current != SavedSessionId && !Agents.empty()) {
        SavedSessionId = Current;
        SaveChat();
    }
}

void AiChatPanel::SaveChat() const {
    if (!Agents.empty()) {
        WriteSavedChat(
            StateDirectory,
            {.AgentId = Agents[SelectedAgent].Id, .SessionId = SavedSessionId, .ModeId = PickedModeId}
        );
    }
}

void AiChatPanel::SelectAgent(std::size_t AgentIndex) {
    if (AgentIndex != SelectedAgent) {
        PickedModeId.clear();  // modes are each agent's own
    }
    SelectedAgent = AgentIndex;
    SavedSessionId.clear();
    SaveChat();
}

void AiChatPanel::PickMode(const std::string& ModeId) {
    PickedModeId = ModeId;
    Chat.SetMode(ModeId);
    SaveChat();
}

void AiChatPanel::UpdateRebuildRestart() {
    if (const std::optional<agent::RebuildRestartOptions> Requested =
            Commands.GetRebuildRestartSwitch().TakeRequest()) {
        RestartRequested = Requested;
        Chat.AddNote(agent::AiChatEntryKind::Status, Shell.Translate("editor.chat.rebuild_waits"));
    }
    if (RestartRequested.has_value() && !Rebuilding.has_value() && !SwapBuild.has_value() && !Undo.IsReplyOpen() &&
        !Undo.IsWorking()) {
        const agent::RebuildRestartOptions Options = RestartRequested.value_or(agent::RebuildRestartOptions{});
        RestartRequested.reset();
        if (StartRebuild()) {
            Rebuilding = Options;
        }
    }
    if (Rebuilding.has_value()) {
        if (std::optional<agent::AiChatRebuildResult> Built = Rebuild.TakeResult()) {
            FinishRebuild(*std::move(Built));
        }
    }
}

void AiChatPanel::CancelRebuild() {
    if (!IsRebuildPending()) {
        return;
    }
    Rebuild.Cancel();
    RestartRequested.reset();
    Rebuilding.reset();
    SwapBuild.reset();
    Chat.AddNote(agent::AiChatEntryKind::Status, Shell.Translate("editor.chat.rebuild_stopped"));
    TellAgent("[Plana Editor] rebuild: the person stopped it, so the game still runs the code from before");
}

bool AiChatPanel::StartRebuild() {
    const std::filesystem::path ExecutableDirectory = GetExecutableDirectory();
    const std::filesystem::path RepositoryRoot = FindRepositoryRoot(ExecutableDirectory);
    const std::string BuildDirectory = agent::FindBuildDirectory(ExecutableDirectory.string());
    if (RepositoryRoot.empty() || BuildDirectory.empty()) {
        Chat.AddNote(agent::AiChatEntryKind::Error, Shell.Translate("editor.chat.rebuild_needs_repository"));
        return false;
    }
    const core::Result<void> Started = Rebuild.Start(RepositoryRoot, BuildDirectory, StateDirectory / "rebuild.log");
    if (!Started) {
        Chat.AddNote(
            agent::AiChatEntryKind::Error,
            Shell.Translate("editor.chat.rebuild_failed", {{"reason", Started.error().Message}})
        );
        return false;
    }
    Chat.AddNote(agent::AiChatEntryKind::Status, Shell.Translate("editor.chat.building"));
    return true;
}

void AiChatPanel::FinishRebuild(agent::AiChatRebuildResult Build) {
    const agent::RebuildRestartOptions Options =
        std::exchange(Rebuilding, std::nullopt).value_or(agent::RebuildRestartOptions{});
    if (Build.ExitCode != 0) {
        EngineNotice = agent::BuildAiChatBuildFailedMessage(Build);
    } else if (Library != nullptr && !Build.EngineChanged && !Options.Fresh) {
        SwapBuild = std::move(Build);
    } else {
        RestartEngine(Options);
    }
}

bool AiChatPanel::SwapGameCode() {
    const agent::AiChatRebuildResult Build =
        std::exchange(SwapBuild, std::nullopt).value_or(agent::AiChatRebuildResult{});
    const auto Start = std::chrono::steady_clock::now();
    const core::Result<std::vector<std::string>> Lost = Library->Reload(*RuntimePtr);
    if (!Lost) {
        EngineNotice = agent::BuildAiChatSwapFailedMessage(Lost.error().Message);
        return false;
    }
    const f64 SwapMs = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - Start).count();
    PLANA_LOG_INFO(
        "Game code swapped in: build {:.1f} s, swap {:.0f} ms, {} dropped",
        Build.BuildSec,
        SwapMs,
        Lost->size()
    );
    EngineNotice = agent::BuildAiChatSwapMessage(Build, SwapMs, *Lost);
    return true;
}

void AiChatPanel::SendEngineNotice(const AiChatContextInfo& Info) {
    if (EngineNotice.empty()) {
        return;
    }
    if (!Chat.IsRunning()) {
        StartChat();
    }
    Chat.SendEngineNotice(
        std::exchange(EngineNotice, {}),
        MakeContextHeader(Info),
        agent::AiChatNoticeOrder::BeforeWaitingMessages
    );
}

void AiChatPanel::SendReloadNotice(const AiChatContextInfo& Info) {
    const bool Idle = Chat.IsRunning() && !Chat.IsBusy();
    if (const std::optional<std::string> Notice =
            ReloadNotice.Update(RuntimePtr->GetFileProblems(), Idle, std::chrono::steady_clock::now())) {
        // The AI is woken only for what it probably changed itself; a person who edits a file finishes it in peace.
        constexpr std::chrono::seconds OwnChangeTime{30};
        if (LastReplyEnd.has_value() && std::chrono::steady_clock::now() - *LastReplyEnd < OwnChangeTime) {
            Chat.SendEngineNotice(*Notice, MakeContextHeader(Info));
        } else {
            TellAgent(*Notice);
        }
    }
}

void AiChatPanel::RestartEngine(agent::RebuildRestartOptions Options) {
    const std::filesystem::path ExecutableDirectory = GetExecutableDirectory();
    const std::filesystem::path RepositoryRoot = FindRepositoryRoot(ExecutableDirectory);
    const std::string ExecutablePath = platform::GetCurrentExecutablePath();
    agent::AiChatRestartPlan Plan;
    Plan.WaitProcessId = platform::GetCurrentProcessIdentifier();
    Plan.BuildDirectory = agent::FindBuildDirectory(ExecutableDirectory.string());
    Plan.Targets = agent::RebuildTargetsForExecutable(std::filesystem::path(ExecutablePath).stem().string());
    Plan.Executable = ExecutablePath;
    Plan.ScenePath = RuntimePtr->GetLoadedScenePath();
    Plan.WorkingDirectory = std::filesystem::current_path().string();
    Plan.LogPath = (StateDirectory / "rebuild.log").string();
    Plan.ResultPath = (StateDirectory / "restart_result.json").string();
    Plan.PersonMessages = Chat.GetQueuedPersonMessages();
    if (RepositoryRoot.empty() || Plan.BuildDirectory.empty() || ExecutablePath.empty()) {
        Chat.AddNote(agent::AiChatEntryKind::Error, Shell.Translate("editor.chat.rebuild_needs_repository"));
        return;
    }

    const std::filesystem::path FastRestart = GetFastRestartPath(StateDirectory);
    if (!Options.Fresh) {
        std::error_code DirectoryError;
        std::filesystem::create_directories(StateDirectory, DirectoryError);
        if (const core::Result<void> Written = RuntimePtr->WriteFastRestart(platform::PathToUtf8(FastRestart));
            Written) {
            Plan.FastRestartPath = platform::PathToUtf8(FastRestart);
        } else {
            Chat.AddNote(
                agent::AiChatEntryKind::Error,
                Shell.Translate("editor.chat.restart_from_file", {{"reason", Written.error().Message}})
            );
        }
    }
    Plan.Arguments = agent::ReplaceFlagArgument(
        agent::ReplaceFlagArgument(
            platform::GetCurrentProcessArguments(),
            "--scene",
            Plan.FastRestartPath.empty() ? Plan.ScenePath : std::string()
        ),
        "--ai-chat-dir",
        platform::PathToUtf8(StateDirectory)
    );
    for (const std::string_view Once : {"--after-crash", "--takes-over"}) {
        Plan.Arguments = agent::ReplaceFlagArgument(std::move(Plan.Arguments), Once, {});
    }
    if (AgentPort != 0) {
        Plan.Arguments =
            agent::ReplaceFlagArgument(std::move(Plan.Arguments), "--agent-port", std::to_string(AgentPort));
    }

    const std::string PlanPath = GetRestartPlanPath(StateDirectory).string();
    const platform::ProcessLaunchRequest Script =
        agent::BuildRebuildRestartLaunchRequest(RepositoryRoot.string(), PlanPath);
    core::Result<void> Started = agent::WriteAiChatRestartPlan(PlanPath, Plan);
    if (Started) {
        Started = platform::LaunchProcess(Script);
    }
    if (!Started) {
        std::error_code RemoveError;
        std::filesystem::remove(FastRestart, RemoveError);
        Chat.AddNote(
            agent::AiChatEntryKind::Error,
            Shell.Translate("editor.chat.restart_failed", {{"reason", Started.error().Message}})
        );
        return;
    }
    KeepForNextRun();
    PLANA_LOG_INFO("AI chat: quitting to restart '{}'", ExecutablePath);
    Chat.Stop();
    Commands.KeepUnsavedEditsForNextRun();
    RuntimePtr->GetPlatform().RequestQuit();
}

void AiChatPanel::LoadRestartedGame(agent::AiChatRestartInfo& Info) {
    if (Info.FastRestartPath.empty()) {
        return;  // the scene started from its file (--scene)
    }
    if (Info.LaunchedUnixMs > 0) {
        Info.StartSec = static_cast<f64>(GetUnixTimeMs() - Info.LaunchedUnixMs) / 1000.0;
    }
    const auto LoadStart = std::chrono::steady_clock::now();
    core::Result<std::vector<std::string>> Dropped = RuntimePtr->LoadFastRestart(Info.FastRestartPath);
    Info.RestoreMs = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - LoadStart).count();
    std::error_code RemoveError;
    std::filesystem::remove(platform::Utf8ToPath(Info.FastRestartPath), RemoveError);
    if (Dropped) {
        Info.Dropped = *std::move(Dropped);
        PLANA_LOG_INFO(
            "Fast Restart: build {:.0f} s, start {:.1f} s, restore {:.0f} ms, {} dropped",
            Info.BuildSec,
            Info.StartSec,
            Info.RestoreMs,
            Info.Dropped.size()
        );
        return;
    }
    Info.RestoreError = Dropped.error().Message;
    if (Info.ScenePath.empty()) {
        return;
    }
    if (const core::Result<void> Loaded = RuntimePtr->LoadScene(Info.ScenePath); !Loaded) {
        Info.RestoreError += std::format("; the scene did not load either: {}", Loaded.error().Message);
    }
}

void AiChatPanel::SendRestartResult(const AiChatContextInfo& Info) {
    if (!PendingRestartResult.has_value()) {
        return;
    }
    const agent::AiChatRestartInfo Result = *PendingRestartResult;
    PendingRestartResult.reset();
    if (!Chat.IsRunning()) {
        StartChat();
    }
    const std::string ContextHeader = MakeContextHeader(Info);
    Chat.SendEngineNotice(agent::BuildAiChatRestartMessage(Result), ContextHeader);
    Chat.QueuePersonMessages(Result.PersonMessages, ContextHeader);
}

std::vector<AiChatPanel::ChatRow> AiChatPanel::ListRows() const {
    const std::vector<agent::AiChatEntry>& Entries = Chat.GetEntries();
    const auto KeepNewest = [this](std::vector<ChatRow>& Rows) {
        if (Rows.size() > RowLimit) {
            const std::size_t Omitted = Rows.size() - RowLimit;
            Rows.erase(Rows.begin(), Rows.begin() + static_cast<std::ptrdiff_t>(Omitted));
            Rows.insert(Rows.begin(), ChatRow{.Kind = ChatRowKind::Omitted, .Index = Omitted});
        }
    };
    std::vector<ChatRow> Closed;
    u32 LastTurn = 0;
    for (std::size_t Index = 0; Index < Entries.size(); ++Index) {
        const u32 Turn = Entries[Index].StepOfTurn;
        if (Turn == 0u) {
            Closed.push_back(ChatRow{.Kind = ChatRowKind::Entry, .Index = Index});
            for (std::size_t Choice = 0; Choice < Entries[Index].Choices.size() && !Entries[Index].Answered; ++Choice) {
                Closed.push_back(ChatRow{.Kind = ChatRowKind::Choice, .Index = Index, .Choice = Choice});
            }
        } else if (Turn > LastTurn) {
            LastTurn = Turn;
            Closed.push_back(ChatRow{.Kind = ChatRowKind::Steps, .Index = Turn});
        }
    }
    KeepNewest(Closed);

    std::vector<ChatRow> Rows;
    for (const ChatRow& Row : Closed) {
        Rows.push_back(Row);
        if (Row.Kind != ChatRowKind::Steps || !OpenTurns.contains(Row.Index)) {
            continue;
        }
        std::vector<ChatRow> Steps;
        for (std::size_t Index = 0; Index < Entries.size(); ++Index) {
            if (Entries[Index].StepOfTurn == Row.Index) {
                Steps.push_back(ChatRow{.Kind = ChatRowKind::Entry, .Index = Index});
            }
        }
        KeepNewest(Steps);
        Rows.insert(Rows.end(), Steps.begin(), Steps.end());
    }
    const std::size_t Waiting = Chat.GetWaitingMessages().size();
    for (std::size_t Index = 0; Index < Waiting; ++Index) {
        Rows.push_back(ChatRow{.Kind = ChatRowKind::Waiting, .Index = Index});
    }
    return Rows;
}

void AiChatPanel::UpdateRows(EditorChatResource& State) {
    const u64 Revision = Chat.GetEntriesRevision();
    if (ShownEntriesRevision == Revision && ShownLanguage == Shell.GetLanguage()) {
        return;
    }
    ShownEntriesRevision = Revision;
    ShownLanguage = Shell.GetLanguage();

    ShownRows = ListRows();
    State.Rows.clear();
    State.Rows.reserve(ShownRows.size());
    for (const ChatRow& Row : ShownRows) {
        State.Rows.push_back(MakeRow(Row));
    }
}

EditorChatItem AiChatPanel::MakeRow(const ChatRow& Source) const {
    const std::vector<agent::AiChatEntry>& Entries = Chat.GetEntries();
    switch (Source.Kind) {
        case ChatRowKind::Omitted:
            return EditorChatItem{
                .Template = std::string(DetailRow),
                .Title = Shell.Translate("editor.chat.omitted", {{"count", Source.Index}}),
                .Style = "editor_muted",
            };
        case ChatRowKind::Waiting: {
            const agent::AiChatWaitingMessage Message = Chat.GetWaitingMessages()[Source.Index];
            return EditorChatItem{
                .Template = std::string(MessageRow),
                .Title = Shell.Translate(Message.FromPerson ? "editor.chat.you_waiting" : "editor.chat.engine_waiting"),
                .Text = Message.Text,
                .Style = "editor_chat_user",
            };
        }
        case ChatRowKind::Steps:
            return EditorChatItem{
                .Template = std::string(DetailRow),
                .Title = std::format(
                    "{} {}",
                    OpenTurns.contains(Source.Index) ? "▼" : "▶",
                    DescribeSteps(Shell, Entries, static_cast<u32>(Source.Index))
                ),
                .Style = "editor_muted",
            };
        case ChatRowKind::Choice: {
            return EditorChatItem{
                .Template = std::string(ChoiceRow),
                .Title = Entries[Source.Index].Choices[Source.Choice].Name,
            };
        }
        case ChatRowKind::Entry:
            break;
    }
    return MakeEntryRow(Entries[Source.Index], OpenDetails.contains(Source.Index));
}

EditorChatItem AiChatPanel::MakeEntryRow(const agent::AiChatEntry& Entry, bool Toggled) const {
    const bool Asks = Entry.Kind == agent::AiChatEntryKind::PermissionRequest && !Entry.Answered;
    const bool Open = Toggled != Asks;
    EditorChatItem Row;
    const auto Detail = [&](std::string Title, std::string_view Style) {
        Row.Template = std::string(Open ? DetailOpenRow : DetailRow);
        Row.Title = std::format("{} {}", Open ? "▼" : "▶", Title);
        Row.Text = Entry.Detail.empty() ? Shell.Translate("editor.chat.empty") : Entry.Detail;
        Row.Style = std::string(Style);
    };
    switch (Entry.Kind) {
        case agent::AiChatEntryKind::User:
        case agent::AiChatEntryKind::Assistant: {
            const bool FromUser = Entry.Kind == agent::AiChatEntryKind::User;
            Row.Template = std::string(MessageRow);
            Row.Title = FromUser ? Shell.Translate("editor.chat.you") : "AI";
            Row.Text = Entry.Text;
            Row.Style = FromUser ? "editor_chat_user" : "editor_chat_ai";
            break;
        }
        case agent::AiChatEntryKind::ToolCall:
        case agent::AiChatEntryKind::ToolResult:
            Detail(
                Shell.Translate(
                    Entry.Kind == agent::AiChatEntryKind::ToolCall ? "editor.chat.tool_call"
                                                                   : "editor.chat.tool_result",
                    {{"name", Entry.Text}}
                ),
                Entry.IsError ? "editor_error" : "editor_body"
            );
            break;
        case agent::AiChatEntryKind::Status:
        case agent::AiChatEntryKind::Error: {
            const std::string_view Style =
                Entry.Kind == agent::AiChatEntryKind::Error ? "editor_error" : "editor_muted";
            if (Entry.Detail.empty()) {
                Row.Text = Entry.Text;
                Row.Style = std::string(Style);
            } else {
                Detail(Entry.Text, Style);
            }
            break;
        }
        case agent::AiChatEntryKind::PermissionRequest: {
            const std::string Question = Shell.Translate("editor.chat.allow_question", {{"action", Entry.Text}});
            Detail(
                Entry.Answered ? std::format("{} {}", Question, Entry.AnswerName) : Question,
                Entry.Answered ? "editor_muted" : "editor_question"
            );
            break;
        }
        case agent::AiChatEntryKind::Question: {
            Row.Text = Entry.Answered ? std::format("{} {}", Entry.Text, Entry.AnswerName) : Entry.Text;
            Row.Style = Entry.Answered ? "editor_muted" : "editor_question";
            break;
        }
    }
    return Row;
}

void AiChatPanel::UpdateToolbar(EditorChatResource& State) {
    LoadAgents();
    State.ShowAgent = !Agents.empty();
    State.Agent = Agents.empty() ? std::string() : Agents[SelectedAgent].DisplayName;

    const std::vector<agent::AiChatMode>& Modes = Chat.GetModes();
    State.ShowMode = Chat.IsRunning() && !Modes.empty();
    const auto Current = std::ranges::find(Modes, Chat.GetCurrentModeId(), &agent::AiChatMode::Id);
    State.Mode = (Current != Modes.end() && !Current->Name.empty()) ? Current->Name : Chat.GetCurrentModeId();

    State.StatusIconStyle = Chat.IsRunning() && !Chat.IsSigningIn() ? "editor_icon_play" : "editor_icon_muted";
    State.ButtonDisabled = false;
    State.Button = "editor.chat.stop";
    State.ButtonTip = "editor.chat.stop_tip";
    State.StatusText.clear();
    if (IsDownloading()) {
        State.Status = "editor.chat.downloading";
        State.StatusStyle = "editor_muted";
        State.ButtonTip = "editor.chat.stop_download_tip";
    } else if (Chat.IsSigningIn()) {
        State.Status = "editor.chat.signing_in";
        State.StatusStyle = "editor_question";
        State.ButtonTip = "editor.chat.stop_sign_in_tip";
    } else if (Chat.IsOpening()) {
        State.Status = "editor.chat.connecting";
        State.StatusStyle = "editor_muted";
        State.ButtonTip = "editor.chat.stop_connecting_tip";
    } else if (Chat.IsWaitingForPermission()) {
        ScrollsToEnd = ScrollsToEnd || State.Status != "editor.chat.waiting";
        State.Status = "editor.chat.waiting";
        State.StatusStyle = "editor_question";
    } else if (IsRebuildPending() && !Chat.IsAnswering()) {
        State.Status = Chat.HasHeldTurn() ? "editor.chat.build_message_waits" : "editor.chat.build_runs";
        State.StatusStyle = "editor_muted";
        State.ButtonTip = "editor.chat.stop_build_tip";
    } else if (Chat.IsBusy()) {
        State.StatusText = core::ShortenUtf8(Chat.GetCurrentStep(), MaxStepCharacters);
        State.Status = State.StatusText.empty() ? "editor.chat.working" : "editor.chat.working_on";
        State.StatusStyle = "editor_muted";
    } else if (Chat.IsRunning()) {
        State.ButtonDisabled = true;
        State.Status = HasNewReply ? "editor.chat.new_reply" : "editor.chat.connected";
        State.StatusStyle = HasNewReply ? "editor_question" : "editor_body";
    } else {
        State.Status = "editor.chat.not_connected";
        State.StatusStyle = "editor_question";
        State.Button = "editor.chat.connect";
        State.ButtonTip = "editor.chat.connect_tip";
    }

    const std::optional<agent::AiChatContextUse> Context = Chat.TryGetContextUse();
    State.ShowContext = Context.has_value();
    if (Context.has_value()) {
        State.ContextPercent = std::min<u64>(100u, (Context->UsedTokens * 100u) / Context->WindowTokens);
    }

    State.UndoDisabled = !Undo.CanUndo() || Chat.IsBusy();
    State.UndoTip = Undo.Describe();

    const core::LogHistory& History = RuntimePtr->GetLogHistory();
    State.LogErrors = History.CountOfLevelAfter(LogSequenceSeen, core::LogLevel::Error) +
        History.CountOfLevelAfter(LogSequenceSeen, core::LogLevel::Fatal);
    State.LogWarnings = History.CountOfLevelAfter(LogSequenceSeen, core::LogLevel::Warn);
    State.ShowLog = State.LogErrors + State.LogWarnings > 0u;
    State.LogStyle = State.LogErrors > 0u ? "editor_error" : "editor_question";
}

void AiChatPanel::ConnectIfWanted() {
    if (!AutoConnect || AutoConnectDone) {
        return;
    }
    AutoConnectDone = true;
    if (Chat.IsRunning()) {
        return;
    }
    // What the launcher installed is no checkout: there the agent starts only when the user asks for the chat, and a
    // new user is asked which one to use.
    if (!FindRepositoryRoot(GetExecutableDirectory()).empty()) {
        StartChat();
        return;
    }
    LoadAgents();
    if (!Agents.empty() && !Agents[SelectedAgent].RegistryId.empty() && !FindProgram(Agents[SelectedAgent])) {
        AskWhichAgent();
    }
}

void AiChatPanel::UpdateAttention(bool Shown) {
    const bool Answering = Chat.IsAnswering();
    const bool Asks = Chat.IsWaitingForPermission();
    const bool ReplyEnded = std::exchange(WasAnswering, Answering) && !Answering;
    const bool BeginsToAsk = !std::exchange(WasAsking, Asks) && Asks;
    if (ReplyEnded) {
        LastReplyEnd = std::chrono::steady_clock::now();
    }
    HasNewReply = !Shown && (HasNewReply || ReplyEnded);
    if (platform::Platform& Window = RuntimePtr->GetPlatform();
        (ReplyEnded || BeginsToAsk) && !Window.HasWindowFocus()) {
        Window.FlashWindow();
    }
}

void AiChatPanel::Update(bool Shown, const AiChatContextInfo& Info) {
    Chat.Poll();
    UpdateAttention(Shown);
    if (!KeptDraft.empty()) {
        Shell.AddFieldLine(InputField, std::exchange(KeptDraft, {}));
    }
    for (const std::string& Unsent : Chat.TakeUnsentPersonMessages()) {
        Shell.AddFieldLine(InputField, Unsent);
    }
    SaveSessionIdIfChanged();
    SendRestartResult(Info);
    SendEngineNotice(Info);
    SendReloadNotice(Info);
    UpdateReplies();
    UpdateRebuildRestart();
    ConnectIfWanted();
    UpdateDownload();
    UpdateSessionClaim();
    auto& State = Shell.GetResource<EditorChatResource>();
    UpdateToolbar(State);
    if (Shown) {
        UpdateRows(State);
    }
    if (Shown && FocusInput) {
        Shell.EditText(InputField, std::nullopt);
        FocusInput = false;
    }
}

void AiChatPanel::RunAction(const ui::UiRequestedAction& Action, const AiChatContextInfo& Info) {
    if (Action.Action == "editor.chat_button"_id) {
        const bool StopsReply = Chat.IsAnswering() || (Chat.IsBusy() && !IsRebuildPending());
        if (IsDownloading()) {
            StopDownload();
        } else if (Chat.IsSigningIn()) {
            Chat.Stop();
        } else if (Chat.IsOpening()) {
            Chat.Interrupt();
            Chat.Stop();
            Chat.AddNote(agent::AiChatEntryKind::Status, Shell.Translate("editor.chat.connecting_stopped"));
        } else if (IsRebuildPending() || StopsReply) {
            CancelRebuild();
            if (StopsReply) {
                Chat.Interrupt();
                Commands.StopRunningCommand();
            }
        } else {
            ConnectOrDownload();
        }
    } else if (Action.Action == "editor.chat_log"_id) {
        Shell.SelectPage("page_output_log");
    } else if (Action.Action == "editor.chat_input"_id) {
        if (Action.Input == ui::TextInputAbove || Action.Input == ui::TextInputBelow) {
            RecallMessage(Action.Input == ui::TextInputAbove, Action.Text);
        } else if (Action.Input == ui::TextInputSubmitted) {
            RecalledMessage.reset();
            if (!SendInput(Info, Action.Text)) {
                Shell.EditText(InputField, Action.Text);
            }
        }
    } else if (Action.Item.has_value() && *Action.Item < ShownRows.size()) {
        const ChatRow Row = ShownRows[*Action.Item];
        if (Action.Action == "editor.chat_toggle"_id && Row.Kind == ChatRowKind::Omitted) {
            RowLimit += MaxShownRows;
            ShownEntriesRevision.reset();
            RowToggled = true;
        } else if (Action.Action == "editor.chat_toggle"_id) {
            std::set<std::size_t>& Opened = Row.Kind == ChatRowKind::Steps ? OpenTurns : OpenDetails;
            if (Opened.erase(Row.Index) == 0u) {
                Opened.insert(Row.Index);
            }
            ShownEntriesRevision.reset();
            RowToggled = true;
        } else if (Action.Action == "editor.chat_choice"_id && Row.Kind == ChatRowKind::Choice) {
            const agent::AiChatChoice Chosen = Chat.GetEntries()[Row.Index].Choices[Row.Choice];
            AnswerEntry(Row.Index, Chosen);
        }
    }
}

}  // namespace plana::editor

#include "AiChatPanel.h"

#include <SDL3/SDL.h>
#include <imgui.h>

#include <algorithm>
#include <chrono>
#include <cinttypes>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <sstream>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "plana/agent/AgentDispatcher.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/LogHistory.h"
#include "plana/platform/ChildProcess.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/Process.h"
#include "plana/runtime/Runtime.h"

namespace plana::devtools {

namespace {

// How the AI should work inside DevTools; sent before the first message of a new conversation. Written for any
// agent: tool names are given without an agent's own MCP prefix.
constexpr std::string_view ChatInstructions =
    "You are the AI chat inside Plana Engine DevTools. The person plays the game in it and talks to you from it. "
    "DevTools opens each scene paused until the person presses Play (F8); sim_step still advances it. The MCP "
    "server named plana controls exactly this running engine instance (world_query, entity_patch, "
    "sim_step, render_capture, tuning_patch, scene_save and the rest); use it to look at and change the game, and "
    "capture a frame to check visual changes, and log_read to see warnings and errors after a change. Each message "
    "starts with [Plana DevTools] lines describing the current game, scene, selection, simulation tick and speed, new "
    "log problems, and an undo the person did (the Undo button takes back your last reply: its world edits and the "
    "files it changed). When the person says something just looked wrong, call replay_save right away (the engine "
    "keeps the input since the scene started), then replay_play it with watch_last_sec (e.g. 10) to see it again "
    "and inspect the paused end; replay_inspect tells whether it reproduced. Reply in the person's language and keep "
    "replies short: the "
    "chat panel is small. Follow AGENTS.md. Save the scene only when the person asks. Do not call engine_quit unless "
    "the person asks. This executable is running, so do not build it yourself (the link would fail): after changing "
    "C++ call the plana tool engine_rebuild_restart and end your reply; the engine rebuilds, goes on where the game "
    "was and sends you the build result. Actions that need approval show buttons to the person.";

constexpr ImVec4 UserColor{0.55f, 0.75f, 1.00f, 1.00f};
constexpr ImVec4 AssistantColor{0.55f, 0.90f, 0.60f, 1.00f};
constexpr ImVec4 ErrorColor{1.00f, 0.45f, 0.35f, 1.00f};
constexpr ImVec4 QuestionColor{1.00f, 0.80f, 0.30f, 1.00f};

[[nodiscard]] std::filesystem::path GetExecutableDirectory() {
    const char* BasePath = SDL_GetBasePath();
    return (BasePath != nullptr) ? std::filesystem::path(BasePath) : std::filesystem::current_path();
}

// The engine repository holding this build: the nearest parent with AGENTS.md and CMakePresets.json.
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

// The game as it was when the engine quit to rebuild (Runtime::WriteFastRestart), next to the restart plan.
[[nodiscard]] std::filesystem::path GetFastRestartPath(const std::filesystem::path& StateDirectory) {
    return StateDirectory / "fast_restart.json";
}

[[nodiscard]] i64 GetUnixMilliseconds() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

// Saved file copies and the list of replies whose file changes can be undone (kept across restarts).
[[nodiscard]] std::filesystem::path GetUndoDirectory(const std::filesystem::path& StateDirectory) {
    return StateDirectory / "undo";
}

// A note for the AI kept across a rebuild and restart (an undo that rebuilt the engine).
[[nodiscard]] std::filesystem::path GetPendingNoticePath(const std::filesystem::path& StateDirectory) {
    return GetUndoDirectory(StateDirectory) / "pending_notice.txt";
}

// The chosen agent and its conversation: the next DevTools run keeps the agent, a rebuild and restart also the
// conversation.
struct SavedChat {
    std::string AgentId;
    std::string SessionId;
};

[[nodiscard]] SavedChat ReadSavedChat(const std::filesystem::path& StateDirectory) {
    std::ifstream Stream(StateDirectory / "session.json");
    if (!Stream.is_open()) {
        return {};
    }
    std::stringstream Text;
    Text << Stream.rdbuf();
    const core::Json Root = core::Json::Parse(Text.str()).value_or(core::Json());
    if (!Root.IsObject()) {
        return {};
    }
    return SavedChat{.AgentId = Root.StringOr("agent"), .SessionId = Root.StringOr("session_id")};
}

void WriteSavedChat(const std::filesystem::path& StateDirectory, const SavedChat& Chat) {
    std::error_code Error;
    std::filesystem::create_directories(StateDirectory, Error);
    std::ofstream Stream(StateDirectory / "session.json", std::ios::binary | std::ios::trunc);
    Stream << core::ToCanonicalJsonText(core::Json{{"agent", Chat.AgentId}, {"session_id", Chat.SessionId}});
}

// Button label for a permission option the agent left unnamed.
[[nodiscard]] const char* DefaultOptionName(agent::AiChatPermissionKind Kind) {
    switch (Kind) {
        case agent::AiChatPermissionKind::AllowOnce:
            return "Allow";
        case agent::AiChatPermissionKind::AllowAlways:
            return "Always allow";
        case agent::AiChatPermissionKind::RejectOnce:
            return "Deny";
        case agent::AiChatPermissionKind::RejectAlways:
            return "Always deny";
    }
    return "Answer";
}

[[nodiscard]] std::string_view TrimSpaces(std::string_view Text) {
    const std::size_t First = Text.find_first_not_of(" \t\r\n");
    if (First == std::string_view::npos) {
        return {};
    }
    const std::size_t Last = Text.find_last_not_of(" \t\r\n");
    return Text.substr(First, Last - First + 1u);
}

}  // namespace

std::string BuildAiChatContextHeader(const AiChatContextInfo& Info) {
    const std::string Selection = Info.SelectedUuid.empty()
        ? std::string("none")
        : std::format(
              "{} (uuid {})",
              Info.SelectedName.empty() ? std::string("unnamed") : Info.SelectedName,
              Info.SelectedUuid
          );
    const std::string Simulation = Info.SimulationPaused ? std::string("paused")
        : (std::abs(Info.PlaySpeed - 1.0) < 1.0e-6)      ? std::string("running")
                                                         : std::format("running at {:g}x speed", Info.PlaySpeed);
    return std::format(
        "[Plana DevTools] game={}; scene={}; selected={}; tick={}; simulation={}",
        Info.GameProject.empty() ? std::string("none (engine viewer)") : Info.GameProject,
        Info.ScenePath.empty() ? std::string("none") : Info.ScenePath,
        Selection,
        Info.SimTick,
        Simulation
    );
}

std::filesystem::path GetDefaultAiChatStateDirectory() {
    return GetExecutableDirectory() / "ai_chat";
}

AiChatPanel::AiChatPanel(runtime::Runtime& TargetRuntime, std::filesystem::path ChatStateDirectory, bool ConnectAtStart)
    : RuntimePtr(&TargetRuntime)
    , StateDirectory(std::move(ChatStateDirectory))
    , AutoConnect(ConnectAtStart) {
    RebuildRestart->SetAvailable(true);
    PendingRestartResult = agent::TakeAiChatRestartResult(GetRestartPlanPath(StateDirectory).string());
    if (PendingRestartResult.has_value()) {
        LoadRestartedGame(*PendingRestartResult);
    }
    LogSequenceSeen = RuntimePtr->GetLogHistory().GetLastSequence();

    // Only a rebuild and restart continues the conversation; any other start opens an empty chat (with the same
    // agent), so the undoable file changes of the earlier conversation are forgotten too.
    ContinueSavedChat = PendingRestartResult.has_value();
    if (!ContinueSavedChat) {
        std::error_code Error;
        std::filesystem::remove_all(GetUndoDirectory(StateDirectory), Error);
        return;
    }
    // File changes of earlier replies stay undoable after a restart (world edits do not: the scene restarted).
    for (agent::AiChatCodeCheckpoint& Checkpoint :
         agent::ReadAiChatCodeCheckpoints(platform::PathToUtf8(GetUndoDirectory(StateDirectory)))) {
        UndoTurns.push_back(UndoTurn{.HasWorldEdits = false, .Code = std::move(Checkpoint)});
    }
    NextCheckpointNumber = 1u + static_cast<u64>(UndoTurns.size());
    for (const UndoTurn& Turn : UndoTurns) {
        if (!Turn.Code.has_value()) {
            continue;
        }
        // Storage directories are named turn_<n>; continue after the highest.
        const std::string Name = platform::PathToUtf8(platform::Utf8ToPath(Turn.Code->StorageDirectory).filename());
        if (Name.starts_with("turn_")) {
            NextCheckpointNumber =
                std::max<u64>(NextCheckpointNumber, std::strtoull(Name.c_str() + 5, nullptr, 10) + 1u);
        }
    }
    std::ifstream NoticeStream(GetPendingNoticePath(StateDirectory));
    if (NoticeStream.is_open()) {
        std::stringstream Text;
        Text << NoticeStream.rdbuf();
        PendingNotice = Text.str();
        NoticeStream.close();
        std::error_code Error;
        std::filesystem::remove(GetPendingNoticePath(StateDirectory), Error);
    }
}

AiChatPanel::~AiChatPanel() {
    Shutdown();
}

bool AiChatPanel::IsConnected() const noexcept {
    return Chat.IsRunning() && !Chat.GetSessionId().empty();
}

void AiChatPanel::Shutdown() {
    RebuildRestart->SetAvailable(false);
    Chat.Stop();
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
    core::Result<std::vector<agent::AiChatAgentConfig>> Loaded =
        agent::LoadAiChatAgents((StateDirectory / "agents.json").string());
    if (Loaded) {
        Agents = *std::move(Loaded);
    } else {
        Chat.AddNote(agent::AiChatEntryKind::Error, Loaded.error().Message);
        Agents = agent::GetBuiltinAiChatAgents();
    }
    const SavedChat Saved = ReadSavedChat(StateDirectory);
    const auto Found = std::ranges::find(Agents, Saved.AgentId, &agent::AiChatAgentConfig::Id);
    SelectedAgent = (Found != Agents.end()) ? static_cast<std::size_t>(Found - Agents.begin()) : 0u;
    // A conversation of an agent that is no longer listed is not continued either.
    SavedSessionId = (ContinueSavedChat && Found != Agents.end()) ? Saved.SessionId : std::string();
}

bool AiChatPanel::StartChat() {
    LoadAgents();
    if (Agents.empty()) {
        return false;
    }
    // A private agent server for the chat, so the AI reaches this engine whether or not --agent-port was given.
    if (IpcServer == nullptr) {
        IpcServer = std::make_unique<agent::AgentIpcServer>(*RuntimePtr);
        if (const core::Result<void> Started = IpcServer->Start(agent::AgentIpcServerConfig{.Port = 0}); !Started) {
            IpcServer.reset();
            Chat.AddNote(
                agent::AiChatEntryKind::Error,
                "Could not start the agent server the AI connects to: " + Started.error().Message
            );
            return false;
        }
        IpcServer->GetDispatcher().SetUndoJournal(&UndoJournal);
        IpcServer->GetDispatcher().SetRebuildRestartSwitch(RebuildRestart);
    }

    agent::AiChatConfig Config;
    Config.Agent = Agents[SelectedAgent];
    const std::filesystem::path RepositoryRoot = FindRepositoryRoot(GetExecutableDirectory());
    Config.WorkingDirectory =
        RepositoryRoot.empty() ? std::filesystem::current_path().string() : RepositoryRoot.string();
    // The AI reaches this engine through the repository's MCP relay, the same one agent sessions opened apart use.
    const std::filesystem::path RelayScript =
        std::filesystem::path(Config.WorkingDirectory) / "scripts" / "plana_mcp.py";
    std::string Python = platform::FindExecutableOnPath("python");
    if (Python.empty()) {
        Python = platform::FindExecutableOnPath("python3");
    }
    std::error_code FileError;
    if (Python.empty() || !std::filesystem::is_regular_file(RelayScript, FileError)) {
        Chat.AddNote(
            agent::AiChatEntryKind::Error,
            std::format(
                "The AI cannot reach this game: it needs Python on PATH and '{}' (an engine repository build)",
                platform::PathToUtf8(RelayScript)
            )
        );
    }
    Config.McpServers = {agent::MakeEngineMcpServer(
        Python.empty() ? "python" : Python,
        platform::PathToUtf8(RelayScript),
        IpcServer->GetBoundPort()
    )};
    Config.ResumeSessionId = SavedSessionId;
    Config.Instructions = std::string(ChatInstructions);
    if (const core::Result<void> Started = Chat.Start(Config); !Started) {
        PLANA_LOG_ERROR(DevTools, "AI chat: {}", Started.error().Message);
        return false;
    }
    PLANA_LOG_INFO(
        DevTools,
        "AI chat started with {} (agent port {}, repository '{}')",
        Config.Agent.DisplayName,
        IpcServer->GetBoundPort(),
        Config.WorkingDirectory
    );
    return true;
}

void AiChatPanel::SendInput(const AiChatContextInfo& Info) {
    const std::string Text(TrimSpaces(InputBuffer.data()));
    if (Text.empty()) {
        return;
    }
    if (!Chat.IsRunning() && !StartChat()) {
        return;
    }
    if (Chat.Send(Text, MakeContextHeader(Info))) {
        InputBuffer.fill('\0');
    }
    UpdateTurnRecording();
}

std::string AiChatPanel::MakeContextHeader(const AiChatContextInfo& Info) {
    std::string Header = BuildAiChatContextHeader(Info);
    const core::LogHistory& History = RuntimePtr->GetLogHistory();
    const u64 Errors = History.CountAfter(LogSequenceSeen, core::LogLevel::Error) +
        History.CountAfter(LogSequenceSeen, core::LogLevel::Fatal);
    const u64 Warnings = History.CountAfter(LogSequenceSeen, core::LogLevel::Warn);
    if (Errors + Warnings > 0u) {
        Header += std::format(
            "\n[Plana DevTools] log: {} new errors, {} new warnings (log_read after_sequence={})",
            Errors,
            Warnings,
            LogSequenceSeen
        );
    }
    LogSequenceSeen = History.GetLastSequence();
    if (!PendingNotice.empty()) {
        Header += "\n" + PendingNotice;
        PendingNotice.clear();
    }
    return Header;
}

void AiChatPanel::UpdateTurnRecording() {
    const bool Busy = Chat.IsBusy();
    if (Busy && !TurnOpen) {
        BeginUndoTurn();
    } else if (!Busy && TurnOpen) {
        EndUndoTurn();
    }
}

void AiChatPanel::BeginUndoTurn() {
    TurnOpen = true;
    UndoJournal.BeginTurn(*RuntimePtr);
    OpenCodeCheckpoint.reset();
    const std::filesystem::path RepositoryRoot = FindRepositoryRoot(GetExecutableDirectory());
    if (RepositoryRoot.empty()) {
        return;
    }
    const std::filesystem::path Storage =
        GetUndoDirectory(StateDirectory) / std::format("turn_{}", NextCheckpointNumber++);
    core::Result<agent::AiChatCodeCheckpoint> Checkpoint =
        agent::BeginAiChatCodeCheckpoint(platform::PathToUtf8(RepositoryRoot), platform::PathToUtf8(Storage));
    if (Checkpoint) {
        OpenCodeCheckpoint = *std::move(Checkpoint);
    } else {
        PLANA_LOG_WARN(
            DevTools,
            "AI chat: file changes of this reply cannot be undone ({})",
            Checkpoint.error().Message
        );
    }
}

void AiChatPanel::EndUndoTurn() {
    TurnOpen = false;
    UndoTurn Turn;
    Turn.HasWorldEdits = UndoJournal.EndTurn();
    if (OpenCodeCheckpoint.has_value()) {
        const core::Result<void> Finished = agent::FinishAiChatCodeCheckpoint(*OpenCodeCheckpoint);
        if (Finished && (!OpenCodeCheckpoint->Changed.empty() || OpenCodeCheckpoint->HeadMoved)) {
            Turn.Code = std::move(OpenCodeCheckpoint);
        } else {
            if (!Finished) {
                PLANA_LOG_WARN(
                    DevTools,
                    "AI chat: file changes of this reply cannot be undone ({})",
                    Finished.error().Message
                );
            }
            std::error_code FileError;
            std::filesystem::remove_all(platform::Utf8ToPath(OpenCodeCheckpoint->StorageDirectory), FileError);
        }
        OpenCodeCheckpoint.reset();
    }
    if (!Turn.HasWorldEdits && !Turn.Code.has_value()) {
        return;
    }
    UndoTurns.push_back(std::move(Turn));
    if (UndoTurns.size() > agent::AgentUndoJournal::MaxTurns) {
        if (const std::optional<agent::AiChatCodeCheckpoint>& Oldest = UndoTurns.front().Code; Oldest.has_value()) {
            std::error_code FileError;
            std::filesystem::remove_all(platform::Utf8ToPath(Oldest->StorageDirectory), FileError);
        }
        UndoTurns.erase(UndoTurns.begin());
    }
    SaveCodeCheckpoints();
}

void AiChatPanel::SaveCodeCheckpoints() {
    std::vector<agent::AiChatCodeCheckpoint> Checkpoints;
    for (const UndoTurn& Turn : UndoTurns) {
        if (Turn.Code.has_value()) {
            Checkpoints.push_back(*Turn.Code);
        }
    }
    if (const core::Result<void> Written =
            agent::WriteAiChatCodeCheckpoints(platform::PathToUtf8(GetUndoDirectory(StateDirectory)), Checkpoints);
        !Written) {
        PLANA_LOG_WARN(DevTools, "AI chat: {}", Written.error().Message);
    }
}

std::string AiChatPanel::DescribeLastUndoTurn() const {
    if (UndoTurns.empty()) {
        return {};
    }
    const UndoTurn& Turn = UndoTurns.back();
    std::vector<std::string> Parts;
    if (Turn.HasWorldEdits) {
        const agent::AgentUndoTurnSummary Summary = UndoJournal.GetLastTurnSummary();
        if (Summary.EntityCount > 0u) {
            Parts.push_back(std::format("{} entities", Summary.EntityCount));
        }
        if (Summary.TuningDomainCount > 0u) {
            Parts.push_back(std::format("{} tuning domains", Summary.TuningDomainCount));
        }
        if (Summary.ChangedMaterials) {
            Parts.emplace_back("material looks");
        }
    }
    if (Turn.Code.has_value()) {
        Parts.push_back(
            Turn.Code->HeadMoved ? std::string("files (but it made a git commit: kept)")
                                 : std::format("{} files", Turn.Code->Changed.size())
        );
    }
    std::string Text = "Undo the AI's last reply:";
    for (std::size_t Index = 0; Index < Parts.size(); ++Index) {
        Text += (Index == 0u ? " " : ", ") + Parts[Index];
    }
    return Text;
}

void AiChatPanel::UndoLastReply() {
    if (UndoTurns.empty() || Chat.IsBusy()) {
        return;
    }
    UndoTurn Turn = std::move(UndoTurns.back());
    UndoTurns.pop_back();

    std::vector<std::string> Done;
    std::vector<std::string> Problems;
    if (Turn.HasWorldEdits) {
        const agent::AgentUndoResult World = UndoJournal.UndoLastTurn(*RuntimePtr);
        if (World.EntitiesRestored > 0u) {
            Done.push_back(std::format("{} entities put back", World.EntitiesRestored));
        }
        if (World.EntitiesRemoved > 0u) {
            Done.push_back(std::format("{} spawned entities removed", World.EntitiesRemoved));
        }
        for (const std::string& Domain : World.TuningDomainsRestored) {
            Done.push_back(std::format("tuning '{}' restored", Domain));
        }
        if (World.MaterialsRestored) {
            Done.emplace_back("material looks restored");
        }
        Problems.insert(Problems.end(), World.Problems.begin(), World.Problems.end());
    }
    bool NeedsRebuild = false;
    if (Turn.Code.has_value()) {
        const agent::AiChatCodeUndoResult Files = agent::UndoAiChatCodeCheckpoint(*Turn.Code);
        for (const std::string& Path : Files.Restored) {
            Done.push_back(std::format("file {} restored", Path));
        }
        for (const std::string& Path : Files.Skipped) {
            Problems.push_back(std::format("{} changed again after that reply, so it was left as it is", Path));
        }
        Problems.insert(Problems.end(), Files.Problems.begin(), Files.Problems.end());
        NeedsRebuild = Files.NeedsRebuild;
        std::error_code FileError;
        std::filesystem::remove_all(platform::Utf8ToPath(Turn.Code->StorageDirectory), FileError);
        SaveCodeCheckpoints();
    }

    std::string Summary = Done.empty() ? std::string("nothing left to change") : Done.front();
    for (std::size_t Index = 1; Index < Done.size(); ++Index) {
        Summary += "; " + Done[Index];
    }
    Chat.AddNote(agent::AiChatEntryKind::Status, std::format("Undid the AI's last reply: {}", Summary));
    for (const std::string& Problem : Problems) {
        Chat.AddNote(agent::AiChatEntryKind::Error, Problem);
    }
    std::string Notice = std::format("[Plana DevTools] undo: the person undid your previous reply ({})", Summary);
    for (const std::string& Problem : Problems) {
        Notice += std::format("\n[Plana DevTools] undo problem: {}", Problem);
    }
    PendingNotice = PendingNotice.empty() ? Notice : PendingNotice + "\n" + Notice;

    if (NeedsRebuild) {
        // The running executable still has the AI's C++; rebuild so the game matches the restored files.
        std::error_code FileError;
        std::filesystem::create_directories(GetUndoDirectory(StateDirectory), FileError);
        std::ofstream NoticeStream(GetPendingNoticePath(StateDirectory), std::ios::binary | std::ios::trunc);
        NoticeStream << PendingNotice;
        NoticeStream.close();
        Chat.AddNote(agent::AiChatEntryKind::Status, "C++ files were restored: rebuilding and restarting");
        (void)StartRebuildRestart({});  // a failure is in the chat; the engine keeps running
    }
}

void AiChatPanel::ForgetUndoTurns() {
    UndoJournal.Clear();
    UndoTurns.clear();
    TurnOpen = false;
    OpenCodeCheckpoint.reset();
    std::error_code FileError;
    std::filesystem::remove_all(GetUndoDirectory(StateDirectory), FileError);
}

void AiChatPanel::StartNewChat() {
    LoadAgents();
    Chat.Stop();
    Chat.ClearEntries();
    ForgetUndoTurns();
    SavedSessionId.clear();
    if (!Agents.empty()) {
        WriteSavedChat(StateDirectory, {.AgentId = Agents[SelectedAgent].Id, .SessionId = {}});
    }
    DrawnEntryCount = 0;
    DrawnLastEntrySize = 0;
    AutoConnectDone = false;  // the window stays connected: the new chat starts right away
}

void AiChatPanel::StartNewChatAndFocus() {
    StartNewChat();
    FocusInput = true;
}

void AiChatPanel::SelectAgent(std::size_t Index) {
    if (Index >= Agents.size() || Index == SelectedAgent) {
        return;
    }
    SelectedAgent = Index;
    StartNewChat();
}

void AiChatPanel::SaveSessionIdIfChanged() {
    const std::string& Current = Chat.GetSessionId();
    if (!Current.empty() && Current != SavedSessionId && !Agents.empty()) {
        SavedSessionId = Current;
        WriteSavedChat(StateDirectory, {.AgentId = Agents[SelectedAgent].Id, .SessionId = SavedSessionId});
    }
}

void AiChatPanel::UpdateRebuildRestart() {
    if (const std::optional<agent::RebuildRestartOptions> Requested = RebuildRestart->TakeRequest()) {
        RestartRequested = Requested;
        // Messages the person sends meanwhile must not start a turn before the restart: they wait and go over.
        Chat.SetHoldQueuedTurns(true);
        Chat.AddNote(agent::AiChatEntryKind::Status, "Rebuild and restart: starts when the AI's reply ends");
    }
    if (RestartRequested.has_value() && !Chat.IsAnswering()) {
        const agent::RebuildRestartOptions Options = *std::exchange(RestartRequested, std::nullopt);
        if (!StartRebuildRestart(Options)) {
            Chat.SetHoldQueuedTurns(false);
        }
    }
}

bool AiChatPanel::StartRebuildRestart(agent::RebuildRestartOptions Options) {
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
        Chat.AddNote(
            agent::AiChatEntryKind::Error,
            "Rebuild and restart needs an executable inside the engine repository's build tree; restart by hand"
        );
        return false;
    }

    // The game as it is now goes over to the restarted engine, which loads it instead of the scene file.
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
                std::format(
                    "The game cannot go on where it is, the scene starts from its file: {}",
                    Written.error().Message
                )
            );
        }
    }
    Plan.Arguments = agent::ReplaceSceneArgument(
        platform::GetCurrentProcessArguments(),
        Plan.FastRestartPath.empty() ? Plan.ScenePath : std::string()
    );

    const std::string PlanPath = GetRestartPlanPath(StateDirectory).string();
    const platform::ProcessLaunchRequest Script =
        agent::BuildRebuildRestartLaunchRequest(RepositoryRoot.string(), PlanPath);
    core::Result<void> Started = agent::WriteAiChatRestartPlan(PlanPath, Plan);
    if (Started) {
        Started = platform::LaunchDetachedProcess(Script);
    }
    if (!Started) {
        std::error_code RemoveError;
        std::filesystem::remove(FastRestart, RemoveError);
        Chat.AddNote(
            agent::AiChatEntryKind::Error,
            std::format("Rebuild and restart failed to start: {}", Started.error().Message)
        );
        return false;
    }
    PLANA_LOG_INFO(DevTools, "AI chat: quitting to rebuild '{}' and restart", ExecutablePath);
    Chat.Stop();
    RuntimePtr->GetPlatform().RequestQuit();
    return true;
}

void AiChatPanel::LoadRestartedGame(agent::AiChatRestartInfo& Info) {
    if (Info.FastRestartPath.empty()) {
        return;  // the scene started from its file (--scene)
    }
    if (Info.LaunchedUnixMs > 0) {
        Info.StartSec = static_cast<f64>(GetUnixMilliseconds() - Info.LaunchedUnixMs) / 1000.0;
    }
    const auto LoadStart = std::chrono::steady_clock::now();
    core::Result<std::vector<std::string>> Dropped = RuntimePtr->LoadFastRestart(Info.FastRestartPath);
    Info.RestoreMs = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - LoadStart).count();
    std::error_code RemoveError;
    std::filesystem::remove(platform::Utf8ToPath(Info.FastRestartPath), RemoveError);
    if (Dropped) {
        Info.Dropped = *std::move(Dropped);
        ContinuesGame = true;
        PLANA_LOG_INFO(
            DevTools,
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
    FocusInput = true;
    if (!Chat.IsRunning() && !StartChat()) {
        return;
    }
    const std::string ContextHeader = MakeContextHeader(Info);
    (void)Chat.SendEngineNotice(agent::BuildAiChatRestartMessage(Result), ContextHeader);
    for (const std::string& Message : Result.PersonMessages) {
        (void)Chat.Send(Message, ContextHeader);
    }
    UpdateTurnRecording();
}

void AiChatPanel::DrawPermissionRequest(std::size_t Index, const agent::AiChatEntry& Entry) {
    ImGui::Spacing();
    ImGui::TextColored(QuestionColor, "Allow: %s?", Entry.Text.c_str());
    if (!Entry.Detail.empty()) {
        ImGui::TextWrapped("%s", Entry.Detail.c_str());
    }
    if (Entry.Answered) {
        ImGui::TextDisabled("%s", Entry.AnswerName.c_str());
        return;
    }
    bool First = true;
    for (const agent::AiChatPermissionChoice& Option : Entry.Choices) {
        if (!First) {
            ImGui::SameLine();
        }
        First = false;
        const std::string Label =
            std::format("{}##{}", Option.Name.empty() ? DefaultOptionName(Option.Kind) : Option.Name, Option.Id);
        if (ImGui::SmallButton(Label.c_str())) {
            Chat.AnswerPermission(Index, Option.Id);
        }
    }
}

void AiChatPanel::DrawEntries() {
    const std::vector<agent::AiChatEntry>& Entries = Chat.GetEntries();
    for (std::size_t Index = 0; Index < Entries.size(); ++Index) {
        const agent::AiChatEntry& Entry = Entries[Index];
        ImGui::PushID(static_cast<i32>(Index));
        switch (Entry.Kind) {
            case agent::AiChatEntryKind::User:
                ImGui::Spacing();
                ImGui::TextColored(UserColor, "You");
                ImGui::TextWrapped("%s", Entry.Text.c_str());
                break;
            case agent::AiChatEntryKind::Assistant:
                ImGui::Spacing();
                ImGui::TextColored(AssistantColor, "AI");
                ImGui::TextWrapped("%s", Entry.Text.c_str());
                break;
            case agent::AiChatEntryKind::ToolCall:
            case agent::AiChatEntryKind::ToolResult: {
                const bool IsCall = Entry.Kind == agent::AiChatEntryKind::ToolCall;
                if (Entry.IsError) {
                    ImGui::PushStyleColor(ImGuiCol_Text, ErrorColor);
                }
                const std::string Label = std::format("{} {}", IsCall ? "> tool" : "< result", Entry.Text);
                if (ImGui::TreeNodeEx(Label.c_str(), ImGuiTreeNodeFlags_SpanAvailWidth)) {
                    ImGui::TextWrapped("%s", Entry.Detail.empty() ? "(empty)" : Entry.Detail.c_str());
                    ImGui::TreePop();
                }
                if (Entry.IsError) {
                    ImGui::PopStyleColor();
                }
                break;
            }
            case agent::AiChatEntryKind::Status:
                ImGui::TextDisabled("%s", Entry.Text.c_str());
                break;
            case agent::AiChatEntryKind::Error:
                ImGui::PushStyleColor(ImGuiCol_Text, ErrorColor);
                ImGui::TextWrapped("%s", Entry.Text.c_str());
                ImGui::PopStyleColor();
                if (!Entry.Detail.empty() && ImGui::TreeNodeEx("details", ImGuiTreeNodeFlags_SpanAvailWidth)) {
                    ImGui::TextWrapped("%s", Entry.Detail.c_str());
                    ImGui::TreePop();
                }
                break;
            case agent::AiChatEntryKind::PermissionRequest:
                DrawPermissionRequest(Index, Entry);
                break;
        }
        ImGui::PopID();
    }

    // Follow new output while the view is at the bottom; leave it alone while the person scrolls back.
    const std::size_t LastSize = Entries.empty() ? 0u : Entries.back().Text.size();
    const bool Grew = Entries.size() != DrawnEntryCount || LastSize != DrawnLastEntrySize;
    DrawnEntryCount = Entries.size();
    DrawnLastEntrySize = LastSize;
    if (Grew && ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 40.0f) {
        ImGui::SetScrollHereY(1.0f);
    }
}

void AiChatPanel::DrawToolbar() {
    LoadAgents();
    if (!Agents.empty()) {
        ImGui::SetNextItemWidth(150.0f);
        if (ImGui::BeginCombo("##Agent", Agents[SelectedAgent].DisplayName.c_str())) {
            for (std::size_t Index = 0; Index < Agents.size(); ++Index) {
                if (ImGui::Selectable(Agents[Index].DisplayName.c_str(), Index == SelectedAgent)) {
                    SelectAgent(Index);
                }
            }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(
                "AI agent. Switching starts a new chat. More agents: ai_chat/agents.json next to the executable."
            );
        }
        ImGui::SameLine();
    }
    const std::vector<agent::AiChatMode>& Modes = Chat.GetModes();
    if (Chat.IsRunning() && !Modes.empty()) {
        const auto Current = std::ranges::find(Modes, Chat.GetCurrentModeId(), &agent::AiChatMode::Id);
        const std::string CurrentName = (Current != Modes.end()) ? Current->Name : Chat.GetCurrentModeId();
        ImGui::SetNextItemWidth(130.0f);
        if (ImGui::BeginCombo("##Mode", CurrentName.c_str())) {
            for (const agent::AiChatMode& Mode : Modes) {
                const std::string Label = std::format("{}##{}", Mode.Name.empty() ? Mode.Id : Mode.Name, Mode.Id);
                if (ImGui::Selectable(Label.c_str(), Mode.Id == Chat.GetCurrentModeId())) {
                    Chat.SetMode(Mode.Id);
                }
            }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Agent mode: how much it may do without asking");
        }
        ImGui::SameLine();
    }
    if (Chat.IsWaitingForPermission()) {
        ImGui::TextColored(QuestionColor, "Waiting for your approval below");
    } else if (Chat.IsBusy()) {
        ImGui::TextDisabled("Working...");
        ImGui::SameLine();
        if (ImGui::SmallButton("Stop")) {
            Chat.Interrupt();
        }
    } else if (Chat.IsRunning()) {
        ImGui::TextDisabled("%s", Chat.GetAgentTitle().c_str());
    } else {
        ImGui::TextColored(QuestionColor, "Not connected");
        ImGui::SameLine();
        if (ImGui::SmallButton("Connect")) {
            (void)StartChat();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Starts the selected AI agent. The reason it stopped or could not start is shown below.");
        }
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("New Chat")) {
        StartNewChat();
    }
    DrawUndoAndLogStatus();
}

void AiChatPanel::DrawUndoAndLogStatus() {
    ImGui::SameLine();
    ImGui::BeginDisabled(UndoTurns.empty() || Chat.IsBusy());
    if (ImGui::SmallButton("Undo")) {
        UndoLastReply();
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip(
            "%s",
            UndoTurns.empty() ? "Takes back the AI's last reply (nothing to undo yet)" : DescribeLastUndoTurn().c_str()
        );
    }

    const core::LogHistory& History = RuntimePtr->GetLogHistory();
    const u64 Errors = History.CountAfter(LogSequenceSeen, core::LogLevel::Error) +
        History.CountAfter(LogSequenceSeen, core::LogLevel::Fatal);
    const u64 Warnings = History.CountAfter(LogSequenceSeen, core::LogLevel::Warn);
    if (Errors + Warnings > 0u) {
        ImGui::SameLine();
        ImGui::TextColored(
            Errors > 0u ? ErrorColor : QuestionColor,
            "Log: %" PRIu64 " errors, %" PRIu64 " warnings",
            Errors,
            Warnings
        );
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(
                "New since your last message. The AI is told with your next message and reads them with log_read."
            );
        }
    }
}

void AiChatPanel::ConnectIfWanted() {
    if (!AutoConnect || AutoConnectDone) {
        return;
    }
    // Once per chat: an agent that is missing, not signed in or exits stays stopped until "Connect" or a message,
    // so a broken setup does not restart the agent every frame. The game keeps running either way.
    AutoConnectDone = true;
    if (!Chat.IsRunning()) {
        (void)StartChat();
    }
}

void AiChatPanel::Draw(bool& Visible, const AiChatContextInfo& Info) {
    (void)Chat.Poll();
    SaveSessionIdIfChanged();
    SendRestartResult(Info);
    // Before the rebuild check: a reply that ends with a rebuild request is recorded before the engine quits.
    UpdateTurnRecording();
    UpdateRebuildRestart();
    ConnectIfWanted();
    if (FocusInput) {
        Visible = true;
        ImGui::SetNextWindowFocus();
    }
    if (!Visible) {
        return;
    }
    if (ImGui::Begin("AI Chat", &Visible)) {
        DrawToolbar();
        ImGui::Separator();

        const f32 InputHeight = ImGui::GetFrameHeightWithSpacing();
        if (ImGui::BeginChild("ChatLog", ImVec2{0.0f, -InputHeight}, ImGuiChildFlags_None)) {
            DrawEntries();
        }
        ImGui::EndChild();

        ImGui::SetNextItemWidth(-1.0f);
        if (FocusInput) {
            ImGui::SetKeyboardFocusHere();
            FocusInput = false;
        }
        if (ImGui::InputTextWithHint(
                "##ChatInput",
                "Ask the AI (Enter: send)",
                InputBuffer.data(),
                InputBuffer.size(),
                ImGuiInputTextFlags_EnterReturnsTrue
            )) {
            SendInput(Info);
            // Stay in the input line for the next message.
            ImGui::SetKeyboardFocusHere(-1);
        }
    }
    ImGui::End();
}

}  // namespace plana::devtools

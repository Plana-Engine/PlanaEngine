#include "AiChatPanel.h"

#include <SDL3/SDL.h>
#include <imgui.h>

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <nlohmann/json.hpp>
#include <sstream>
#include <string_view>
#include <system_error>
#include <vector>

#include "plana/core/CanonicalJson.h"
#include "plana/core/Log.h"
#include "plana/platform/Process.h"
#include "plana/runtime/Runtime.h"

namespace plana::devtools {

namespace {

// How the AI should work inside DevTools; sent before the first message of a new conversation. Written for any
// agent: tool names are given without an agent's own MCP prefix.
constexpr std::string_view ChatInstructions =
    "You are the AI chat inside Plana Engine DevTools. The person is playing the running game and talks to you from "
    "it. The MCP server named plana controls exactly this running engine instance (world_query, entity_patch, "
    "sim_step, render_capture, tuning_patch, scene_save and the rest); use it to look at and change the game, and "
    "capture a frame to check visual changes. Each message starts with a [Plana DevTools] line describing the "
    "current game, scene, selection and simulation tick. Reply in the person's language and keep replies short: the "
    "chat panel is small. Follow AGENTS.md. Save the scene only when the person asks. Do not call engine_quit unless "
    "the person asks. This executable is running, so do not build it yourself (the link would fail): after changing "
    "C++ call the plana tool engine_rebuild_restart and end your reply; the engine rebuilds, restarts in the same "
    "scene and sends you the build result. Actions that need approval show buttons to the person.";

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

[[nodiscard]] std::filesystem::path GetChatStateDirectory() {
    return GetExecutableDirectory() / "ai_chat";
}

[[nodiscard]] std::filesystem::path GetRestartPlanPath() {
    return GetChatStateDirectory() / "restart_plan.json";
}

// The chosen agent and its conversation, kept so the next DevTools run continues it.
struct SavedChat {
    std::string AgentId;
    std::string SessionId;
};

[[nodiscard]] SavedChat ReadSavedChat() {
    std::ifstream Stream(GetChatStateDirectory() / "session.json");
    if (!Stream.is_open()) {
        return {};
    }
    std::stringstream Text;
    Text << Stream.rdbuf();
    const nlohmann::json Root = nlohmann::json::parse(Text.str(), nullptr, false);
    if (!Root.is_object()) {
        return {};
    }
    return SavedChat{.AgentId = Root.value("agent", ""), .SessionId = Root.value("session_id", "")};
}

void WriteSavedChat(const SavedChat& Chat) {
    const std::filesystem::path Directory = GetChatStateDirectory();
    std::error_code Error;
    std::filesystem::create_directories(Directory, Error);
    std::ofstream Stream(Directory / "session.json", std::ios::binary | std::ios::trunc);
    Stream << core::ToCanonicalJsonText(nlohmann::json{{"agent", Chat.AgentId}, {"session_id", Chat.SessionId}});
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
    return std::format(
        "[Plana DevTools] game={}; scene={}; selected={}; tick={}; simulation={}",
        Info.GameProject.empty() ? std::string("none (engine viewer)") : Info.GameProject,
        Info.ScenePath.empty() ? std::string("none") : Info.ScenePath,
        Selection,
        Info.SimTick,
        Info.SimulationPaused ? "paused" : "running"
    );
}

AiChatPanel::AiChatPanel(runtime::Runtime& TargetRuntime)
    : RuntimePtr(&TargetRuntime) {
    RuntimePtr->SetRebuildRestartAvailable(true);
    PendingRestartResult = agent::TakeAiChatRestartResult(GetRestartPlanPath().string());
}

AiChatPanel::~AiChatPanel() {
    Shutdown();
}

void AiChatPanel::RequestInputFocus() noexcept {
    FocusInput = true;
}

void AiChatPanel::Shutdown() {
    if (RuntimePtr != nullptr) {
        RuntimePtr->SetRebuildRestartAvailable(false);
    }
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
    std::string Error;
    Agents = agent::LoadAiChatAgents((GetChatStateDirectory() / "agents.json").string(), Error);
    if (!Error.empty()) {
        Chat.AddNote(agent::AiChatEntryKind::Error, Error);
    }
    const SavedChat Saved = ReadSavedChat();
    SavedSessionId = Saved.SessionId;
    const auto Found = std::ranges::find(Agents, Saved.AgentId, &agent::AiChatAgentConfig::Id);
    SelectedAgent = (Found != Agents.end()) ? static_cast<std::size_t>(Found - Agents.begin()) : 0u;
    if (Found == Agents.end()) {
        SavedSessionId.clear();  // the conversation belonged to an agent that is no longer listed
    }
}

bool AiChatPanel::StartChat() {
    LoadAgents();
    if (Agents.empty()) {
        return false;
    }
    // A private agent server for the chat, so the AI reaches this engine whether or not --agent-port was given.
    if (IpcServer == nullptr) {
        IpcServer = std::make_unique<agent::AgentIpcServer>(*RuntimePtr);
        if (!IpcServer->Start(agent::AgentIpcServerConfig{.Port = 0})) {
            IpcServer.reset();
            Chat.AddNote(agent::AiChatEntryKind::Error, "Could not start the agent server the AI connects to");
            return false;
        }
    }

    const std::filesystem::path ExecutableDirectory = GetExecutableDirectory();
#if defined(_WIN32)
    const std::filesystem::path PlanaExecutable = ExecutableDirectory / "plana.exe";
#else
    const std::filesystem::path PlanaExecutable = ExecutableDirectory / "plana";
#endif
    std::error_code FileError;
    if (!std::filesystem::is_regular_file(PlanaExecutable, FileError)) {
        Chat.AddNote(
            agent::AiChatEntryKind::Error,
            std::format(
                "'{}' is missing (build target plana_cli): the AI cannot reach this game",
                PlanaExecutable.string()
            )
        );
    }

    agent::AiChatConfig Config;
    Config.Agent = Agents[SelectedAgent];
    const std::filesystem::path RepositoryRoot = FindRepositoryRoot(ExecutableDirectory);
    Config.WorkingDirectory =
        RepositoryRoot.empty() ? std::filesystem::current_path().string() : RepositoryRoot.string();
    Config.McpServers = {agent::MakeEngineMcpServer(PlanaExecutable.string(), IpcServer->GetBoundPort())};
    Config.ResumeSessionId = SavedSessionId;
    Config.Instructions = std::string(ChatInstructions);
    std::string Error;
    if (!Chat.Start(Config, Error)) {
        PLANA_LOG_ERROR("DevTools", "AI chat: {}", Error);
        return false;
    }
    PLANA_LOG_INFO(
        "DevTools",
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
    if (Chat.Send(Text, BuildAiChatContextHeader(Info))) {
        InputBuffer.fill('\0');
    }
}

void AiChatPanel::StartNewChat() {
    LoadAgents();
    Chat.Stop();
    Chat.ClearEntries();
    SavedSessionId.clear();
    if (!Agents.empty()) {
        WriteSavedChat({.AgentId = Agents[SelectedAgent].Id, .SessionId = {}});
    }
    DrawnEntryCount = 0;
    DrawnLastEntrySize = 0;
}

void AiChatPanel::SelectAgent(std::size_t Index) {
    if (Index >= Agents.size() || Index == SelectedAgent) {
        return;
    }
    SelectedAgent = Index;
    StartNewChat();
    Chat.AddNote(
        agent::AiChatEntryKind::Status,
        std::format("Next message goes to {}", Agents[SelectedAgent].DisplayName)
    );
}

void AiChatPanel::SaveSessionIdIfChanged() {
    const std::string& Current = Chat.GetSessionId();
    if (!Current.empty() && Current != SavedSessionId && !Agents.empty()) {
        SavedSessionId = Current;
        WriteSavedChat({.AgentId = Agents[SelectedAgent].Id, .SessionId = SavedSessionId});
    }
}

void AiChatPanel::UpdateRebuildRestart() {
    if (RuntimePtr->TakeRebuildRestartRequest()) {
        RestartRequested = true;
        Chat.AddNote(agent::AiChatEntryKind::Status, "Rebuild and restart: starts when the AI's reply ends");
    }
    if (RestartRequested && !Chat.IsBusy()) {
        RestartRequested = false;
        StartRebuildRestart();
    }
}

void AiChatPanel::StartRebuildRestart() {
    const std::filesystem::path ExecutableDirectory = GetExecutableDirectory();
    const std::filesystem::path RepositoryRoot = FindRepositoryRoot(ExecutableDirectory);
    const std::string ExecutablePath = platform::GetCurrentExecutablePath();
    agent::AiChatRestartPlan Plan;
    Plan.WaitProcessId = platform::GetCurrentProcessIdentifier();
    Plan.BuildDirectory = agent::FindBuildDirectory(ExecutableDirectory.string());
    Plan.Targets = agent::RebuildTargetsForExecutable(std::filesystem::path(ExecutablePath).stem().string());
    Plan.Executable = ExecutablePath;
    Plan.ScenePath = RuntimePtr->GetLoadedScenePath();
    Plan.Arguments = agent::ReplaceSceneArgument(platform::GetCurrentProcessArguments(), Plan.ScenePath);
    Plan.WorkingDirectory = std::filesystem::current_path().string();
    Plan.LogPath = (GetChatStateDirectory() / "rebuild.log").string();
    Plan.ResultPath = (GetChatStateDirectory() / "restart_result.json").string();
    if (RepositoryRoot.empty() || Plan.BuildDirectory.empty() || ExecutablePath.empty()) {
        Chat.AddNote(
            agent::AiChatEntryKind::Error,
            "Rebuild and restart needs an executable inside the engine repository's build tree; restart by hand"
        );
        return;
    }

    std::string Error;
    const std::string PlanPath = GetRestartPlanPath().string();
    const platform::ProcessLaunchRequest Script =
        agent::BuildRebuildRestartLaunchRequest(RepositoryRoot.string(), PlanPath);
    if (!agent::WriteAiChatRestartPlan(PlanPath, Plan, Error) || !platform::LaunchDetachedProcess(Script, Error)) {
        Chat.AddNote(agent::AiChatEntryKind::Error, std::format("Rebuild and restart failed to start: {}", Error));
        return;
    }
    PLANA_LOG_INFO("DevTools", "AI chat: quitting to rebuild '{}' and restart", ExecutablePath);
    Chat.Stop();
    RuntimePtr->GetPlatform().RequestQuit();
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
    (void)Chat.SendEngineNotice(agent::BuildAiChatRestartMessage(Result), BuildAiChatContextHeader(Info));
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
        ImGui::PushID(static_cast<int>(Index));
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
        ImGui::TextDisabled("Press Enter anywhere to talk to the AI.");
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("New Chat")) {
        StartNewChat();
    }
}

void AiChatPanel::Draw(bool& Visible, const AiChatContextInfo& Info) {
    (void)Chat.Poll();
    SaveSessionIdIfChanged();
    SendRestartResult(Info);
    UpdateRebuildRestart();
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
                "Ask the AI (Enter: send, Esc: back to the game)",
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

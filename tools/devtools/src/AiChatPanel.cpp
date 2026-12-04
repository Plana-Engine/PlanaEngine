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
#include "plana/runtime/Runtime.h"

namespace plana::devtools {

namespace {

// Kept on one line: Windows passes it through a command line (cmd.exe for an npm-installed CLI).
constexpr std::string_view ChatSystemPrompt =
    "You are the AI chat inside Plana Engine DevTools. The person is playing the running game and talks to you from "
    "it. The MCP server named plana controls exactly this running engine instance (world_query, entity_patch, "
    "sim_step, render_capture, tuning_patch, scene_save and the rest); use it to look at and change the game, and "
    "capture a frame to check visual changes. Each message starts with a [Plana DevTools] line describing the "
    "current game, scene, selection and simulation tick. Reply in the person's language and keep replies short: the "
    "chat panel is small. Follow AGENTS.md. Save the scene only when the person asks. Do not call engine_quit unless "
    "the person asks. This executable is running, so a C++ rebuild cannot relink it: after changing C++ say that a "
    "restart is needed (automatic rebuild and restart is planned).";

// Tools the CLI runs without asking. Edits inside the repository are allowed by the acceptEdits permission mode.
const std::vector<std::string>& ChatAllowedTools() {
    static const std::vector<std::string> Tools = {
        "mcp__plana",
        "Read",
        "Glob",
        "Grep",
        "Edit",
        "Write",
        "Bash(cmake:*)",
        "Bash(ctest:*)",
        "Bash(git status:*)",
        "Bash(git diff:*)",
        "Bash(git log:*)",
        "Bash(python:*)",
        "Bash(python3:*)",
    };
    return Tools;
}

constexpr ImVec4 UserColor{0.55f, 0.75f, 1.00f, 1.00f};
constexpr ImVec4 AssistantColor{0.55f, 0.90f, 0.60f, 1.00f};
constexpr ImVec4 ErrorColor{1.00f, 0.45f, 0.35f, 1.00f};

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

[[nodiscard]] std::string ReadSavedSessionId() {
    std::ifstream Stream(GetChatStateDirectory() / "session.json");
    if (!Stream.is_open()) {
        return {};
    }
    std::stringstream Text;
    Text << Stream.rdbuf();
    const nlohmann::json Root = nlohmann::json::parse(Text.str(), nullptr, false);
    return (Root.is_object() && Root.contains("session_id") && Root["session_id"].is_string())
        ? Root["session_id"].get<std::string>()
        : std::string{};
}

void WriteSavedSessionId(const std::string& SessionId) {
    const std::filesystem::path Directory = GetChatStateDirectory();
    std::error_code Error;
    std::filesystem::create_directories(Directory, Error);
    if (SessionId.empty()) {
        std::filesystem::remove(Directory / "session.json", Error);
        return;
    }
    std::ofstream Stream(Directory / "session.json", std::ios::binary | std::ios::trunc);
    Stream << core::ToCanonicalJsonText(nlohmann::json{{"session_id", SessionId}});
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
    : RuntimePtr(&TargetRuntime) {}

AiChatPanel::~AiChatPanel() {
    Shutdown();
}

void AiChatPanel::RequestInputFocus() noexcept {
    FocusInput = true;
}

void AiChatPanel::Shutdown() {
    Chat.Stop();
    if (IpcServer != nullptr) {
        IpcServer->Stop();
        IpcServer.reset();
    }
}

bool AiChatPanel::StartChat() {
    if (!SavedSessionLoaded) {
        SavedSessionId = ReadSavedSessionId();
        SavedSessionLoaded = true;
    }
    // A private agent server for the chat, so the AI reaches this engine whether or not --agent-port was given.
    if (IpcServer == nullptr) {
        IpcServer = std::make_unique<agent::AgentIpcServer>(*RuntimePtr);
        if (!IpcServer->Start(agent::AgentIpcServerConfig{.Port = 0})) {
            IpcServer.reset();
            PLANA_LOG_ERROR("DevTools", "AI chat could not start its agent server");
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
        PLANA_LOG_ERROR(
            "DevTools",
            "AI chat needs the plana CLI next to this executable: '{}'",
            PlanaExecutable.string()
        );
    }
    const std::filesystem::path McpConfigPath = GetChatStateDirectory() / "mcp_config.json";
    std::string Error;
    if (!agent::WriteAiChatMcpConfig(
            McpConfigPath.string(),
            PlanaExecutable.string(),
            IpcServer->GetBoundPort(),
            Error
        )) {
        PLANA_LOG_ERROR("DevTools", "AI chat: {}", Error);
        return false;
    }

    agent::AiChatConfig Config;
    const std::filesystem::path RepositoryRoot = FindRepositoryRoot(ExecutableDirectory);
    Config.WorkingDirectory = RepositoryRoot.empty() ? std::string{} : RepositoryRoot.string();
    Config.McpConfigPath = McpConfigPath.string();
    Config.ResumeSessionId = SavedSessionId;
    Config.AppendSystemPrompt = std::string(ChatSystemPrompt);
    Config.AllowedTools = ChatAllowedTools();
    if (!Chat.Start(Config, Error)) {
        PLANA_LOG_ERROR("DevTools", "AI chat: {}", Error);
        return false;
    }
    PLANA_LOG_INFO(
        "DevTools",
        "AI chat started (agent port {}, repository '{}')",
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
    Chat.Stop();
    Chat.ClearEntries();
    SavedSessionId.clear();
    SavedSessionLoaded = true;
    WriteSavedSessionId({});
    DrawnEntryCount = 0;
    DrawnLastEntrySize = 0;
}

void AiChatPanel::SaveSessionIdIfChanged() {
    const std::string& Current = Chat.GetSessionId();
    if (!Current.empty() && Current != SavedSessionId) {
        SavedSessionId = Current;
        WriteSavedSessionId(SavedSessionId);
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

void AiChatPanel::Draw(bool& Visible, const AiChatContextInfo& Info) {
    (void)Chat.Poll();
    SaveSessionIdIfChanged();
    if (FocusInput) {
        Visible = true;
        ImGui::SetNextWindowFocus();
    }
    if (!Visible) {
        return;
    }
    if (ImGui::Begin("AI Chat", &Visible)) {
        if (Chat.IsBusy()) {
            ImGui::TextDisabled("AI is working...");
            ImGui::SameLine();
            if (ImGui::SmallButton("Stop")) {
                Chat.Interrupt();
            }
        } else if (Chat.IsRunning()) {
            ImGui::TextDisabled("Claude Code %s", Chat.GetModel().c_str());
        } else {
            ImGui::TextDisabled("Press Enter anywhere to talk to the AI.");
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("New Chat")) {
            StartNewChat();
        }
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

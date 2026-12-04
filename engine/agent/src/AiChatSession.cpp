#include "plana/agent/AiChatSession.h"

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <nlohmann/json.hpp>
#include <optional>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "plana/core/CanonicalJson.h"
#include "plana/platform/ChildProcess.h"
#include "plana/platform/Process.h"

namespace plana::agent {

namespace {

// Tool inputs and results are shown folded in a small panel; longer text is cut.
constexpr std::size_t MaxDetailCharacters = 600;

[[nodiscard]] std::string ToWireText(const nlohmann::json& Value) {
    return Value.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

// Cuts Text to at most MaxCharacters bytes without splitting a UTF-8 sequence.
[[nodiscard]] std::string Shorten(std::string Text, std::size_t MaxCharacters = MaxDetailCharacters) {
    if (Text.size() <= MaxCharacters) {
        return Text;
    }
    std::size_t Cut = MaxCharacters;
    while (Cut > 0 && (static_cast<unsigned char>(Text[Cut]) & 0xC0u) == 0x80u) {
        --Cut;
    }
    Text.resize(Cut);
    Text += " ...";
    return Text;
}

// `mcp__plana__entity_patch` -> `engine: entity_patch`; built-in tools keep their name (`Edit`, `Bash`).
[[nodiscard]] std::string DisplayToolName(std::string_view Name) {
    constexpr std::string_view EnginePrefix = "mcp__plana__";
    if (Name.starts_with(EnginePrefix)) {
        return std::format("engine: {}", Name.substr(EnginePrefix.size()));
    }
    constexpr std::string_view McpPrefix = "mcp__";
    if (Name.starts_with(McpPrefix)) {
        std::string Rest(Name.substr(McpPrefix.size()));
        const std::size_t Separator = Rest.find("__");
        if (Separator != std::string::npos) {
            Rest.replace(Separator, 2, ": ");
        }
        return Rest;
    }
    return std::string(Name);
}

// A tool_result `content` is a string or an array of blocks; only text blocks are shown.
[[nodiscard]] std::string ToolResultText(const nlohmann::json& Content) {
    if (Content.is_string()) {
        return Content.get<std::string>();
    }
    std::string Text;
    if (Content.is_array()) {
        for (const nlohmann::json& Block : Content) {
            if (Block.is_object() && Block.value("type", "") == "text" && Block.contains("text") &&
                Block["text"].is_string()) {
                if (!Text.empty()) {
                    Text.push_back('\n');
                }
                Text += Block["text"].get<std::string>();
            } else if (Block.is_object() && Block.value("type", "") == "image") {
                Text += Text.empty() ? "[image]" : "\n[image]";
            }
        }
    }
    return Text;
}

[[nodiscard]] std::string ResolveExecutable(std::string_view Requested) {
    std::string Found = platform::FindExecutableOnPath(Requested);
    if (!Found.empty() || Requested != "claude") {
        return Found;
    }
    // Default install locations that may be missing from PATH in a process started from a shortcut.
    std::vector<std::filesystem::path> Candidates;
#if defined(_WIN32)
    if (const std::string Profile = platform::ReadEnvironmentVariable("USERPROFILE"); !Profile.empty()) {
        Candidates.emplace_back(std::filesystem::path(Profile) / ".local" / "bin" / "claude.exe");
    }
    if (const std::string AppData = platform::ReadEnvironmentVariable("APPDATA"); !AppData.empty()) {
        Candidates.emplace_back(std::filesystem::path(AppData) / "npm" / "claude.cmd");
    }
#else
    if (const std::string Home = platform::ReadEnvironmentVariable("HOME"); !Home.empty()) {
        Candidates.emplace_back(std::filesystem::path(Home) / ".local" / "bin" / "claude");
        Candidates.emplace_back(std::filesystem::path(Home) / ".claude" / "local" / "claude");
    }
#endif
    std::error_code Error;
    for (const std::filesystem::path& Candidate : Candidates) {
        if (std::filesystem::is_regular_file(Candidate, Error)) {
            return Candidate.string();
        }
    }
    return {};
}

}  // namespace

platform::ProcessLaunchRequest BuildAiChatLaunchRequest(const AiChatConfig& Config) {
    platform::ProcessLaunchRequest Request;
    Request.ExecutablePath = Config.ExecutablePath;
    std::vector<std::string>& Arguments = Request.Arguments;
    Arguments = Config.LeadingArguments;
    Arguments.insert(
        Arguments.end(),
        {"-p",
         "--input-format",
         "stream-json",
         "--output-format",
         "stream-json",
         "--verbose",
         "--include-partial-messages"}
    );
    if (!Config.McpConfigPath.empty()) {
        Arguments.insert(Arguments.end(), {"--mcp-config", Config.McpConfigPath});
    }
    if (!Config.ResumeSessionId.empty()) {
        Arguments.insert(Arguments.end(), {"--resume", Config.ResumeSessionId});
    }
    if (!Config.PermissionMode.empty()) {
        Arguments.insert(Arguments.end(), {"--permission-mode", Config.PermissionMode});
    }
    if (Config.AskPermissionInChat) {
        Arguments.insert(Arguments.end(), {"--permission-prompt-tool", "stdio"});
    }
    if (!Config.AppendSystemPrompt.empty()) {
        Arguments.insert(Arguments.end(), {"--append-system-prompt", Config.AppendSystemPrompt});
    }
    // Variadic flag: keep it last so it cannot swallow the following flags.
    if (!Config.AllowedTools.empty()) {
        Arguments.emplace_back("--allowedTools");
        Arguments.insert(Arguments.end(), Config.AllowedTools.begin(), Config.AllowedTools.end());
    }
    return Request;
}

bool WriteAiChatMcpConfig(
    std::string_view OutputPath,
    std::string_view PlanaExecutable,
    u16 Port,
    std::string& OutError
) {
    const nlohmann::json Root = {
        {"mcpServers",
         {{"plana",
           {{"type", "stdio"},
            {"command", std::string(PlanaExecutable)},
            {"args", nlohmann::json::array({"--mcp", "--connect-port", std::to_string(Port)})}}}}},
    };
    const std::filesystem::path Path(OutputPath);
    std::error_code Error;
    if (Path.has_parent_path()) {
        std::filesystem::create_directories(Path.parent_path(), Error);
    }
    std::ofstream Stream(Path, std::ios::binary | std::ios::trunc);
    if (!Stream.is_open()) {
        OutError = std::format("cannot write MCP config '{}'", Path.string());
        return false;
    }
    Stream << core::ToCanonicalJsonText(Root);
    return static_cast<bool>(Stream);
}

struct AiChatSession::ImplState {
    platform::ChildProcess Process;
    std::vector<AiChatEntry> Entries;
    std::string SessionId;
    std::string Model;
    std::unordered_map<std::string, std::string> ToolNamesById;
    std::unordered_set<std::string> HiddenToolIds;
    // Tool input of each unanswered permission request, sent back unchanged when the person allows it.
    std::unordered_map<std::string, nlohmann::json> PermissionInputs;
    // Assistant entry receiving streamed text deltas; replaced by the full text when the message arrives.
    std::optional<std::size_t> StreamingEntry;
    u32 PendingTurns = 0;
    bool Connected = false;
    // Last reported status of the engine MCP server "plana".
    std::string EngineServerStatus;
    // Set by Interrupt(): the failed result that ends the turn is the stop, not an error.
    bool InterruptRequested = false;
    u32 InterruptCount = 0;
    bool Running = false;

    void Push(AiChatEntryKind Kind, std::string Text, std::string Detail = {}, bool IsError = false) {
        Entries.push_back(
            AiChatEntry{
                .Kind = Kind,
                .Text = std::move(Text),
                .Detail = std::move(Detail),
                .IsError = IsError,
                .RequestId = {},
                .Answered = false,
                .Allowed = false
            }
        );
    }

    void ApplySystem(const nlohmann::json& Message) {
        if (Message.value("subtype", "") != "init") {
            return;
        }
        SessionId = Message.value("session_id", SessionId);
        Model = Message.value("model", Model);
        // The CLI repeats init at the start of every turn; report the connection and MCP state only when it changes.
        if (!Connected) {
            Connected = true;
            Push(
                AiChatEntryKind::Status,
                Model.empty() ? "Connected to Claude Code" : std::format("Connected to Claude Code ({})", Model)
            );
        }
        if (Message.contains("mcp_servers") && Message["mcp_servers"].is_array()) {
            for (const nlohmann::json& Server : Message["mcp_servers"]) {
                const std::string Status = Server.value("status", "");
                if (Server.value("name", "") != "plana" || Status == EngineServerStatus) {
                    continue;
                }
                EngineServerStatus = Status;
                if (Status != "connected") {
                    Push(
                        AiChatEntryKind::Error,
                        std::format("Engine MCP server is '{}': the AI cannot reach this game", Status)
                    );
                }
            }
        }
    }

    void ApplyStreamEvent(const nlohmann::json& Message) {
        const nlohmann::json& Event = Message.contains("event") ? Message["event"] : Message;
        if (!Event.is_object() || Event.value("type", "") != "content_block_delta" || !Event.contains("delta")) {
            return;
        }
        const nlohmann::json& Delta = Event["delta"];
        if (!Delta.is_object() || Delta.value("type", "") != "text_delta" || !Delta.contains("text") ||
            !Delta["text"].is_string()) {
            return;
        }
        if (!StreamingEntry.has_value()) {
            Push(AiChatEntryKind::Assistant, {});
            StreamingEntry = Entries.size() - 1u;
        }
        Entries[*StreamingEntry].Text += Delta["text"].get<std::string>();
    }

    void ApplyAssistant(const nlohmann::json& Message) {
        const nlohmann::json* Content = nullptr;
        if (Message.contains("message") && Message["message"].is_object() && Message["message"].contains("content")) {
            Content = &Message["message"]["content"];
        }
        if (Content == nullptr || !Content->is_array()) {
            return;
        }
        for (const nlohmann::json& Block : *Content) {
            const std::string Type = Block.value("type", "");
            if (Type == "text" && Block.contains("text") && Block["text"].is_string()) {
                std::string Text = Block["text"].get<std::string>();
                if (StreamingEntry.has_value()) {
                    Entries[*StreamingEntry].Text = std::move(Text);
                    StreamingEntry.reset();
                } else if (!Text.empty()) {
                    Push(AiChatEntryKind::Assistant, std::move(Text));
                }
            } else if (Type == "tool_use") {
                StreamingEntry.reset();
                const std::string RawName = Block.value("name", "tool");
                // The CLI's own tool lookup (loading deferred MCP tools) says nothing to the person.
                if (RawName == "ToolSearch") {
                    HiddenToolIds.insert(Block.value("id", ""));
                    continue;
                }
                const std::string Name = DisplayToolName(RawName);
                ToolNamesById[Block.value("id", "")] = Name;
                const std::string Input = Block.contains("input") ? ToWireText(Block["input"]) : std::string{};
                Push(AiChatEntryKind::ToolCall, Name, Shorten(Input));
            }
        }
    }

    void ApplyUser(const nlohmann::json& Message) {
        if (!Message.contains("message") || !Message["message"].is_object()) {
            return;
        }
        const nlohmann::json& Content = Message["message"].value("content", nlohmann::json());
        if (!Content.is_array()) {
            return;
        }
        for (const nlohmann::json& Block : Content) {
            if (!Block.is_object() || Block.value("type", "") != "tool_result") {
                continue;
            }
            if (HiddenToolIds.contains(Block.value("tool_use_id", ""))) {
                continue;
            }
            const auto Found = ToolNamesById.find(Block.value("tool_use_id", ""));
            const std::string Name = (Found != ToolNamesById.end()) ? Found->second : std::string("tool");
            const bool Failed = Block.value("is_error", false);
            const std::string Text = Block.contains("content") ? ToolResultText(Block["content"]) : std::string{};
            Push(AiChatEntryKind::ToolResult, Name, Shorten(Text), Failed);
        }
    }

    [[nodiscard]] bool SendTurn(std::string_view Text, std::string_view ContextHeader) {
        if (!Running) {
            return false;
        }
        std::string Content = ContextHeader.empty() ? std::string(Text) : std::format("{}\n\n{}", ContextHeader, Text);
        const nlohmann::json Message = {
            {"type", "user"},
            {"message",
             {{"role", "user"},
              {"content", nlohmann::json::array({{{"type", "text"}, {"text", std::move(Content)}}})}}},
        };
        if (!Process.WriteLine(ToWireText(Message))) {
            Push(AiChatEntryKind::Error, "Could not send the message: Claude Code is not reading input", {}, true);
            return false;
        }
        ++PendingTurns;
        return true;
    }

    void CloseUnansweredPermissions() {
        for (AiChatEntry& Entry : Entries) {
            if (Entry.Kind == AiChatEntryKind::PermissionRequest) {
                Entry.Answered = true;
            }
        }
        PermissionInputs.clear();
    }

    void WriteControlResponse(const std::string& RequestId, nlohmann::json Response, bool Failed = false) {
        nlohmann::json Envelope = {{"type", "control_response"}};
        Envelope["response"] = Failed
            ? nlohmann::json{{"subtype", "error"}, {"request_id", RequestId}, {"error", std::move(Response)}}
            : nlohmann::json{{"subtype", "success"}, {"request_id", RequestId}, {"response", std::move(Response)}};
        (void)Process.WriteLine(ToWireText(Envelope));
    }

    // The CLI asks before running a tool outside the allowed list (`--permission-prompt-tool stdio`).
    void ApplyControlRequest(const nlohmann::json& Message) {
        const std::string RequestId = Message.value("request_id", "");
        const nlohmann::json Request = Message.value("request", nlohmann::json::object());
        if (Request.value("subtype", "") != "can_use_tool") {
            WriteControlResponse(RequestId, "unsupported request", true);
            return;
        }
        StreamingEntry.reset();
        const nlohmann::json Input = Request.value("input", nlohmann::json::object());
        std::string Detail;
        if (Input.contains("command") && Input["command"].is_string()) {
            Detail = Input["command"].get<std::string>();
        } else if (Input.contains("file_path") && Input["file_path"].is_string()) {
            Detail = Input["file_path"].get<std::string>();
        } else {
            Detail = ToWireText(Input);
        }
        const std::string Description = Request.value("description", "");
        if (!Description.empty() && Description != Detail) {
            Detail = std::format("{}\n{}", Description, Detail);
        }
        PermissionInputs[RequestId] = Input;
        Push(AiChatEntryKind::PermissionRequest, DisplayToolName(Request.value("tool_name", "tool")), Shorten(Detail));
        Entries.back().RequestId = RequestId;
    }

    void ApplyResult(const nlohmann::json& Message) {
        StreamingEntry.reset();
        CloseUnansweredPermissions();
        if (PendingTurns > 0) {
            --PendingTurns;
        }
        SessionId = Message.value("session_id", SessionId);
        const bool Failed = Message.value("is_error", false) || Message.value("subtype", "success") != "success";
        const bool WasInterrupted = std::exchange(InterruptRequested, false);
        if (Failed && WasInterrupted) {
            Push(AiChatEntryKind::Status, "Stopped");
        } else if (Failed) {
            std::string Text = Message.contains("result") && Message["result"].is_string()
                ? Message["result"].get<std::string>()
                : Message.value("subtype", "error");
            Push(AiChatEntryKind::Error, std::move(Text), {}, true);
        }
    }
};

AiChatSession::AiChatSession()
    : Impl(std::make_unique<ImplState>()) {}

AiChatSession::~AiChatSession() {
    Stop();
}

bool AiChatSession::Start(const AiChatConfig& Config, std::string& OutError) {
    if (Impl->Running) {
        return true;
    }
    AiChatConfig Resolved = Config;
    Resolved.ExecutablePath = ResolveExecutable(Config.ExecutablePath);
    if (Resolved.ExecutablePath.empty()) {
        OutError = std::format(
            "Claude Code ('{}') was not found. Install it from https://claude.com/claude-code and run 'claude' once in "
            "a "
            "terminal to log in.",
            Config.ExecutablePath
        );
        Impl->Push(AiChatEntryKind::Error, OutError, {}, true);
        return false;
    }
    if (!Impl->Process.Start(BuildAiChatLaunchRequest(Resolved), Config.WorkingDirectory, OutError)) {
        Impl->Push(AiChatEntryKind::Error, OutError, {}, true);
        return false;
    }
    Impl->Running = true;
    Impl->Connected = false;
    Impl->EngineServerStatus.clear();
    Impl->InterruptRequested = false;
    Impl->PendingTurns = 0;
    Impl->StreamingEntry.reset();
    Impl->SessionId = Config.ResumeSessionId;
    Impl->Push(
        AiChatEntryKind::Status,
        Config.ResumeSessionId.empty() ? "Starting Claude Code" : "Resuming conversation"
    );
    return true;
}

void AiChatSession::Stop() {
    if (!Impl) {
        return;
    }
    Impl->Process.Terminate();
    Impl->Running = false;
    Impl->PendingTurns = 0;
    Impl->StreamingEntry.reset();
    Impl->CloseUnansweredPermissions();
}

bool AiChatSession::Send(std::string_view UserText, std::string_view ContextHeader) {
    if (!Impl->SendTurn(UserText, ContextHeader)) {
        return false;
    }
    Impl->Push(AiChatEntryKind::User, std::string(UserText));
    return true;
}

bool AiChatSession::SendEngineNotice(std::string_view NoticeText, std::string_view ContextHeader) {
    if (!Impl->SendTurn(NoticeText, ContextHeader)) {
        return false;
    }
    const std::size_t LineEnd = NoticeText.find('\n');
    Impl->Push(AiChatEntryKind::Status, std::format("Engine: {}", NoticeText.substr(0, LineEnd)));
    return true;
}

void AiChatSession::AddNote(AiChatEntryKind Kind, std::string Text) {
    Impl->Push(Kind, std::move(Text), {}, Kind == AiChatEntryKind::Error);
}

void AiChatSession::Interrupt() {
    if (!Impl->Running || Impl->PendingTurns == 0) {
        return;
    }
    const nlohmann::json Request = {
        {"type", "control_request"},
        {"request_id", std::format("interrupt_{}", ++Impl->InterruptCount)},
        {"request", {{"subtype", "interrupt"}}},
    };
    (void)Impl->Process.WriteLine(ToWireText(Request));
    Impl->InterruptRequested = true;
    Impl->Push(AiChatEntryKind::Status, "Stopping...");
}

void AiChatSession::AnswerPermission(std::size_t EntryIndex, bool Allow) {
    if (EntryIndex >= Impl->Entries.size()) {
        return;
    }
    AiChatEntry& Entry = Impl->Entries[EntryIndex];
    if (Entry.Kind != AiChatEntryKind::PermissionRequest || Entry.Answered) {
        return;
    }
    Entry.Answered = true;
    Entry.Allowed = Allow;
    const auto Found = Impl->PermissionInputs.find(Entry.RequestId);
    nlohmann::json Input = (Found != Impl->PermissionInputs.end()) ? Found->second : nlohmann::json::object();
    if (Found != Impl->PermissionInputs.end()) {
        Impl->PermissionInputs.erase(Found);
    }
    if (!Impl->Running) {
        return;
    }
    Impl->WriteControlResponse(
        Entry.RequestId,
        Allow ? nlohmann::json{{"behavior", "allow"}, {"updatedInput", std::move(Input)}}
              : nlohmann::json{{"behavior", "deny"}, {"message", "The person denied this in the DevTools chat."}}
    );
}

bool AiChatSession::IsWaitingForPermission() const noexcept {
    return std::ranges::any_of(Impl->Entries, [](const AiChatEntry& Entry) {
        return Entry.Kind == AiChatEntryKind::PermissionRequest && !Entry.Answered;
    });
}

u32 AiChatSession::Poll() {
    if (!Impl->Running) {
        return 0;
    }
    u32 Handled = 0;
    for (const std::string& Line : Impl->Process.TakeOutputLines()) {
        ApplyOutputLine(Line);
        ++Handled;
    }
    for (std::string& Line : Impl->Process.TakeErrorLines()) {
        if (!Line.empty()) {
            Impl->Push(AiChatEntryKind::Error, std::move(Line), {}, true);
            ++Handled;
        }
    }
    if (const std::optional<int> ExitCode = Impl->Process.GetExitCode(); ExitCode.has_value()) {
        for (const std::string& Line : Impl->Process.TakeOutputLines()) {
            ApplyOutputLine(Line);
            ++Handled;
        }
        Impl->Process.Terminate();
        Impl->Running = false;
        Impl->PendingTurns = 0;
        Impl->StreamingEntry.reset();
        Impl->CloseUnansweredPermissions();
        Impl->Push(
            AiChatEntryKind::Status,
            std::format("Claude Code exited (code {}). Send a message to start it again.", *ExitCode)
        );
    }
    return Handled;
}

void AiChatSession::ApplyOutputLine(std::string_view Line) {
    if (Line.empty()) {
        return;
    }
    const nlohmann::json Message = nlohmann::json::parse(Line, nullptr, false);
    if (!Message.is_object()) {
        Impl->Push(AiChatEntryKind::Status, std::string(Line));
        return;
    }
    const std::string Type = Message.value("type", "");
    if (Type == "system") {
        Impl->ApplySystem(Message);
    } else if (Type == "stream_event") {
        Impl->ApplyStreamEvent(Message);
    } else if (Type == "assistant") {
        Impl->ApplyAssistant(Message);
    } else if (Type == "user") {
        Impl->ApplyUser(Message);
    } else if (Type == "result") {
        Impl->ApplyResult(Message);
    } else if (Type == "control_request") {
        Impl->ApplyControlRequest(Message);
    }
}

bool AiChatSession::IsRunning() const noexcept {
    return Impl->Running;
}

bool AiChatSession::IsBusy() const noexcept {
    return Impl->Running && Impl->PendingTurns > 0;
}

const std::vector<AiChatEntry>& AiChatSession::GetEntries() const noexcept {
    return Impl->Entries;
}

const std::string& AiChatSession::GetSessionId() const noexcept {
    return Impl->SessionId;
}

const std::string& AiChatSession::GetModel() const noexcept {
    return Impl->Model;
}

void AiChatSession::ClearEntries() noexcept {
    Impl->Entries.clear();
    Impl->StreamingEntry.reset();
    Impl->ToolNamesById.clear();
}

}  // namespace plana::agent

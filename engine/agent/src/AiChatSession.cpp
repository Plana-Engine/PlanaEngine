#include "plana/agent/AiChatSession.h"

#include <algorithm>
#include <deque>
#include <filesystem>
#include <format>
#include <fstream>
#include <nlohmann/json.hpp>
#include <optional>
#include <sstream>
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
// Agents log to stderr; the last lines are shown only when the agent exits.
constexpr std::size_t MaxStderrLines = 12;
// ACP version this client speaks.
constexpr i32 AcpProtocolVersion = 1;
// JSON-RPC error codes: the agent needs a login (ACP auth_required) / the method is not offered by this client.
constexpr i32 AuthRequiredErrorCode = -32000;
constexpr i32 MethodNotFoundErrorCode = -32601;
// Put before every line the chat adds to a message, so a replayed conversation can hide them again.
constexpr std::string_view ContextLinePrefix = "[Plana DevTools";

// Cuts Text to at most MaxCharacters bytes without splitting a UTF-8 sequence.
[[nodiscard]] std::string Shorten(std::string Text, std::size_t MaxCharacters = MaxDetailCharacters) {
    if (Text.size() <= MaxCharacters) {
        return Text;
    }
    std::size_t Cut = MaxCharacters;
    while (Cut > 0 && (static_cast<u8>(Text[Cut]) & 0xC0u) == 0x80u) {
        --Cut;
    }
    Text.resize(Cut);
    Text += " ...";
    return Text;
}

// `mcp__plana__entity_patch` -> `engine: entity_patch`; other titles stay as the agent wrote them.
[[nodiscard]] std::string DisplayToolTitle(std::string_view Title) {
    constexpr std::string_view EnginePrefix = "mcp__plana__";
    if (Title.starts_with(EnginePrefix)) {
        return std::format("engine: {}", Title.substr(EnginePrefix.size()));
    }
    constexpr std::string_view McpPrefix = "mcp__";
    if (Title.starts_with(McpPrefix)) {
        std::string Rest(Title.substr(McpPrefix.size()));
        const std::size_t Separator = Rest.find("__");
        if (Separator != std::string::npos) {
            Rest.replace(Separator, 2, ": ");
        }
        return Rest;
    }
    return std::string(Title);
}

[[nodiscard]] std::string StringField(const nlohmann::json& Object, const char* Key) {
    if (!Object.is_object()) {
        return {};
    }
    const auto Found = Object.find(Key);
    return (Found != Object.end() && Found->is_string()) ? Found->get<std::string>() : std::string{};
}

// Text of one ACP content block; non-text blocks become a short marker.
[[nodiscard]] std::string ContentBlockText(const nlohmann::json& Block) {
    const std::string Type = StringField(Block, "type");
    if (Type == "text") {
        return StringField(Block, "text");
    }
    if (Type == "resource_link" || Type == "resource") {
        return std::format("[{}]", StringField(Block, "uri").empty() ? Type : StringField(Block, "uri"));
    }
    return Type.empty() ? std::string{} : std::format("[{}]", Type);
}

// What a finished tool call returned: its content list (text, diffs, terminals), else its raw output.
[[nodiscard]] std::string ToolOutputText(const nlohmann::json& Update) {
    std::string Text;
    const auto Content = Update.find("content");
    if (Content != Update.end() && Content->is_array()) {
        for (const nlohmann::json& Item : *Content) {
            const std::string Type = StringField(Item, "type");
            std::string Part;
            if (Type == "content" && Item.contains("content")) {
                Part = ContentBlockText(Item["content"]);
            } else if (Type == "diff") {
                Part = std::format("edited {}", StringField(Item, "path"));
            } else if (!Type.empty()) {
                Part = std::format("[{}]", Type);
            }
            if (!Part.empty()) {
                Text += Text.empty() ? Part : "\n" + Part;
            }
        }
    }
    const auto RawOutput = Update.find("rawOutput");
    if (Text.empty() && RawOutput != Update.end() && !RawOutput->is_null()) {
        Text = RawOutput->is_string() ? RawOutput->get<std::string>() : core::ToCompactJsonText(*RawOutput);
    }
    return Text;
}

// A tool call's input shown to the person: the command or file it touches when it names one.
[[nodiscard]] std::string ToolInputText(const nlohmann::json& ToolCall) {
    const auto RawInput = ToolCall.find("rawInput");
    if (RawInput == ToolCall.end() || RawInput->is_null()) {
        return {};
    }
    for (const char* Key : {"command", "file_path", "path"}) {
        if (const std::string Value = StringField(*RawInput, Key); !Value.empty()) {
            return Value;
        }
    }
    return core::ToCompactJsonText(*RawInput);
}

[[nodiscard]] AiChatPermissionKind ParsePermissionKind(std::string_view Kind) {
    if (Kind == "allow_once") {
        return AiChatPermissionKind::AllowOnce;
    }
    if (Kind == "allow_always") {
        return AiChatPermissionKind::AllowAlways;
    }
    if (Kind == "reject_always") {
        return AiChatPermissionKind::RejectAlways;
    }
    return AiChatPermissionKind::RejectOnce;
}

// First command whose executable is found (bare names are searched on PATH); empty when none is.
[[nodiscard]] std::optional<platform::ProcessLaunchRequest> ResolveAgentCommand(const AiChatAgentConfig& Agent) {
    for (const std::vector<std::string>& Command : Agent.Commands) {
        if (Command.empty()) {
            continue;
        }
        std::string Executable = platform::FindExecutableOnPath(Command.front());
        if (!Executable.empty()) {
            return platform::ProcessLaunchRequest{
                .ExecutablePath = std::move(Executable),
                .Arguments = std::vector<std::string>(Command.begin() + 1, Command.end()),
            };
        }
    }
    return std::nullopt;
}

[[nodiscard]] std::vector<std::string> StringList(const nlohmann::json& Value) {
    std::vector<std::string> Out;
    if (Value.is_array()) {
        for (const nlohmann::json& Item : Value) {
            if (Item.is_string()) {
                Out.push_back(Item.get<std::string>());
            }
        }
    }
    return Out;
}

[[nodiscard]] std::optional<AiChatAgentConfig> ParseAgentEntry(const nlohmann::json& Entry, std::string& OutError) {
    AiChatAgentConfig Agent;
    Agent.Id = StringField(Entry, "id");
    Agent.DisplayName = StringField(Entry, "display_name");
    Agent.SetupHint = StringField(Entry, "setup_hint");
    if (Entry.is_object() && Entry.contains("commands") && Entry["commands"].is_array()) {
        for (const nlohmann::json& Command : Entry["commands"]) {
            std::vector<std::string> Parts = StringList(Command);
            if (!Parts.empty()) {
                Agent.Commands.push_back(std::move(Parts));
            }
        }
    }
    if (Entry.is_object() && Entry.contains("preferred_mode_ids")) {
        Agent.PreferredModeIds = StringList(Entry["preferred_mode_ids"]);
    }
    if (Agent.Id.empty() || Agent.Commands.empty()) {
        OutError = R"(every agent needs an "id" and at least one command in "commands")";
        return std::nullopt;
    }
    if (Agent.DisplayName.empty()) {
        Agent.DisplayName = Agent.Id;
    }
    return Agent;
}

}  // namespace

std::vector<AiChatAgentConfig> GetBuiltinAiChatAgents() {
    return {
        AiChatAgentConfig{
            .Id = "claude",
            .DisplayName = "Claude Code",
            .Commands = {{"claude-agent-acp"}, {"npx", "-y", "@agentclientprotocol/claude-agent-acp"}},
            // "Auto" (Claude decides permissions) when the account offers it, else accept file edits.
            .PreferredModeIds = {"auto", "acceptEdits"},
            .SetupHint =
                "Install Node.js and Claude Code (https://claude.com/claude-code), run 'claude' once to log in, then "
                "'npm install -g @agentclientprotocol/claude-agent-acp'.",
        },
        AiChatAgentConfig{
            .Id = "codex",
            .DisplayName = "Codex (ChatGPT)",
            .Commands = {{"codex-acp"}, {"npx", "-y", "@agentclientprotocol/codex-acp"}},
            .PreferredModeIds = {"auto"},
            .SetupHint =
                "Install Node.js and Codex ('npm install -g @openai/codex'), run 'codex login' to sign in with your "
                "ChatGPT account, then 'npm install -g @agentclientprotocol/codex-acp'.",
        },
        AiChatAgentConfig{
            .Id = "gemini",
            .DisplayName = "Gemini CLI",
            .Commands = {{"gemini", "--acp"}},
            .PreferredModeIds = {"autoEdit", "auto_edit"},
            .SetupHint = "Install Gemini CLI ('npm install -g @google/gemini-cli') and sign in by running 'gemini' "
                         "once. It needs "
                         "a paid Gemini API key (GEMINI_API_KEY) or a Gemini Code Assist Standard/Enterprise license.",
        },
    };
}

std::vector<AiChatAgentConfig> LoadAiChatAgents(std::string_view AgentsFilePath, std::string& OutError) {
    std::vector<AiChatAgentConfig> Agents = GetBuiltinAiChatAgents();
    std::ifstream Stream{std::filesystem::path(AgentsFilePath)};
    if (!Stream.is_open()) {
        return Agents;
    }
    std::stringstream Text;
    Text << Stream.rdbuf();
    const nlohmann::json Root = nlohmann::json::parse(Text.str(), nullptr, false);
    if (!Root.is_object() || !Root.contains("agents") || !Root["agents"].is_array()) {
        OutError = std::format("'{}' needs an \"agents\" array", AgentsFilePath);
        return Agents;
    }
    std::vector<AiChatAgentConfig> Parsed;
    for (const nlohmann::json& Entry : Root["agents"]) {
        std::optional<AiChatAgentConfig> Agent = ParseAgentEntry(Entry, OutError);
        if (!Agent.has_value()) {
            OutError = std::format("'{}': {}", AgentsFilePath, OutError);
            return Agents;
        }
        Parsed.push_back(std::move(Agent).value_or(AiChatAgentConfig{}));
    }
    for (AiChatAgentConfig& Agent : Parsed) {
        const auto Existing = std::ranges::find(Agents, Agent.Id, &AiChatAgentConfig::Id);
        if (Existing != Agents.end()) {
            *Existing = std::move(Agent);
        } else {
            Agents.push_back(std::move(Agent));
        }
    }
    return Agents;
}

AiChatMcpServer MakeEngineMcpServer(std::string_view PlanaExecutable, u16 Port) {
    return AiChatMcpServer{
        .Name = "plana",
        .Command = std::string(PlanaExecutable),
        .Arguments = {"--mcp", "--connect-port", std::to_string(Port)},
    };
}

std::string StripAiChatContextLines(std::string_view Text) {
    while (Text.starts_with(ContextLinePrefix)) {
        const std::size_t LineEnd = Text.find('\n');
        if (LineEnd == std::string_view::npos) {
            return {};
        }
        Text.remove_prefix(LineEnd + 1u);
        while (!Text.empty() && (Text.front() == '\n' || Text.front() == '\r')) {
            Text.remove_prefix(1);
        }
    }
    return std::string(Text);
}

struct AiChatSession::ImplState {
    // What a request this client sent is waiting for.
    enum class PendingKind : u8 { Initialize, Authenticate, NewSession, LoadSession, ResumeSession, Prompt, SetMode };
    struct PendingRequest {
        PendingKind Kind = PendingKind::Initialize;
        std::string ModeId;  // SetMode only
    };

    platform::ChildProcess Process;
    AiChatConfig Config;
    std::vector<AiChatEntry> Entries;
    std::string SessionId;
    std::string AgentTitle;
    std::vector<AiChatMode> Modes;
    std::string CurrentModeId;
    std::unordered_map<i64, PendingRequest> Pending;
    i64 NextRequestId = 1;
    // Agent capabilities from initialize.
    bool CanLoadSession = false;
    bool CanResumeSession = false;
    std::vector<std::string> LoginMethodIds;
    bool LoginTried = false;
    // The conversation is open and accepts prompts.
    bool Ready = false;
    // A new conversation (not continued): the first prompt carries Config.Instructions.
    bool InstructionsPending = false;
    // Prompts waiting for the agent: ACP runs one turn at a time.
    std::deque<nlohmann::json> PromptQueue;
    bool PromptInFlight = false;
    bool InterruptRequested = false;
    // Assistant entry receiving streamed text; reset when a tool call or another message starts.
    std::optional<std::size_t> StreamingEntry;
    // User entry receiving replayed chunks while session/load replays the conversation.
    std::optional<std::size_t> ReplayUserEntry;
    std::unordered_map<std::string, std::string> ToolTitles;
    std::unordered_set<std::string> FinishedTools;
    // Unanswered permission requests: entry index -> JSON-RPC id of the agent's request.
    std::unordered_map<std::size_t, nlohmann::json> PermissionRequestIds;
    std::deque<std::string> StderrTail;
    bool Running = false;

    void Push(AiChatEntryKind Kind, std::string Text, std::string Detail = {}, bool IsError = false) {
        Entries.push_back(
            AiChatEntry{
                .Kind = Kind,
                .Text = std::move(Text),
                .Detail = std::move(Detail),
                .IsError = IsError,
                .Choices = {},
                .Answered = false,
                .AnswerName = {}
            }
        );
    }

    [[nodiscard]] const std::string& AgentName() const noexcept {
        return Config.Agent.DisplayName;
    }

    void Write(const nlohmann::json& Message) {
        (void)Process.WriteLine(core::ToCompactJsonText(Message));
    }

    void SendRequest(const char* Method, nlohmann::json Params, PendingRequest Request) {
        const i64 Id = NextRequestId++;
        Pending[Id] = std::move(Request);
        Write({{"jsonrpc", "2.0"}, {"id", Id}, {"method", Method}, {"params", std::move(Params)}});
    }

    [[nodiscard]] nlohmann::json McpServersJson() const {
        nlohmann::json Servers = nlohmann::json::array();
        for (const AiChatMcpServer& Server : Config.McpServers) {
            Servers.push_back(
                {{"name", Server.Name},
                 {"command", Server.Command},
                 {"args", Server.Arguments},
                 {"env", nlohmann::json::array()}}
            );
        }
        return Servers;
    }

    [[nodiscard]] nlohmann::json SessionParams() const {
        return {{"cwd", Config.WorkingDirectory}, {"mcpServers", McpServersJson()}};
    }

    void OpenSession() {
        const std::string& Resume = Config.ResumeSessionId;
        if (!Resume.empty() && (CanLoadSession || CanResumeSession)) {
            nlohmann::json Params = SessionParams();
            Params["sessionId"] = Resume;
            SessionId = Resume;
            if (CanLoadSession) {
                SendRequest("session/load", std::move(Params), {.Kind = PendingKind::LoadSession, .ModeId = {}});
            } else {
                SendRequest("session/resume", std::move(Params), {.Kind = PendingKind::ResumeSession, .ModeId = {}});
            }
            return;
        }
        if (!Resume.empty()) {
            Push(
                AiChatEntryKind::Status,
                std::format("{} cannot continue a saved conversation; starting a new one", AgentName())
            );
        }
        StartNewSession();
    }

    void StartNewSession() {
        SessionId.clear();
        InstructionsPending = !Config.Instructions.empty();
        SendRequest("session/new", SessionParams(), {.Kind = PendingKind::NewSession, .ModeId = {}});
    }

    void ApplyModes(const nlohmann::json& Result) {
        const auto ModeState = Result.find("modes");
        if (ModeState == Result.end() || !ModeState->is_object()) {
            return;
        }
        Modes.clear();
        if (ModeState->contains("availableModes") && (*ModeState)["availableModes"].is_array()) {
            for (const nlohmann::json& Mode : (*ModeState)["availableModes"]) {
                Modes.push_back(AiChatMode{.Id = StringField(Mode, "id"), .Name = StringField(Mode, "name")});
            }
        }
        CurrentModeId = StringField(*ModeState, "currentModeId");
    }

    // The conversation is open: pick the preferred mode and send what waited for it.
    void BecomeReady(bool ChooseMode) {
        Ready = true;
        ReplayUserEntry.reset();
        StreamingEntry.reset();
        if (ChooseMode) {
            for (const std::string& Preferred : Config.Agent.PreferredModeIds) {
                if (Preferred == CurrentModeId) {
                    break;
                }
                if (std::ranges::find(Modes, Preferred, &AiChatMode::Id) != Modes.end()) {
                    SendSetMode(Preferred);
                    break;
                }
            }
        }
        SendNextPrompt();
    }

    void SendSetMode(const std::string& ModeId) {
        SendRequest(
            "session/set_mode",
            {{"sessionId", SessionId}, {"modeId", ModeId}},
            {.Kind = PendingKind::SetMode, .ModeId = ModeId}
        );
    }

    void SendNextPrompt() {
        if (!Ready || PromptInFlight || PromptQueue.empty()) {
            return;
        }
        nlohmann::json Prompt = std::move(PromptQueue.front());
        PromptQueue.pop_front();
        if (std::exchange(InstructionsPending, false)) {
            const std::string Text = std::format("{} instructions] {}\n\n", ContextLinePrefix, Config.Instructions);
            Prompt[0]["text"] = Text + Prompt[0]["text"].get<std::string>();
        }
        PromptInFlight = true;
        SendRequest(
            "session/prompt",
            {{"sessionId", SessionId}, {"prompt", std::move(Prompt)}},
            {.Kind = PendingKind::Prompt, .ModeId = {}}
        );
    }

    // The conversation could not be opened: explain, drop what waited, and stop the agent so the next message
    // starts it again.
    void FailOpening(const std::string& Message) {
        Push(AiChatEntryKind::Error, Message, {}, true);
        if (!Config.Agent.SetupHint.empty()) {
            Push(AiChatEntryKind::Status, Config.Agent.SetupHint);
        }
        if (!PromptQueue.empty()) {
            Push(AiChatEntryKind::Error, "The message was not sent", {}, true);
        }
        Shutdown();
    }

    void Shutdown() {
        CancelUnansweredPermissions(false);
        Process.Terminate();
        Running = false;
        Ready = false;
        PromptInFlight = false;
        PromptQueue.clear();
        Pending.clear();
        StreamingEntry.reset();
    }

    void ApplyInitializeResult(const nlohmann::json& Result) {
        const nlohmann::json Info = Result.value("agentInfo", nlohmann::json::object());
        const std::string Name =
            !StringField(Info, "title").empty() ? StringField(Info, "title") : StringField(Info, "name");
        AgentTitle = Name.empty() ? AgentName() : Name;
        if (!StringField(Info, "version").empty()) {
            AgentTitle += " " + StringField(Info, "version");
        }
        const nlohmann::json Capabilities = Result.value("agentCapabilities", nlohmann::json::object());
        CanLoadSession = Capabilities.value("loadSession", false);
        const nlohmann::json SessionCapabilities = Capabilities.value("sessionCapabilities", nlohmann::json::object());
        CanResumeSession = SessionCapabilities.is_object() && SessionCapabilities.contains("resume") &&
            !SessionCapabilities["resume"].is_null();
        LoginMethodIds.clear();
        if (Result.contains("authMethods") && Result["authMethods"].is_array()) {
            for (const nlohmann::json& Method : Result["authMethods"]) {
                // Terminal logins run as their own interactive process; the setup hint covers them.
                if (StringField(Method, "type").empty() || StringField(Method, "type") == "agent") {
                    LoginMethodIds.push_back(StringField(Method, "id"));
                }
            }
        }
        Push(AiChatEntryKind::Status, std::format("Connected to {}", AgentTitle));
        OpenSession();
    }

    void ApplyResponse(const nlohmann::json& Message) {
        const i64 Id = Message["id"].is_number_integer() ? Message["id"].get<i64>() : -1;
        const auto Found = Pending.find(Id);
        if (Found == Pending.end()) {
            return;
        }
        const PendingRequest Request = Found->second;
        Pending.erase(Found);
        const bool Failed = Message.contains("error");
        const nlohmann::json Error = Message.value("error", nlohmann::json::object());
        const std::string ErrorText = StringField(Error, "message");
        const i32 ErrorCode = Error.value("code", 0);
        const nlohmann::json Result = Message.value("result", nlohmann::json::object());
        switch (Request.Kind) {
            case PendingKind::Initialize:
                if (Failed) {
                    FailOpening(std::format("{} did not start: {}", AgentName(), ErrorText));
                } else {
                    ApplyInitializeResult(Result);
                }
                break;
            case PendingKind::Authenticate:
                if (Failed) {
                    FailOpening(std::format("{} login failed: {}", AgentName(), ErrorText));
                } else {
                    StartNewSession();
                }
                break;
            case PendingKind::NewSession:
                ApplyNewSessionResponse(Failed, ErrorCode, ErrorText, Result);
                break;
            case PendingKind::LoadSession:
            case PendingKind::ResumeSession:
                if (Failed) {
                    Push(
                        AiChatEntryKind::Status,
                        std::format("Could not continue the conversation ({}); starting a new one", ErrorText)
                    );
                    StartNewSession();
                } else {
                    ApplyModes(Result);
                    Push(AiChatEntryKind::Status, "Continuing the conversation");
                    BecomeReady(false);
                }
                break;
            case PendingKind::Prompt:
                ApplyPromptResponse(Failed, ErrorText, Result);
                break;
            case PendingKind::SetMode:
                if (Failed) {
                    Push(AiChatEntryKind::Error, std::format("Could not switch mode: {}", ErrorText), {}, true);
                } else {
                    CurrentModeId = Request.ModeId;
                }
                break;
        }
    }

    void ApplyNewSessionResponse(
        bool Failed,
        i32 ErrorCode,
        const std::string& ErrorText,
        const nlohmann::json& Result
    ) {
        if (Failed && ErrorCode == AuthRequiredErrorCode && !LoginTried && !LoginMethodIds.empty()) {
            LoginTried = true;
            SendRequest(
                "authenticate",
                {{"methodId", LoginMethodIds.front()}},
                {.Kind = PendingKind::Authenticate, .ModeId = {}}
            );
            return;
        }
        if (Failed) {
            FailOpening(std::format("{} could not open a conversation: {}", AgentName(), ErrorText));
            return;
        }
        SessionId = StringField(Result, "sessionId");
        ApplyModes(Result);
        BecomeReady(true);
    }

    void ApplyPromptResponse(bool Failed, const std::string& ErrorText, const nlohmann::json& Result) {
        PromptInFlight = false;
        StreamingEntry.reset();
        CancelUnansweredPermissions(false);
        const bool WasInterrupted = std::exchange(InterruptRequested, false);
        const std::string StopReason = StringField(Result, "stopReason");
        if (Failed) {
            Push(AiChatEntryKind::Error, ErrorText.empty() ? std::string("The turn failed") : ErrorText, {}, true);
        } else if (StopReason == "cancelled" || WasInterrupted) {
            Push(AiChatEntryKind::Status, "Stopped");
        } else if (!StopReason.empty() && StopReason != "end_turn") {
            Push(AiChatEntryKind::Error, std::format("The turn ended early: {}", StopReason), {}, true);
        }
        SendNextPrompt();
    }

    // Answers every open permission request with "cancelled" (the turn ended or was stopped).
    void CancelUnansweredPermissions(bool Reply) {
        for (auto& [EntryIndex, RequestId] : PermissionRequestIds) {
            if (EntryIndex < Entries.size()) {
                Entries[EntryIndex].Answered = true;
                Entries[EntryIndex].AnswerName = "Cancelled";
            }
            if (Reply && Running) {
                Write({{"jsonrpc", "2.0"}, {"id", RequestId}, {"result", {{"outcome", {{"outcome", "cancelled"}}}}}});
            }
        }
        PermissionRequestIds.clear();
    }

    void ApplyMessageChunk(const nlohmann::json& Update, bool FromUser) {
        const std::string Text = Update.contains("content") ? ContentBlockText(Update["content"]) : std::string{};
        if (FromUser) {
            // Only a continued conversation sends the person's own messages back (session/load replay).
            StreamingEntry.reset();
            const std::string Shown = StripAiChatContextLines(Text);
            if (ReplayUserEntry.has_value() && *ReplayUserEntry + 1u == Entries.size()) {
                Entries[*ReplayUserEntry].Text += Shown;
            } else if (!Shown.empty()) {
                Push(AiChatEntryKind::User, Shown);
                ReplayUserEntry = Entries.size() - 1u;
            }
            return;
        }
        ReplayUserEntry.reset();
        if (!StreamingEntry.has_value() || *StreamingEntry + 1u != Entries.size()) {
            Push(AiChatEntryKind::Assistant, {});
            StreamingEntry = Entries.size() - 1u;
        }
        Entries[*StreamingEntry].Text += Text;
    }

    void ApplyToolCall(const nlohmann::json& Update) {
        StreamingEntry.reset();
        ReplayUserEntry.reset();
        const std::string Id = StringField(Update, "toolCallId");
        const std::string Title = DisplayToolTitle(StringField(Update, "title"));
        ToolTitles[Id] = Title.empty() ? std::string("tool") : Title;
        Push(AiChatEntryKind::ToolCall, ToolTitles[Id], Shorten(ToolInputText(Update)));
        ApplyToolStatus(Id, Update);
    }

    void ApplyToolCallUpdate(const nlohmann::json& Update) {
        const std::string Id = StringField(Update, "toolCallId");
        if (const std::string Title = StringField(Update, "title"); !Title.empty()) {
            ToolTitles[Id] = DisplayToolTitle(Title);
        }
        ApplyToolStatus(Id, Update);
    }

    void ApplyToolStatus(const std::string& Id, const nlohmann::json& Update) {
        const std::string Status = StringField(Update, "status");
        if ((Status != "completed" && Status != "failed") || FinishedTools.contains(Id)) {
            return;
        }
        FinishedTools.insert(Id);
        StreamingEntry.reset();
        const auto Title = ToolTitles.find(Id);
        Push(
            AiChatEntryKind::ToolResult,
            Title != ToolTitles.end() ? Title->second : std::string("tool"),
            Shorten(ToolOutputText(Update)),
            Status == "failed"
        );
    }

    void ApplySessionUpdate(const nlohmann::json& Params) {
        const nlohmann::json Update = Params.value("update", nlohmann::json::object());
        const std::string Kind = StringField(Update, "sessionUpdate");
        if (Kind == "agent_message_chunk") {
            ApplyMessageChunk(Update, false);
        } else if (Kind == "user_message_chunk") {
            ApplyMessageChunk(Update, true);
        } else if (Kind == "tool_call") {
            ApplyToolCall(Update);
        } else if (Kind == "tool_call_update") {
            ApplyToolCallUpdate(Update);
        } else if (Kind == "current_mode_update") {
            CurrentModeId = StringField(Update, "currentModeId");
        }
    }

    void ApplyPermissionRequest(const nlohmann::json& RequestId, const nlohmann::json& Params) {
        StreamingEntry.reset();
        const nlohmann::json ToolCall = Params.value("toolCall", nlohmann::json::object());
        const std::string Id = StringField(ToolCall, "toolCallId");
        std::string Title = DisplayToolTitle(StringField(ToolCall, "title"));
        if (Title.empty()) {
            const auto Known = ToolTitles.find(Id);
            Title = Known != ToolTitles.end() ? Known->second : std::string("a tool");
        }
        Push(AiChatEntryKind::PermissionRequest, Title, Shorten(ToolInputText(ToolCall)));
        AiChatEntry& Entry = Entries.back();
        if (Params.contains("options") && Params["options"].is_array()) {
            for (const nlohmann::json& Option : Params["options"]) {
                Entry.Choices.push_back(
                    AiChatPermissionChoice{
                        .Id = StringField(Option, "optionId"),
                        .Name = StringField(Option, "name"),
                        .Kind = ParsePermissionKind(StringField(Option, "kind")),
                    }
                );
            }
        }
        PermissionRequestIds[Entries.size() - 1u] = RequestId;
    }

    void ApplyAgentRequest(const nlohmann::json& Message) {
        const std::string Method = StringField(Message, "method");
        const nlohmann::json Params = Message.value("params", nlohmann::json::object());
        if (Method == "session/request_permission") {
            ApplyPermissionRequest(Message["id"], Params);
            return;
        }
        // File and terminal access stay inside the agent: this client advertises neither capability.
        Write(
            {{"jsonrpc", "2.0"},
             {"id", Message["id"]},
             {"error", {{"code", MethodNotFoundErrorCode}, {"message", std::format("{} is not supported", Method)}}}}
        );
    }
};

AiChatSession::AiChatSession()
    : Impl(std::make_unique<ImplState>()) {}

AiChatSession::~AiChatSession() {
    // The agent keeps the conversation; killing the process is all that is left to do.
    if (Impl) {
        Impl->Process.Terminate();
    }
}

bool AiChatSession::Start(const AiChatConfig& Config, std::string& OutError) {
    if (Impl->Running) {
        return true;
    }
    Impl->Config = Config;
    const std::optional<platform::ProcessLaunchRequest> Command = ResolveAgentCommand(Config.Agent);
    if (!Command.has_value()) {
        OutError = std::format("{} was not found. {}", Config.Agent.DisplayName, Config.Agent.SetupHint);
        Impl->Push(AiChatEntryKind::Error, OutError, {}, true);
        return false;
    }
    if (!Impl->Process.Start(*Command, Config.WorkingDirectory, OutError)) {
        Impl->Push(AiChatEntryKind::Error, OutError, {}, true);
        return false;
    }
    Impl->Running = true;
    Impl->Ready = false;
    Impl->PromptInFlight = false;
    Impl->InterruptRequested = false;
    Impl->LoginTried = false;
    Impl->InstructionsPending = false;
    Impl->Pending.clear();
    Impl->StderrTail.clear();
    Impl->StreamingEntry.reset();
    Impl->ReplayUserEntry.reset();
    Impl->SessionId.clear();
    Impl->AgentTitle.clear();
    Impl->Modes.clear();
    Impl->CurrentModeId.clear();
    Impl->Push(
        AiChatEntryKind::Status,
        std::format(
            "Starting {}{}",
            Config.Agent.DisplayName,
            Config.ResumeSessionId.empty() ? "" : " to continue the conversation"
        )
    );
    Impl->SendRequest(
        "initialize",
        {{"protocolVersion", AcpProtocolVersion},
         {"clientCapabilities", {{"fs", {{"readTextFile", false}, {"writeTextFile", false}}}, {"terminal", false}}},
         {"clientInfo", {{"name", "plana-devtools"}, {"title", "Plana Engine DevTools"}, {"version", "1"}}}},
        {.Kind = ImplState::PendingKind::Initialize, .ModeId = {}}
    );
    return true;
}

void AiChatSession::Stop() {
    if (Impl) {
        Impl->Shutdown();
    }
}

bool AiChatSession::Send(std::string_view UserText, std::string_view ContextHeader) {
    if (!Impl->Running) {
        return false;
    }
    std::string Text = ContextHeader.empty() ? std::string(UserText) : std::format("{}\n\n{}", ContextHeader, UserText);
    Impl->PromptQueue.push_back(nlohmann::json::array({{{"type", "text"}, {"text", std::move(Text)}}}));
    Impl->Push(AiChatEntryKind::User, std::string(UserText));
    Impl->ReplayUserEntry.reset();
    Impl->SendNextPrompt();
    return true;
}

bool AiChatSession::SendEngineNotice(std::string_view NoticeText, std::string_view ContextHeader) {
    if (!Impl->Running) {
        return false;
    }
    std::string Text =
        ContextHeader.empty() ? std::string(NoticeText) : std::format("{}\n\n{}", ContextHeader, NoticeText);
    Impl->PromptQueue.push_back(nlohmann::json::array({{{"type", "text"}, {"text", std::move(Text)}}}));
    const std::size_t LineEnd = NoticeText.find('\n');
    Impl->Push(AiChatEntryKind::Status, std::format("Engine: {}", NoticeText.substr(0, LineEnd)));
    Impl->SendNextPrompt();
    return true;
}

void AiChatSession::AddNote(AiChatEntryKind Kind, std::string Text) {
    Impl->Push(Kind, std::move(Text), {}, Kind == AiChatEntryKind::Error);
}

void AiChatSession::Interrupt() {
    if (!Impl->Running || (!Impl->PromptInFlight && Impl->PromptQueue.empty())) {
        return;
    }
    Impl->PromptQueue.clear();
    if (!Impl->PromptInFlight) {
        Impl->Push(AiChatEntryKind::Status, "Stopped");
        return;
    }
    Impl->CancelUnansweredPermissions(true);
    Impl->Write({{"jsonrpc", "2.0"}, {"method", "session/cancel"}, {"params", {{"sessionId", Impl->SessionId}}}});
    Impl->InterruptRequested = true;
    Impl->Push(AiChatEntryKind::Status, "Stopping...");
}

void AiChatSession::AnswerPermission(std::size_t EntryIndex, std::string_view OptionId) {
    const auto Found = Impl->PermissionRequestIds.find(EntryIndex);
    if (Found == Impl->PermissionRequestIds.end() || EntryIndex >= Impl->Entries.size()) {
        return;
    }
    AiChatEntry& Entry = Impl->Entries[EntryIndex];
    const auto Option = std::ranges::find(Entry.Choices, OptionId, &AiChatPermissionChoice::Id);
    if (Option == Entry.Choices.end()) {
        return;
    }
    Entry.Answered = true;
    Entry.AnswerName = Option->Name;
    const nlohmann::json RequestId = Found->second;
    Impl->PermissionRequestIds.erase(Found);
    if (Impl->Running) {
        Impl->Write(
            {{"jsonrpc", "2.0"},
             {"id", RequestId},
             {"result", {{"outcome", {{"outcome", "selected"}, {"optionId", std::string(OptionId)}}}}}}
        );
    }
}

bool AiChatSession::IsWaitingForPermission() const noexcept {
    return !Impl->PermissionRequestIds.empty();
}

void AiChatSession::SetMode(std::string_view ModeId) {
    if (!Impl->Running || !Impl->Ready || ModeId == Impl->CurrentModeId ||
        std::ranges::find(Impl->Modes, ModeId, &AiChatMode::Id) == Impl->Modes.end()) {
        return;
    }
    Impl->SendSetMode(std::string(ModeId));
}

u32 AiChatSession::Poll() {
    if (!Impl->Running) {
        return 0;
    }
    u32 Handled = 0;
    for (const std::string& Line : Impl->Process.TakeOutputLines()) {
        ApplyOutputLine(Line);
        ++Handled;
        if (!Impl->Running) {
            return Handled;  // the conversation could not be opened and the agent was stopped
        }
    }
    for (std::string& Line : Impl->Process.TakeErrorLines()) {
        if (!Line.empty()) {
            Impl->StderrTail.push_back(std::move(Line));
            if (Impl->StderrTail.size() > MaxStderrLines) {
                Impl->StderrTail.pop_front();
            }
        }
    }
    if (const std::optional<i32> ExitCode = Impl->Process.GetExitCode(); ExitCode.has_value()) {
        for (const std::string& Line : Impl->Process.TakeOutputLines()) {
            ApplyOutputLine(Line);
            ++Handled;
        }
        Impl->Shutdown();
        Impl->Push(
            AiChatEntryKind::Status,
            std::format("{} exited (code {}). Send a message to start it again.", Impl->AgentName(), *ExitCode)
        );
        if (!Impl->StderrTail.empty()) {
            std::string Tail;
            for (const std::string& Line : Impl->StderrTail) {
                Tail += Tail.empty() ? Line : "\n" + Line;
            }
            Impl->Push(AiChatEntryKind::Error, "Agent output before it exited", Tail, true);
            Impl->StderrTail.clear();
        }
    }
    return Handled;
}

void AiChatSession::ApplyOutputLine(std::string_view Line) {
    if (Line.empty()) {
        return;
    }
    const nlohmann::json Message = nlohmann::json::parse(Line, nullptr, false);
    if (!Message.is_object()) {
        Impl->StderrTail.emplace_back(Line);
        if (Impl->StderrTail.size() > MaxStderrLines) {
            Impl->StderrTail.pop_front();
        }
        return;
    }
    const bool HasId = Message.contains("id") && !Message["id"].is_null();
    if (Message.contains("method")) {
        if (HasId) {
            Impl->ApplyAgentRequest(Message);
        } else if (StringField(Message, "method") == "session/update") {
            Impl->ApplySessionUpdate(Message.value("params", nlohmann::json::object()));
        }
    } else if (HasId) {
        Impl->ApplyResponse(Message);
    }
}

bool AiChatSession::IsRunning() const noexcept {
    return Impl->Running;
}

bool AiChatSession::IsBusy() const noexcept {
    return Impl->Running && (Impl->PromptInFlight || !Impl->PromptQueue.empty());
}

const std::vector<AiChatEntry>& AiChatSession::GetEntries() const noexcept {
    return Impl->Entries;
}

const std::string& AiChatSession::GetSessionId() const noexcept {
    return Impl->SessionId;
}

const std::string& AiChatSession::GetAgentTitle() const noexcept {
    return Impl->AgentTitle;
}

const std::vector<AiChatMode>& AiChatSession::GetModes() const noexcept {
    return Impl->Modes;
}

const std::string& AiChatSession::GetCurrentModeId() const noexcept {
    return Impl->CurrentModeId;
}

void AiChatSession::ClearEntries() noexcept {
    Impl->Entries.clear();
    Impl->StreamingEntry.reset();
    Impl->ReplayUserEntry.reset();
    Impl->ToolTitles.clear();
    Impl->FinishedTools.clear();
    Impl->PermissionRequestIds.clear();
}

}  // namespace plana::agent

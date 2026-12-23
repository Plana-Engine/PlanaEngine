#include "plana/agent/AiChatSession.h"

#include <algorithm>
#include <deque>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/platform/ChildProcess.h"
#include "plana/platform/Process.h"

namespace plana::agent {

namespace {

constexpr std::size_t MaxDetailCharacters = 600;
constexpr std::size_t MaxStderrLines = 12;
constexpr i32 AcpProtocolVersion = 1;
constexpr i32 AuthRequiredErrorCode = -32000;
constexpr i32 MethodNotFoundErrorCode = -32601;
constexpr std::string_view ContextLinePrefix = "[Plana Editor";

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

[[nodiscard]] std::string StringField(const core::Json& Object, const char* Key) {
    if (!Object.IsObject()) {
        return {};
    }
    const auto Found = Object.Find(Key);
    return (Found != nullptr && Found->IsString()) ? *Found->AsString() : std::string{};
}

[[nodiscard]] std::string ContentBlockText(const core::Json& Block) {
    const std::string Type = StringField(Block, "type");
    if (Type == "text") {
        return StringField(Block, "text");
    }
    if (Type == "resource_link" || Type == "resource") {
        return std::format("[{}]", StringField(Block, "uri").empty() ? Type : StringField(Block, "uri"));
    }
    return Type.empty() ? std::string{} : std::format("[{}]", Type);
}

[[nodiscard]] std::string ToolOutputText(const core::Json& Update) {
    std::string Text;
    const auto Content = Update.Find("content");
    if (Content != nullptr && Content->IsArray()) {
        for (const core::Json& Item : Content->Elements()) {
            const std::string Type = StringField(Item, "type");
            std::string Part;
            if (Type == "content" && Item.Contains("content")) {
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
    const auto RawOutput = Update.Find("rawOutput");
    if (Text.empty() && RawOutput != nullptr && !RawOutput->IsNull()) {
        Text = RawOutput->IsString() ? *RawOutput->AsString() : core::ToCompactJsonText(*RawOutput);
    }
    return Text;
}

[[nodiscard]] std::string ToolInputText(const core::Json& ToolCall) {
    const auto RawInput = ToolCall.Find("rawInput");
    if (RawInput == nullptr || RawInput->IsNull()) {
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

[[nodiscard]] std::vector<std::string> StringList(const core::Json& Value) {
    std::vector<std::string> Out;
    if (Value.IsArray()) {
        for (const core::Json& Item : Value.Elements()) {
            if (Item.IsString()) {
                Out.push_back(*Item.AsString());
            }
        }
    }
    return Out;
}

[[nodiscard]] core::Result<AiChatAgentConfig> ParseAgentEntry(const core::Json& Entry) {
    AiChatAgentConfig Agent;
    Agent.Id = StringField(Entry, "id");
    Agent.DisplayName = StringField(Entry, "display_name");
    Agent.SetupHint = StringField(Entry, "setup_hint");
    if (Entry.IsObject() && Entry.Contains("commands") && Entry["commands"].IsArray()) {
        for (const core::Json& Command : Entry["commands"].Elements()) {
            std::vector<std::string> Parts = StringList(Command);
            if (!Parts.empty()) {
                Agent.Commands.push_back(std::move(Parts));
            }
        }
    }
    if (Entry.IsObject() && Entry.Contains("preferred_mode_ids")) {
        Agent.PreferredModeIds = StringList(Entry["preferred_mode_ids"]);
    }
    if (Agent.Id.empty() || Agent.Commands.empty()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            R"(every agent needs an "id" and at least one command in "commands")"
        );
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

core::Result<std::vector<AiChatAgentConfig>> LoadAiChatAgents(std::string_view AgentsFilePath) {
    std::vector<AiChatAgentConfig> Agents = GetBuiltinAiChatAgents();
    std::ifstream Stream{std::filesystem::path(AgentsFilePath)};
    if (!Stream.is_open()) {
        return Agents;
    }
    std::stringstream Text;
    Text << Stream.rdbuf();
    const core::Result<core::Json> ParsedText = core::Json::Parse(Text.str());
    if (!ParsedText) {
        return core::Fail(ParsedText.error().WithContext(std::format("'{}' is not valid JSON", AgentsFilePath)));
    }
    const core::Json& Root = *ParsedText;
    if (!Root.IsObject() || !Root.Contains("agents") || !Root["agents"].IsArray()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("'{}' needs an \"agents\" array", AgentsFilePath));
    }
    std::vector<AiChatAgentConfig> Parsed;
    for (const core::Json& Entry : Root["agents"].Elements()) {
        core::Result<AiChatAgentConfig> Agent = ParseAgentEntry(Entry);
        if (!Agent) {
            return core::Fail(std::move(Agent).error().WithContext(std::format("'{}'", AgentsFilePath)));
        }
        Parsed.push_back(*std::move(Agent));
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

AiChatMcpServer MakeEngineMcpServer(
    std::string_view Python,
    std::string_view RelayScript,
    u16 Port,
    std::string_view AuthToken
) {
    return AiChatMcpServer{
        .Name = "plana",
        .Command = std::string(Python),
        .Arguments = {"-B", std::string(RelayScript), "--port", std::to_string(Port)},
        .Environment = {{.Name = "PLANA_AGENT_TOKEN", .Value = std::string(AuthToken)}},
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
    enum class PendingKind : u8 { Initialize, Authenticate, NewSession, LoadSession, ResumeSession, Prompt, SetMode };
    struct PendingRequest {
        PendingKind Kind = PendingKind::Initialize;
        std::string ModeId;
    };

    platform::ChildProcess Process;
    AiChatConfig Config;
    std::vector<AiChatEntry> Entries;
    u64 EntriesRevision = 0;
    std::string SessionId;
    std::string AgentTitle;
    std::vector<AiChatMode> Modes;
    std::string CurrentModeId;
    std::unordered_map<i64, PendingRequest> Pending;
    i64 NextRequestId = 1;
    bool CanLoadSession = false;
    bool CanResumeSession = false;
    bool TakesSystemPrompt = false;
    std::vector<std::string> LoginMethodIds;
    bool LoginTried = false;
    bool ResumesShownConversation = false;
    bool Ready = false;
    bool InstructionsPending = false;
    struct QueuedTurn {
        core::Json Prompt;
        std::string PersonText;
    };
    std::deque<QueuedTurn> PromptQueue;
    bool PromptInFlight = false;
    bool HoldQueuedTurns = false;
    bool InterruptRequested = false;
    std::optional<std::size_t> StreamingEntry;
    std::optional<std::size_t> ReplayUserEntry;
    std::optional<AiChatContextUse> ContextUse;
    std::size_t TurnFirstEntry = 0;
    u32 LastFoldedTurn = 0;
    std::unordered_map<std::string, std::string> ToolTitles;
    std::unordered_set<std::string> FinishedTools;
    std::unordered_map<std::size_t, core::Json> PermissionRequestIds;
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
                .AnswerName = {},
                .StepOfTurn = 0
            }
        );
        ++EntriesRevision;
    }

    [[nodiscard]] const std::string& AgentName() const noexcept {
        return Config.Agent.DisplayName;
    }

    void Write(const core::Json& Message) {
        if (!Process.WriteLine(core::ToCompactJsonText(Message))) {
            PLANA_LOG_WARN("{} did not take a message: its process has ended", AgentName());
        }
    }

    void SendRequest(const char* Method, core::Json Params, PendingRequest Request) {
        const i64 Id = NextRequestId++;
        Pending[Id] = std::move(Request);
        Write({{"jsonrpc", "2.0"}, {"id", Id}, {"method", Method}, {"params", std::move(Params)}});
    }

    [[nodiscard]] core::Json McpServersJson() const {
        core::Json Servers = core::Json::MakeArray();
        for (const AiChatMcpServer& Server : Config.McpServers) {
            core::Json Environment = core::Json::MakeArray();
            for (const AiChatEnvironmentVariable& Variable : Server.Environment) {
                Environment.PushBack({{"name", Variable.Name}, {"value", Variable.Value}});
            }
            Servers.PushBack(
                {{"name", Server.Name},
                 {"command", Server.Command},
                 {"args", Server.Arguments},
                 {"env", std::move(Environment)}}
            );
        }
        return Servers;
    }

    [[nodiscard]] core::Json SessionParams() const {
        core::Json Params{{"cwd", Config.WorkingDirectory}, {"mcpServers", McpServersJson()}};
        if (TakesSystemPrompt && !Config.Instructions.empty()) {
            Params["systemPrompt"] = {
                {"mode", "append"},
                {"content", core::Json::MakeArray({{{"type", "text"}, {"text", Config.Instructions}}})}
            };
        }
        return Params;
    }

    // Marks what the turn's last answer makes unneeded to read.
    void FoldFinishedTurn() {
        const std::size_t First = std::exchange(TurnFirstEntry, Entries.size());
        std::size_t Answer = Entries.size();
        for (std::size_t Index = First; Index < Entries.size(); ++Index) {
            if (Entries[Index].Kind == AiChatEntryKind::Assistant) {
                Answer = Index;
            }
        }
        const u32 Turn = LastFoldedTurn + 1u;
        for (std::size_t Index = First; Index < Entries.size(); ++Index) {
            const AiChatEntryKind Kind = Entries[Index].Kind;
            const bool Step = Kind == AiChatEntryKind::ToolCall || Kind == AiChatEntryKind::ToolResult ||
                (Kind == AiChatEntryKind::Assistant && Index != Answer);
            if (Step) {
                Entries[Index].StepOfTurn = Turn;
                LastFoldedTurn = Turn;
            }
        }
        if (LastFoldedTurn == Turn) {
            ++EntriesRevision;
        }
    }

    void OpenSession() {
        const std::string& Resume = Config.ResumeSessionId;
        if (!Resume.empty() && (CanLoadSession || CanResumeSession)) {
            core::Json Params = SessionParams();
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
        InstructionsPending = !TakesSystemPrompt && !Config.Instructions.empty();
        ContextUse.reset();
        SendRequest("session/new", SessionParams(), {.Kind = PendingKind::NewSession, .ModeId = {}});
    }

    void ApplyModes(const core::Json& Result) {
        const auto ModeState = Result.Find("modes");
        if (ModeState == nullptr || !ModeState->IsObject()) {
            return;
        }
        Modes.clear();
        if (ModeState->Contains("availableModes") && (*ModeState)["availableModes"].IsArray()) {
            for (const core::Json& Mode : ((*ModeState)["availableModes"]).Elements()) {
                Modes.push_back(AiChatMode{.Id = StringField(Mode, "id"), .Name = StringField(Mode, "name")});
            }
        }
        CurrentModeId = StringField(*ModeState, "currentModeId");
    }

    void BecomeReady(bool ChooseMode) {
        Ready = true;
        FoldFinishedTurn();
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
        if (!Ready || PromptInFlight || HoldQueuedTurns || PromptQueue.empty()) {
            return;
        }
        FoldFinishedTurn();
        core::Json Prompt = std::move(PromptQueue.front().Prompt);
        PromptQueue.pop_front();
        if (std::exchange(InstructionsPending, false)) {
            const std::string Text = std::format("{} instructions] {}\n\n", ContextLinePrefix, Config.Instructions);
            Prompt[0]["text"] = Text + *Prompt[0]["text"].AsString();
        }
        PromptInFlight = true;
        SendRequest(
            "session/prompt",
            {{"sessionId", SessionId}, {"prompt", std::move(Prompt)}},
            {.Kind = PendingKind::Prompt, .ModeId = {}}
        );
    }

    [[nodiscard]] bool IsReplayingShownConversation() const {
        return ResumesShownConversation && !Ready;
    }

    void FailOpening(const std::string& Message) {
        Push(AiChatEntryKind::Error, Message, {}, true);
        if (!Config.Agent.SetupHint.empty()) {
            Push(AiChatEntryKind::Status, Config.Agent.SetupHint);
        }
        ReportUnsentMessages();
        Shutdown();
    }

    void ReportUnsentMessages() {
        if (!PromptQueue.empty()) {
            Push(AiChatEntryKind::Error, "The message was not sent", {}, true);
        }
    }

    void Shutdown() {
        CancelUnansweredPermissions(false);
        FoldFinishedTurn();
        Process.Terminate();
        Running = false;
        Ready = false;
        PromptInFlight = false;
        PromptQueue.clear();
        Pending.clear();
        StreamingEntry.reset();
    }

    void ApplyInitializeResult(const core::Json& Result) {
        const core::Json& Info = Result["agentInfo"];
        const std::string Name =
            !StringField(Info, "title").empty() ? StringField(Info, "title") : StringField(Info, "name");
        AgentTitle = Name.empty() ? AgentName() : Name;
        if (!StringField(Info, "version").empty()) {
            AgentTitle += " " + StringField(Info, "version");
        }
        const core::Json& Capabilities = Result["agentCapabilities"];
        CanLoadSession = Capabilities["loadSession"].AsBool().value_or(false);
        const core::Json& SessionCapabilities = Capabilities["sessionCapabilities"];
        CanResumeSession = SessionCapabilities.IsObject() && SessionCapabilities.Contains("resume") &&
            !SessionCapabilities["resume"].IsNull();
        TakesSystemPrompt = SessionCapabilities.IsObject() && SessionCapabilities["systemPrompt"].IsObject();
        LoginMethodIds.clear();
        if (Result.Contains("authMethods") && Result["authMethods"].IsArray()) {
            for (const core::Json& Method : Result["authMethods"].Elements()) {
                if (StringField(Method, "type").empty() || StringField(Method, "type") == "agent") {
                    LoginMethodIds.push_back(StringField(Method, "id"));
                }
            }
        }
        Push(AiChatEntryKind::Status, std::format("Connected to {}", AgentTitle));
        OpenSession();
    }

    void ApplyResponse(const core::Json& Message) {
        const i64 Id = Message["id"].IsInteger() ? Message["id"].AsI64().value_or(0) : -1;
        const auto Found = Pending.find(Id);
        if (Found == Pending.end()) {
            return;
        }
        const PendingRequest Request = Found->second;
        Pending.erase(Found);
        const bool Failed = Message.Contains("error");
        const core::Json& Error = Message["error"];
        const std::string ErrorText = StringField(Error, "message");
        const i32 ErrorCode = Error["code"].AsI32().value_or(0);
        const core::Json& Result = Message["result"];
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

    void ApplyNewSessionResponse(bool Failed, i32 ErrorCode, const std::string& ErrorText, const core::Json& Result) {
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

    void ApplyPromptResponse(bool Failed, const std::string& ErrorText, const core::Json& Result) {
        PromptInFlight = false;
        StreamingEntry.reset();
        CancelUnansweredPermissions(false);
        FoldFinishedTurn();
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

    void CancelUnansweredPermissions(bool Reply) {
        bool Changed = false;
        for (auto& [EntryIndex, RequestId] : PermissionRequestIds) {
            if (EntryIndex < Entries.size()) {
                Entries[EntryIndex].Answered = true;
                Entries[EntryIndex].AnswerName = "Cancelled";
                Changed = true;
            }
            if (Reply && Running) {
                Write({{"jsonrpc", "2.0"}, {"id", RequestId}, {"result", {{"outcome", {{"outcome", "cancelled"}}}}}});
            }
        }
        if (Changed) {
            ++EntriesRevision;
        }
        PermissionRequestIds.clear();
    }

    void ApplyMessageChunk(const core::Json& Update, bool FromUser) {
        const std::string Text = Update.Contains("content") ? ContentBlockText(Update["content"]) : std::string{};
        if (FromUser) {
            StreamingEntry.reset();
            const std::string Shown = StripAiChatContextLines(Text);
            if (ReplayUserEntry.has_value() && *ReplayUserEntry + 1u == Entries.size()) {
                if (!Shown.empty()) {
                    Entries[*ReplayUserEntry].Text += Shown;
                    ++EntriesRevision;
                }
            } else if (!Shown.empty()) {
                if (!PromptInFlight) {
                    FoldFinishedTurn();
                }
                Push(AiChatEntryKind::User, Shown);
                ReplayUserEntry = Entries.size() - 1u;
            }
            return;
        }
        ReplayUserEntry.reset();
        if (!StreamingEntry.has_value()) {
            Push(AiChatEntryKind::Assistant, {});
            StreamingEntry = Entries.size() - 1u;
        }
        if (!Text.empty()) {
            Entries[*StreamingEntry].Text += Text;
            ++EntriesRevision;
        }
    }

    void ApplyToolCall(const core::Json& Update) {
        StreamingEntry.reset();
        ReplayUserEntry.reset();
        const std::string Id = StringField(Update, "toolCallId");
        const std::string Title = DisplayToolTitle(StringField(Update, "title"));
        ToolTitles[Id] = Title.empty() ? std::string("tool") : Title;
        Push(AiChatEntryKind::ToolCall, ToolTitles[Id], Shorten(ToolInputText(Update)));
        ApplyToolStatus(Id, Update);
    }

    void ApplyToolCallUpdate(const core::Json& Update) {
        const std::string Id = StringField(Update, "toolCallId");
        if (const std::string Title = StringField(Update, "title"); !Title.empty()) {
            ToolTitles[Id] = DisplayToolTitle(Title);
        }
        ApplyToolStatus(Id, Update);
    }

    void ApplyToolStatus(const std::string& Id, const core::Json& Update) {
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

    void ApplySessionUpdate(const core::Json& Params) {
        const core::Json& Update = Params["update"];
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
        } else if (Kind == "usage_update") {
            const AiChatContextUse Use{
                .UsedTokens = Update["used"].AsU64().value_or(0),
                .WindowTokens = Update["size"].AsU64().value_or(0),
            };
            ContextUse = Use.WindowTokens > 0u ? std::optional(Use) : std::nullopt;
        }
    }

    void ApplyPermissionRequest(const core::Json& RequestId, const core::Json& Params) {
        StreamingEntry.reset();
        const core::Json& ToolCall = Params["toolCall"];
        const std::string Id = StringField(ToolCall, "toolCallId");
        std::string Title = DisplayToolTitle(StringField(ToolCall, "title"));
        if (Title.empty()) {
            const auto Known = ToolTitles.find(Id);
            Title = Known != ToolTitles.end() ? Known->second : std::string("a tool");
        }
        Push(AiChatEntryKind::PermissionRequest, Title, Shorten(ToolInputText(ToolCall)));
        AiChatEntry& Entry = Entries.back();
        if (Params.Contains("options") && Params["options"].IsArray()) {
            for (const core::Json& Option : Params["options"].Elements()) {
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

    void ApplyAgentRequest(const core::Json& Message) {
        const std::string Method = StringField(Message, "method");
        const core::Json& Params = Message["params"];
        if (Method == "session/request_permission") {
            ApplyPermissionRequest(Message["id"], Params);
            return;
        }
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
    if (Impl) {
        Impl->Process.Terminate();
    }
}

core::Result<void> AiChatSession::Start(const AiChatConfig& Config) {
    if (Impl->Running) {
        return {};
    }
    Impl->Config = Config;
    const std::optional<platform::ProcessLaunchRequest> Command = ResolveAgentCommand(Config.Agent);
    if (!Command.has_value()) {
        std::string Message = std::format("{} was not found. {}", Config.Agent.DisplayName, Config.Agent.SetupHint);
        Impl->Push(AiChatEntryKind::Error, Message, {}, true);
        return core::Fail(core::ErrorCode::NotFound, std::move(Message));
    }
    if (core::Result<void> Started = Impl->Process.Start(*Command, Config.WorkingDirectory); !Started) {
        Impl->Push(AiChatEntryKind::Error, Started.error().Message, {}, true);
        return Started;
    }
    Impl->ResumesShownConversation =
        !Impl->Entries.empty() && !Config.ResumeSessionId.empty() && Impl->SessionId == Config.ResumeSessionId;
    Impl->Running = true;
    Impl->Ready = false;
    Impl->PromptInFlight = false;
    Impl->HoldQueuedTurns = false;
    Impl->InterruptRequested = false;
    Impl->LoginTried = false;
    Impl->InstructionsPending = false;
    Impl->TakesSystemPrompt = false;
    Impl->ContextUse.reset();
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
         {"clientInfo", {{"name", "plana-editor"}, {"title", "Plana Engine Editor"}, {"version", "1"}}}},
        {.Kind = ImplState::PendingKind::Initialize, .ModeId = {}}
    );
    return {};
}

void AiChatSession::Stop() {
    if (Impl) {
        Impl->Shutdown();
    }
}

void AiChatSession::Send(std::string_view UserText, std::string_view ContextHeader) {
    if (!Impl->Running) {
        AddNote(AiChatEntryKind::Error, "Not sent: the AI is not running");
        return;
    }
    std::string Text = ContextHeader.empty() ? std::string(UserText) : std::format("{}\n\n{}", ContextHeader, UserText);
    Impl->PromptQueue.push_back({
        .Prompt = core::Json::MakeArray({{{"type", "text"}, {"text", std::move(Text)}}}),
        .PersonText = std::string(UserText),
    });
    Impl->Push(AiChatEntryKind::User, std::string(UserText));
    Impl->ReplayUserEntry.reset();
    Impl->SendNextPrompt();
}

void AiChatSession::SendEngineNotice(
    std::string_view NoticeText,
    std::string_view ContextHeader,
    AiChatNoticeOrder Order
) {
    if (!Impl->Running) {
        AddNote(AiChatEntryKind::Error, "Not sent: the AI is not running");
        return;
    }
    std::string Text =
        ContextHeader.empty() ? std::string(NoticeText) : std::format("{}\n\n{}", ContextHeader, NoticeText);
    Impl->PromptQueue.insert(
        Order == AiChatNoticeOrder::BeforeWaitingMessages ? Impl->PromptQueue.begin() : Impl->PromptQueue.end(),
        {.Prompt = core::Json::MakeArray({{{"type", "text"}, {"text", std::move(Text)}}})}
    );
    const std::size_t LineEnd = NoticeText.find('\n');
    Impl->Push(AiChatEntryKind::Status, std::format("Engine: {}", NoticeText.substr(0, LineEnd)));
    Impl->SendNextPrompt();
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
    ++Impl->EntriesRevision;
    const core::Json RequestId = Found->second;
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
            return Handled;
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
        Impl->Push(
            AiChatEntryKind::Status,
            std::format("{} exited (code {}). Send a message to start it again.", Impl->AgentName(), *ExitCode)
        );
        Impl->ReportUnsentMessages();
        Impl->Shutdown();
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
    const core::Json Message = core::Json::Parse(Line).value_or(core::Json());
    if (!Message.IsObject()) {
        Impl->StderrTail.emplace_back(Line);
        if (Impl->StderrTail.size() > MaxStderrLines) {
            Impl->StderrTail.pop_front();
        }
        return;
    }
    const bool HasId = Message.Contains("id") && !Message["id"].IsNull();
    if (Message.Contains("method")) {
        if (HasId) {
            Impl->ApplyAgentRequest(Message);
        } else if (StringField(Message, "method") == "session/update" && !Impl->IsReplayingShownConversation()) {
            Impl->ApplySessionUpdate(Message["params"]);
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

bool AiChatSession::IsAnswering() const noexcept {
    return Impl->Running && Impl->PromptInFlight;
}

void AiChatSession::SetHoldQueuedTurns(bool Hold) {
    Impl->HoldQueuedTurns = Hold;
    Impl->SendNextPrompt();
}

std::vector<std::string> AiChatSession::GetQueuedPersonMessages() const {
    std::vector<std::string> Messages;
    for (const ImplState::QueuedTurn& Turn : Impl->PromptQueue) {
        if (!Turn.PersonText.empty()) {
            Messages.push_back(Turn.PersonText);
        }
    }
    return Messages;
}

const std::vector<AiChatEntry>& AiChatSession::GetEntries() const noexcept {
    return Impl->Entries;
}

u64 AiChatSession::GetEntriesRevision() const noexcept {
    return Impl->EntriesRevision;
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

std::optional<AiChatContextUse> AiChatSession::TryGetContextUse() const noexcept {
    return Impl->ContextUse;
}

void AiChatSession::ClearEntries() noexcept {
    if (!Impl->Entries.empty()) {
        Impl->Entries.clear();
        ++Impl->EntriesRevision;
    }
    Impl->StreamingEntry.reset();
    Impl->ReplayUserEntry.reset();
    Impl->TurnFirstEntry = 0;
    Impl->ToolTitles.clear();
    Impl->FinishedTools.clear();
    Impl->PermissionRequestIds.clear();
}

}  // namespace plana::agent

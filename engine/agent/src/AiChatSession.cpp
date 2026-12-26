#include "plana/agent/AiChatSession.h"

#include <algorithm>
#include <chrono>
#include <deque>
#include <filesystem>
#include <format>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "McpHttp.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Utf8Text.h"
#include "plana/platform/ChildProcess.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/Process.h"

namespace plana::agent {

namespace {

constexpr std::size_t MaxDetailCharacters = 600;
// What a person is asked to allow is shown whole; only a text no person reads through is cut, and says so.
constexpr std::size_t MaxQuestionCharacters = 32000;
constexpr std::size_t MaxStderrLines = 12;
constexpr i32 AcpProtocolVersion = 1;
constexpr i32 AuthRequiredErrorCode = -32000;
constexpr i32 MethodNotFoundErrorCode = -32601;
constexpr std::string_view ContextLinePrefix = "[Plana Editor";
constexpr std::string_view InstructionsStart = "[Plana Editor instructions]";
constexpr std::string_view InstructionsEnd = "[Plana Editor instructions end]";
// The rest of the message is the engine's.
constexpr std::string_view NoticeStart = "[Plana Editor notice]";
constexpr std::chrono::seconds SlowOpeningTime{60};

[[nodiscard]] std::vector<std::string_view> SplitLines(std::string_view Text) {
    std::vector<std::string_view> Lines;
    while (!Text.empty()) {
        const std::size_t End = std::min(Text.find('\n'), Text.size());
        Lines.push_back(Text.substr(0, End));
        Text.remove_prefix(std::min(End + 1u, Text.size()));
    }
    return Lines;
}

// The lines that differ, with "- " and "+ " before them; the equal ones at both ends are left out.
[[nodiscard]] std::string DescribeDiff(std::string_view Path, std::string_view Old, std::string_view New) {
    const std::vector<std::string_view> OldLines = SplitLines(Old);
    const std::vector<std::string_view> NewLines = SplitLines(New);
    const auto Shorter = static_cast<std::ptrdiff_t>(std::min(OldLines.size(), NewLines.size()));
    const std::ptrdiff_t First = std::ranges::mismatch(OldLines, NewLines).in1 - OldLines.begin();
    std::ptrdiff_t SameAtEnd = 0;
    while (SameAtEnd < Shorter - First &&
           OldLines[OldLines.size() - 1u - static_cast<std::size_t>(SameAtEnd)] ==
               NewLines[NewLines.size() - 1u - static_cast<std::size_t>(SameAtEnd)]) {
        ++SameAtEnd;
    }
    std::string Text(Path);
    const auto Add = [&](const std::vector<std::string_view>& Lines, std::string_view Mark) {
        for (const std::string_view Line : std::ranges::subrange(Lines.begin() + First, Lines.end() - SameAtEnd)) {
            Text += std::format("\n{} {}", Mark, Line);
        }
    };
    Add(OldLines, "-");
    Add(NewLines, "+");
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

// The message is often only "Internal error"; the agents of the official SDK say why in the details.
[[nodiscard]] std::string DescribeError(const core::Json& Error) {
    const std::string Details = StringField(Error["data"], "details");
    const std::string Message = StringField(Error, "message");
    return Details.empty() ? Message : std::format("{}: {}", Message, Details);
}

// All that a tool call would do: the changed lines of its files, or else its whole input.
[[nodiscard]] std::string DescribeToolCall(const core::Json& ToolCall) {
    std::string Text;
    const auto Add = [&Text](std::string_view Part) {
        if (!Part.empty()) {
            Text += Text.empty() ? std::string(Part) : std::format("\n{}", Part);
        }
    };
    bool ShowsChanges = false;
    if (const core::Json* const Content = ToolCall.Find("content"); Content != nullptr && Content->IsArray()) {
        for (const core::Json& Item : Content->Elements()) {
            if (StringField(Item, "type") == "diff") {
                Add(
                    DescribeDiff(StringField(Item, "path"), StringField(Item, "oldText"), StringField(Item, "newText"))
                );
                ShowsChanges = true;
            } else if (Item.IsObject() && Item.Contains("content")) {
                Add(ContentBlockText(Item["content"]));
            }
        }
    }
    const core::Json* const Input = ToolCall.Find("rawInput");
    if (ShowsChanges || Input == nullptr || Input->IsNull()) {
        return Text;
    }
    const std::string Main = ToolInputText(ToolCall);
    if (!Input->IsObject() || Main.starts_with('{')) {
        Add(Main);
        return Text;
    }
    Add(Main);
    for (const auto& [Name, Value] : Input->Members()) {
        const std::string Shown = Value.IsString() ? *Value.AsString() : core::ToCompactJsonText(Value);
        if (Shown != Main) {
            Add(std::format("{}: {}", Name, Shown));
        }
    }
    return Text;
}

// Option: of a permission request; its name may be missing, its kind not.
[[nodiscard]] std::string GetPermissionOptionName(const core::Json& Option) {
    if (std::string Name = StringField(Option, "name"); !Name.empty()) {
        return Name;
    }
    const std::string Kind = StringField(Option, "kind");
    if (Kind == "allow_once") {
        return "Allow";
    }
    if (Kind == "allow_always") {
        return "Always allow";
    }
    return Kind == "reject_always" ? "Always deny" : "Deny";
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
    Agent.RegistryId = StringField(Entry, "registry_id");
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
            .Commands = {{"claude-agent-acp"}},
            .RegistryId = "claude-acp",
            .PreferredModeIds = {"auto", "acceptEdits"},
            .SignInMethodIds = {"claude-ai-login", "console-login"},
            .SetupHint = {},
        },
        AiChatAgentConfig{
            .Id = "codex",
            .DisplayName = "Codex",
            .Commands = {{"codex-acp"}},
            .RegistryId = "codex-acp",
            .PreferredModeIds = {"auto"},
            .SignInMethodIds = {"chat-gpt"},
            .SetupHint = {},
        },
        AiChatAgentConfig{
            .Id = "antigravity",
            .DisplayName = "Google Antigravity",
            .Commands = {{"antigravity", "acp", "--process-per-session"}},
            .RegistryId = "antigravity-acp",
            .PreferredModeIds = {"auto"},
            .SignInMethodIds = {"oauth-personal"},
            .SetupHint = {},
        },
    };
}

std::optional<platform::ProcessLaunchOptions> FindAiChatAgentOnPath(const AiChatAgentConfig& Agent) {
    for (const std::vector<std::string>& Command : Agent.Commands) {
        if (Command.empty()) {
            continue;
        }
        std::string Executable = platform::FindExecutableOnPath(Command.front());
        if (!Executable.empty()) {
            return platform::ProcessLaunchOptions{
                .ExecutablePath = std::move(Executable),
                .Arguments = std::vector<std::string>(Command.begin() + 1, Command.end()),
            };
        }
    }
    return std::nullopt;
}

core::Result<std::vector<AiChatAgentConfig>> LoadAiChatAgents(std::string_view AgentsFilePath) {
    std::vector<AiChatAgentConfig> Agents = GetBuiltinAiChatAgents();
    const core::Result<std::string> Text = platform::ReadFileText(platform::Utf8ToPath(AgentsFilePath));
    if (!Text) {
        return Agents;
    }
    const core::Result<core::Json> ParsedText = core::Json::Parse(*Text);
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

AiChatMcpServer MakeEngineMcpServer(u16 Port, std::string_view Token) {
    return AiChatMcpServer{
        .Name = "plana",
        .Url = std::format("http://127.0.0.1:{}{}", Port, McpHttpPath),
        .BearerToken = std::string(Token),
    };
}

bool IsAiChatCommand(std::string_view Text) {
    const std::string_view Name = Text.substr(0, Text.find_first_of(" \n"));
    return Name.size() > 1u && Name.starts_with('/') && !Name.substr(1).contains('/');
}

std::string StripAiChatContextLines(std::string_view Text) {
    if (const std::size_t End = Text.find(InstructionsEnd);
        Text.starts_with(InstructionsStart) && End != std::string_view::npos) {
        Text.remove_prefix(End);
    }
    while (Text.starts_with(ContextLinePrefix)) {
        if (Text.starts_with(NoticeStart)) {
            return {};
        }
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

namespace {

[[nodiscard]] std::string WithContext(std::string_view Text, std::string_view ContextHeader) {
    return ContextHeader.empty() ? std::string(Text) : std::format("{}\n\n{}", ContextHeader, Text);
}

}  // namespace

struct AiChatSession::ImplState {
    enum class PendingKind : u8 { Initialize, Authenticate, NewSession, LoadSession, ResumeSession, Prompt, SetMode };
    struct PendingRequest {
        PendingKind Kind = PendingKind::Initialize;
        std::string ModeId;
    };

    platform::ChildProcess Process;
    std::unique_ptr<const AiChatConfig> Config = std::make_unique<const AiChatConfig>();
    std::vector<AiChatEntry> Entries;
    u64 EntriesRevision = 0;
    std::string SessionId;
    // The conversation that the next launch of the agent continues.
    std::string SessionToResume;
    // Nothing was said in the open conversation yet, so the agent keeps nothing of it to continue.
    bool ConversationIsEmpty = false;
    std::string AgentTitle;
    std::vector<AiChatMode> Modes;
    std::string CurrentModeId;
    std::unordered_map<i64, PendingRequest> Pending;
    i64 NextRequestId = 1;
    bool CanLoadSession = false;
    bool CanResumeSession = false;
    bool TakesSystemPrompt = false;
    struct SignInMethod {
        std::string Id;
        std::string Name;
        // Added to the agent's own command to sign in; without them the agent does it itself when asked to.
        std::optional<std::vector<std::string>> CommandArguments;
    };
    std::vector<SignInMethod> SignInMethods;
    bool SignedOut = false;
    // The open question how to sign in.
    std::optional<std::size_t> SignInQuestion;
    platform::ChildProcess SignInProcess;
    bool SignInProcessRuns = false;
    bool TakesHttpMcp = false;
    bool ResumesShownConversation = false;
    bool Ready = false;
    bool InstructionsPending = false;
    // Joins the conversation when it goes out, so it never splits the answer before it.
    struct QueuedTurn {
        std::string Prompt;
        AiChatWaitingMessage Message;
    };
    std::deque<QueuedTurn> PromptQueue;
    std::vector<std::string> UnsentMessages;
    bool PromptInFlight = false;
    std::string CurrentStep;
    std::chrono::steady_clock::time_point LaunchedAt;
    bool ToldSlowOpening = false;
    u64 AnswerCount = 0;
    bool HoldQueuedTurns = false;
    bool InterruptRequested = false;
    std::optional<std::size_t> StreamingEntry;
    std::optional<std::size_t> ReplayUserEntry;
    std::optional<AiChatContextUse> ContextUse;
    std::size_t TurnFirstEntry = 0;
    u32 LastFoldedTurn = 0;
    // What the agent told about each tool call; a later message names only what changed.
    std::unordered_map<std::string, core::Json> ToolCalls;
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
                .FoldedIntoTurn = 0
            }
        );
        ++EntriesRevision;
    }

    [[nodiscard]] const std::string& AgentName() const noexcept {
        return Config->Agent.DisplayName;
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
        if (!TakesHttpMcp) {
            return Servers;
        }
        for (const AiChatMcpServer& Server : Config->McpServers) {
            Servers.PushBack(
                {{"type", "http"},
                 {"name", Server.Name},
                 {"url", Server.Url},
                 {"headers",
                  core::Json::MakeArray({
                      {{"name", "Authorization"}, {"value", std::format("Bearer {}", Server.BearerToken)}},
                  })}}
            );
        }
        return Servers;
    }

    [[nodiscard]] core::Json SessionParams() const {
        core::Json Params{{"cwd", Config->WorkingDirectory}, {"mcpServers", McpServersJson()}};
        if (TakesSystemPrompt && !Config->Instructions.empty()) {
            Params["systemPrompt"] = {
                {"mode", "append"},
                {"content", core::Json::MakeArray({{{"type", "text"}, {"text", Config->Instructions}}})}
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
                Entries[Index].FoldedIntoTurn = Turn;
                LastFoldedTurn = Turn;
            }
        }
        if (LastFoldedTurn == Turn) {
            ++EntriesRevision;
        }
    }

    void OpenSession() {
        const std::string& Resume = SessionToResume;
        if (!Resume.empty() && (CanLoadSession || CanResumeSession)) {
            core::Json Params = SessionParams();
            Params["sessionId"] = Resume;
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
        SessionToResume.clear();
        SessionId.clear();
        Ready = false;
        InstructionsPending = !TakesSystemPrompt && !Config->Instructions.empty();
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
        std::vector<std::string> Wanted;
        if (!Config->PickedModeId.empty()) {
            Wanted.push_back(Config->PickedModeId);
        } else if (ChooseMode) {
            Wanted = Config->Agent.PreferredModeIds;
        }
        for (const std::string& Mode : Wanted) {
            if (Mode == CurrentModeId) {
                break;
            }
            if (std::ranges::contains(Modes, Mode, &AiChatMode::Id)) {
                SendSetMode(Mode);
                break;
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
        if (!Ready || SignedOut || PromptInFlight || HoldQueuedTurns || PromptQueue.empty()) {
            return;
        }
        FoldFinishedTurn();
        ReplayUserEntry.reset();
        QueuedTurn Turn = std::move(PromptQueue.front());
        PromptQueue.pop_front();
        if (InstructionsPending && !IsAiChatCommand(Turn.Prompt)) {
            InstructionsPending = false;
            Turn.Prompt =
                std::format("{} {}\n{}\n\n{}", InstructionsStart, Config->Instructions, InstructionsEnd, Turn.Prompt);
        }
        if (Turn.Message.FromPerson) {
            Push(AiChatEntryKind::User, std::move(Turn.Message.Text));
        } else {
            const std::size_t LineEnd = Turn.Message.Text.find('\n');
            Push(
                AiChatEntryKind::Status,
                std::format("Engine: {}", std::string_view(Turn.Message.Text).substr(0, LineEnd)),
                LineEnd != std::string::npos ? Turn.Message.Text : std::string()
            );
        }
        const core::Json Prompt = core::Json::MakeArray({{{"type", "text"}, {"text", std::move(Turn.Prompt)}}});
        PromptInFlight = true;
        ConversationIsEmpty = false;
        ++AnswerCount;
        SendRequest(
            "session/prompt",
            {{"sessionId", SessionId}, {"prompt", Prompt}},
            {.Kind = PendingKind::Prompt, .ModeId = {}}
        );
    }

    [[nodiscard]] bool IsReplayingShownConversation() const {
        return ResumesShownConversation && !Ready;
    }

    void FailOpening(const std::string& Message) {
        Push(AiChatEntryKind::Error, Message, {}, true);
        if (!Config->Agent.SetupHint.empty()) {
            Push(AiChatEntryKind::Status, Config->Agent.SetupHint);
        }
        ReportUnsentMessages();
        Shutdown();
    }

    void GiveBackQueue() {
        for (QueuedTurn& Turn : PromptQueue) {
            if (Turn.Message.FromPerson) {
                UnsentMessages.push_back(std::move(Turn.Message.Text));
            }
        }
        ClearQueue();
    }

    void ClearQueue() {
        PromptQueue.clear();
        ++EntriesRevision;
    }

    void ReportUnsentMessages() {
        if (!PromptQueue.empty()) {
            Push(AiChatEntryKind::Error, "The message was not sent", {}, true);
        }
        // An agent that never opened the conversation gets the messages once it does.
        if (Ready) {
            GiveBackQueue();
        } else if (!PromptQueue.empty()) {
            Push(AiChatEntryKind::Status, "It is sent once the AI runs");
        }
    }

    void Shutdown() {
        CancelUnansweredPermissions(false);
        FoldFinishedTurn();
        Process.Terminate();
        SignInProcess.Terminate();
        SignInProcessRuns = false;
        CloseSignInQuestion("Cancelled");
        Running = false;
        Ready = false;
        PromptInFlight = false;
        CurrentStep.clear();
        Pending.clear();
        StreamingEntry.reset();
    }

    const core::Json& KeepToolCall(const core::Json& Update) {
        core::Json& Known = ToolCalls[StringField(Update, "toolCallId")];
        for (const char* Field : {"title", "rawInput", "content"}) {
            if (const core::Json* const Told = Update.Find(Field); Told != nullptr && !Told->IsNull()) {
                Known[Field] = *Told;
            }
        }
        return Known;
    }

    [[nodiscard]] static std::string ToolTitle(const core::Json& ToolCall) {
        const std::string Title = DisplayToolTitle(StringField(ToolCall, "title"));
        return Title.empty() ? std::string("tool") : Title;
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
        TakesHttpMcp = Capabilities["mcpCapabilities"]["http"].AsBool().value_or(false);
        SignInMethods = ReadSignInMethods(Result["authMethods"]);
        Push(AiChatEntryKind::Status, std::format("Connected to {}", AgentTitle));
        if (!TakesHttpMcp && !Config->McpServers.empty()) {
            Push(
                AiChatEntryKind::Error,
                std::format("{} cannot reach this game: it takes no MCP server over HTTP", AgentName()),
                {},
                true
            );
        }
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
        const std::string ErrorText = DescribeError(Error);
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
                    AskAgainToSignIn(ErrorText);
                } else {
                    SignedOut = false;
                    OpenSession();
                }
                break;
            case PendingKind::NewSession:
                ApplyNewSessionResponse(Failed, ErrorCode, ErrorText, Result);
                break;
            case PendingKind::LoadSession:
            case PendingKind::ResumeSession:
                if (Failed && ErrorCode == AuthRequiredErrorCode) {
                    AskToSignIn();
                } else if (Failed) {
                    if (!ResumesShownConversation) {
                        SessionId.clear();
                    }
                    FailOpening(
                        std::format(
                            "Could not continue the conversation: {}. Send a message to try again, or start a new chat",
                            ErrorText
                        )
                    );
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

    [[nodiscard]] std::vector<SignInMethod> ReadSignInMethods(const core::Json& Offered) const {
        std::vector<SignInMethod> Methods;
        if (!Offered.IsArray()) {
            return Methods;
        }
        for (const core::Json& Method : Offered.Elements()) {
            const std::string Id = StringField(Method, "id");
            const std::string Type = StringField(Method, "type");
            const std::vector<std::string>& Wanted = Config->Agent.SignInMethodIds;
            const bool Known = Type.empty() || Type == "agent" || Type == "terminal";
            if (Known && (Wanted.empty() || std::ranges::contains(Wanted, Id))) {
                Methods.push_back({
                    .Id = Id,
                    .Name = StringField(Method, "name"),
                    .CommandArguments = Type == "terminal" ? std::optional(StringList(Method["args"])) : std::nullopt,
                });
            }
        }
        return Methods;
    }

    [[nodiscard]] bool IsAuthenticating() const {
        return std::ranges::any_of(Pending, [](const auto& Request) {
            return Request.second.Kind == PendingKind::Authenticate;
        });
    }

    void AskToSignIn() {
        SignedOut = true;
        if (SignInQuestion.has_value() || SignInProcessRuns || IsAuthenticating()) {
            return;
        }
        if (SignInMethods.empty()) {
            FailOpening(std::format("{} needs a sign-in that this chat cannot start", AgentName()));
            return;
        }
        std::vector<AiChatChoice> Choices;
        Choices.reserve(SignInMethods.size());
        for (const SignInMethod& Method : SignInMethods) {
            Choices.push_back(AiChatChoice{.Id = Method.Id, .Name = Method.Name});
        }
        Push(AiChatEntryKind::Question, std::format("Sign in to {}. It opens in your browser.", AgentName()));
        Entries.back().Choices = std::move(Choices);
        SignInQuestion = Entries.size() - 1u;
    }

    void AskAgainToSignIn(const std::string& Problem) {
        Push(AiChatEntryKind::Error, std::format("Signing in to {} failed: {}", AgentName(), Problem), {}, true);
        AskToSignIn();
    }

    void CloseQuestion(std::size_t EntryIndex, std::string AnswerName) {
        if (EntryIndex < Entries.size() && !Entries[EntryIndex].Answered) {
            Entries[EntryIndex].Answered = true;
            Entries[EntryIndex].AnswerName = std::move(AnswerName);
            ++EntriesRevision;
        }
    }

    void CloseSignInQuestion(std::string AnswerName) {
        if (const std::optional<std::size_t> Question = std::exchange(SignInQuestion, std::nullopt)) {
            CloseQuestion(*Question, std::move(AnswerName));
        }
    }

    void SignIn(std::string_view MethodId) {
        const auto Method = std::ranges::find(SignInMethods, MethodId, &SignInMethod::Id);
        if (Method == SignInMethods.end()) {
            return;
        }
        const std::optional<std::vector<std::string>>& Arguments = Method->CommandArguments;
        if (!Arguments) {
            SendRequest("authenticate", {{"methodId", Method->Id}}, {.Kind = PendingKind::Authenticate, .ModeId = {}});
            return;
        }
        platform::ProcessLaunchOptions Options = Config->Program;
        Options.Arguments.insert(Options.Arguments.end(), Arguments->begin(), Arguments->end());
        if (const core::Result<void> Started = SignInProcess.Start(Options, Config->WorkingDirectory); !Started) {
            AskAgainToSignIn(Started.error().Message);
            return;
        }
        SignInProcessRuns = true;
    }

    // An agent that opens a conversation without an account says so here.
    void ApplySignInStatus(const core::Json& Params) {
        const std::string Status = StringField(Params, "state");
        if (Status == "unauthenticated") {
            if (ConversationIsEmpty) {
                SessionId.clear();
                Ready = false;
            }
            AskToSignIn();
        } else if (Status == "authenticated" && std::exchange(SignedOut, false)) {
            CloseSignInQuestion("Signed in");
            if (SessionId.empty()) {
                StartNewSession();
            } else {
                SendNextPrompt();
            }
        }
    }

    [[nodiscard]] bool IsOpening() const {
        return Running && !Ready && !SignedOut && !SignInProcessRuns && !IsAuthenticating();
    }

    void TellSlowOpening() {
        if (IsOpening() && !ToldSlowOpening && std::chrono::steady_clock::now() - LaunchedAt > SlowOpeningTime) {
            ToldSlowOpening = true;
            Push(
                AiChatEntryKind::Status,
                std::format(
                    "{} has not answered for a minute. Stop ends the attempt; Connect tries again.",
                    AgentName()
                )
            );
        }
    }

    void PollSignInProcess() {
        if (!SignInProcessRuns) {
            return;
        }
        const std::optional<i32> ExitCode = SignInProcess.TryGetExitCode();
        if (!ExitCode.has_value()) {
            return;
        }
        SignInProcessRuns = false;
        if (ExitCode != 0) {
            const std::vector<std::string> Problems = SignInProcess.TakeErrorLines();
            AskAgainToSignIn(Problems.empty() ? std::format("exit code {}", *ExitCode) : Problems.back());
            return;
        }
        // The running agent read the account when it started.
        Process.Terminate();
        if (const core::Result<void> Started = Launch(); !Started) {
            Push(AiChatEntryKind::Error, Started.error().Message, {}, true);
            Shutdown();
        }
    }

    // Starts the agent's process and opens a conversation; messages that wait are kept.
    [[nodiscard]] core::Result<void> Launch() {
        if (core::Result<void> Started = Process.Start(Config->Program, Config->WorkingDirectory); !Started) {
            return Started;
        }
        Running = true;
        LaunchedAt = std::chrono::steady_clock::now();
        ToldSlowOpening = false;
        Ready = false;
        SignedOut = false;
        PromptInFlight = false;
        InterruptRequested = false;
        InstructionsPending = false;
        TakesSystemPrompt = false;
        ContextUse.reset();
        Pending.clear();
        StderrTail.clear();
        StreamingEntry.reset();
        ReplayUserEntry.reset();
        SessionId = SessionToResume;
        ConversationIsEmpty = false;
        AgentTitle.clear();
        Modes.clear();
        CurrentModeId.clear();
        SendRequest(
            "initialize",
            {{"protocolVersion", AcpProtocolVersion},
             {"clientCapabilities",
              {{"fs", {{"readTextFile", false}, {"writeTextFile", false}}},
               {"terminal", false},
               {"auth", {{"terminal", true}}}}},
             {"clientInfo", {{"name", "plana-editor"}, {"title", "Plana Engine Editor"}, {"version", "1"}}}},
            {.Kind = PendingKind::Initialize, .ModeId = {}}
        );
        return {};
    }

    void ApplyNewSessionResponse(bool Failed, i32 ErrorCode, const std::string& ErrorText, const core::Json& Result) {
        if (Failed && ErrorCode == AuthRequiredErrorCode) {
            AskToSignIn();
            return;
        }
        if (Failed) {
            FailOpening(std::format("{} could not open a conversation: {}", AgentName(), ErrorText));
            return;
        }
        SessionId = StringField(Result, "sessionId");
        ConversationIsEmpty = true;
        ApplyModes(Result);
        BecomeReady(true);
    }

    void ApplyPromptResponse(bool Failed, const std::string& ErrorText, const core::Json& Result) {
        PromptInFlight = false;
        CurrentStep.clear();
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
        Push(
            AiChatEntryKind::ToolCall,
            ToolTitle(KeepToolCall(Update)),
            core::ShortenUtf8(ToolInputText(Update), MaxDetailCharacters)
        );
        ApplyToolStatus(Update);
    }

    void ApplyToolStatus(const core::Json& Update) {
        const std::string Id = StringField(Update, "toolCallId");
        const std::string Status = StringField(Update, "status");
        if ((Status != "completed" && Status != "failed") || FinishedTools.contains(Id)) {
            return;
        }
        FinishedTools.insert(Id);
        StreamingEntry.reset();
        const std::string Title = ToolTitle(ToolCalls[Id]);
        ToolCalls.erase(Id);
        Push(
            AiChatEntryKind::ToolResult,
            Title,
            core::ShortenUtf8(ToolOutputText(Update), MaxDetailCharacters),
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
            KeepToolCall(Update);
            ApplyToolStatus(Update);
        } else if (Kind == "current_mode_update") {
            CurrentModeId = StringField(Update, "currentModeId");
        } else if (Kind == "plan") {
            CurrentStep.clear();
            for (const core::Json& Step : Update["entries"].Elements()) {
                if (PromptInFlight && StringField(Step, "status") == "in_progress") {
                    CurrentStep = StringField(Step, "content");
                    break;
                }
            }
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
        const core::Json& ToolCall = KeepToolCall(Params["toolCall"]);
        Push(
            AiChatEntryKind::PermissionRequest,
            ToolTitle(ToolCall),
            core::ShortenUtf8(DescribeToolCall(ToolCall), MaxQuestionCharacters)
        );
        AiChatEntry& Entry = Entries.back();
        if (Params.Contains("options") && Params["options"].IsArray()) {
            for (const core::Json& Option : Params["options"].Elements()) {
                Entry.Choices.push_back(
                    AiChatChoice{
                        .Id = StringField(Option, "optionId"),
                        .Name = GetPermissionOptionName(Option),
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
        Impl->SignInProcess.Terminate();
    }
}

core::Result<void> AiChatSession::Start(const AiChatConfig& Config) {
    if (Impl->Running) {
        return {};
    }
    Impl->Config = std::make_unique<const AiChatConfig>(Config);
    Impl->SessionToResume = Config.ResumeSessionId;
    const bool ResumesShown =
        !Impl->Entries.empty() && !Config.ResumeSessionId.empty() && Impl->SessionId == Config.ResumeSessionId;
    if (core::Result<void> Started = Impl->Launch(); !Started) {
        Impl->Push(AiChatEntryKind::Error, Started.error().Message, {}, true);
        return Started;
    }
    Impl->ResumesShownConversation = ResumesShown;
    Impl->HoldQueuedTurns = false;
    Impl->Push(
        AiChatEntryKind::Status,
        std::format(
            "Starting {}{}",
            Config.Agent.DisplayName,
            Config.ResumeSessionId.empty() ? "" : " to continue the conversation"
        )
    );
    return {};
}

void AiChatSession::Stop() {
    if (Impl) {
        Impl->Shutdown();
        Impl->ClearQueue();
    }
}

void AiChatSession::Send(std::string_view UserText, std::string_view ContextHeader) {
    if (!Impl->Running) {
        AddNote(AiChatEntryKind::Error, "Not sent: the AI is not running");
        return;
    }
    QueuePersonMessages({std::string(UserText)}, ContextHeader);
}

void AiChatSession::QueuePersonMessages(const std::vector<std::string>& Messages, std::string_view ContextHeader) {
    for (const std::string& Message : Messages) {
        Impl->PromptQueue.push_back({
            .Prompt = IsAiChatCommand(Message) ? Message : WithContext(Message, ContextHeader),
            .Message = {.Text = Message, .FromPerson = true},
        });
    }
    ++Impl->EntriesRevision;
    Impl->SendNextPrompt();
}

void AiChatSession::SendEngineNotice(
    std::string_view NoticeText,
    std::string_view ContextHeader,
    AiChatNoticeOrder Order
) {
    Impl->PromptQueue.insert(
        Order == AiChatNoticeOrder::BeforeWaitingMessages ? Impl->PromptQueue.begin() : Impl->PromptQueue.end(),
        {
            .Prompt = WithContext(std::format("{} {}", NoticeStart, NoticeText), ContextHeader),
            .Message = {.Text = std::string(NoticeText), .FromPerson = false},
        }
    );
    ++Impl->EntriesRevision;
    Impl->SendNextPrompt();
}

std::size_t AiChatSession::AddNote(AiChatEntryKind Kind, std::string Text) {
    Impl->Push(Kind, std::move(Text), {}, Kind == AiChatEntryKind::Error);
    return Impl->Entries.size() - 1u;
}

void AiChatSession::ChangeNote(std::size_t EntryIndex, std::string Text) {
    if (EntryIndex < Impl->Entries.size() && Impl->Entries[EntryIndex].Text != Text) {
        Impl->Entries[EntryIndex].Text = std::move(Text);
        ++Impl->EntriesRevision;
    }
}

std::size_t AiChatSession::AddQuestion(std::string Text, std::vector<AiChatChoice> Choices) {
    Impl->Push(AiChatEntryKind::Question, std::move(Text));
    Impl->Entries.back().Choices = std::move(Choices);
    return Impl->Entries.size() - 1u;
}

void AiChatSession::Interrupt() {
    if (!Impl->Running || (!Impl->PromptInFlight && Impl->PromptQueue.empty())) {
        return;
    }
    if (!Impl->PromptInFlight) {
        Impl->GiveBackQueue();
        Impl->Push(AiChatEntryKind::Error, "Stopped: the message was not sent", {}, true);
        return;
    }
    if (Impl->InterruptRequested) {
        return;
    }
    Impl->CancelUnansweredPermissions(true);
    Impl->Write({{"jsonrpc", "2.0"}, {"method", "session/cancel"}, {"params", {{"sessionId", Impl->SessionId}}}});
    Impl->InterruptRequested = true;
    Impl->Push(AiChatEntryKind::Status, "Stopping...");
}

void AiChatSession::CloseQuestion(std::size_t EntryIndex, std::string AnswerName) {
    Impl->CloseQuestion(EntryIndex, std::move(AnswerName));
}

bool AiChatSession::Answer(std::size_t EntryIndex, std::string_view ChoiceId) {
    if (EntryIndex >= Impl->Entries.size() || Impl->Entries[EntryIndex].Answered) {
        return false;
    }
    AiChatEntry& Entry = Impl->Entries[EntryIndex];
    const auto Choice = std::ranges::find(Entry.Choices, ChoiceId, &AiChatChoice::Id);
    if (Choice == Entry.Choices.end()) {
        return false;
    }
    Entry.Answered = true;
    Entry.AnswerName = Choice->Name;
    ++Impl->EntriesRevision;
    if (EntryIndex == Impl->SignInQuestion) {
        Impl->SignInQuestion.reset();
        Impl->SignIn(std::string(ChoiceId));
        return true;
    }
    const auto Permission = Impl->PermissionRequestIds.find(EntryIndex);
    if (Permission == Impl->PermissionRequestIds.end()) {
        return true;
    }
    const core::Json RequestId = Permission->second;
    Impl->PermissionRequestIds.erase(Permission);
    if (Impl->Running) {
        Impl->Write(
            {{"jsonrpc", "2.0"},
             {"id", RequestId},
             {"result", {{"outcome", {{"outcome", "selected"}, {"optionId", std::string(ChoiceId)}}}}}}
        );
    }
    return true;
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
    Impl->PollSignInProcess();
    Impl->TellSlowOpening();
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
    if (const std::optional<i32> ExitCode = Impl->Process.TryGetExitCode(); ExitCode.has_value()) {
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
        } else if (StringField(Message, "method") == "auth/status_update") {
            Impl->ApplySignInStatus(Message["params"]);
        }
    } else if (HasId) {
        Impl->ApplyResponse(Message);
    }
}

bool AiChatSession::IsRunning() const noexcept {
    return Impl->Running;
}

bool AiChatSession::IsReady() const noexcept {
    return Impl->Running && Impl->Ready && !Impl->SignedOut;
}

bool AiChatSession::IsOpening() const noexcept {
    return Impl->IsOpening();
}

const std::string& AiChatSession::GetCurrentStep() const noexcept {
    return Impl->CurrentStep;
}

bool AiChatSession::IsBusy() const noexcept {
    return Impl->Running && (Impl->PromptInFlight || !Impl->PromptQueue.empty());
}

bool AiChatSession::IsAnswering() const noexcept {
    return Impl->Running && Impl->PromptInFlight;
}

bool AiChatSession::IsSigningIn() const noexcept {
    return Impl->SignInProcessRuns || Impl->IsAuthenticating();
}

u64 AiChatSession::GetAnswerCount() const noexcept {
    return Impl->AnswerCount;
}

void AiChatSession::SetHoldQueuedTurns(bool Hold) {
    Impl->HoldQueuedTurns = Hold;
    Impl->SendNextPrompt();
}

bool AiChatSession::HasHeldTurn() const noexcept {
    return IsReady() && Impl->HoldQueuedTurns && !Impl->PromptInFlight && !Impl->PromptQueue.empty();
}

void AiChatSession::SendHeldTurn() {
    if (HasHeldTurn()) {
        Impl->HoldQueuedTurns = false;
        Impl->SendNextPrompt();
        Impl->HoldQueuedTurns = true;
    }
}

std::vector<std::string> AiChatSession::TakeUnsentPersonMessages() {
    return std::exchange(Impl->UnsentMessages, {});
}

std::vector<std::string> AiChatSession::GetQueuedPersonMessages() const {
    std::vector<std::string> Messages;
    for (AiChatWaitingMessage& Message : GetWaitingMessages()) {
        if (Message.FromPerson) {
            Messages.push_back(std::move(Message.Text));
        }
    }
    return Messages;
}

std::vector<AiChatWaitingMessage> AiChatSession::GetWaitingMessages() const {
    std::vector<AiChatWaitingMessage> Messages;
    Messages.reserve(Impl->PromptQueue.size());
    for (const ImplState::QueuedTurn& Turn : Impl->PromptQueue) {
        Messages.push_back(Turn.Message);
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
    Impl->SessionId.clear();
    Impl->TurnFirstEntry = 0;
    Impl->ToolCalls.clear();
    Impl->FinishedTools.clear();
    Impl->PermissionRequestIds.clear();
    Impl->SignInQuestion.reset();
}

}  // namespace plana::agent

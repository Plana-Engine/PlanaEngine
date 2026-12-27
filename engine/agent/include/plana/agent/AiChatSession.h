#pragma once

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/platform/Process.h"

namespace plana::agent {

struct AiChatAgentConfig {
    std::string Id;
    std::string DisplayName;
    // Looked for on PATH, in this order.
    std::vector<std::vector<std::string>> Commands;
    // Its name in the Agent Client Protocol registry, from which AiAgentInstaller downloads it when none of Commands is
    // there. Empty: only Commands.
    std::string RegistryId;
    std::vector<std::string> PreferredModeIds;
    // The ways to sign in that the chat offers, of those the agent has. Empty: all of them.
    std::vector<std::string> SignInMethodIds;
    std::string SetupHint;
};

[[nodiscard]] std::vector<AiChatAgentConfig> GetBuiltinAiChatAgents();
[[nodiscard]] core::Result<std::vector<AiChatAgentConfig>> LoadAiChatAgents(std::string_view AgentsFilePath);

// The first of Agent.Commands that is on PATH.
[[nodiscard]] std::optional<platform::ProcessLaunchOptions> FindAiChatAgentOnPath(const AiChatAgentConfig& Agent);

// An MCP server the agent reaches over HTTP.
struct AiChatMcpServer {
    std::string Name;
    std::string Url;
    std::string BearerToken;
};

// The AgentIpcServer that listens on Port.
[[nodiscard]] AiChatMcpServer MakeEngineMcpServer(u16 Port, std::string_view Token);

struct AiChatConfig {
    AiChatAgentConfig Agent;
    platform::ProcessLaunchOptions Program;
    std::string WorkingDirectory;
    std::vector<AiChatMcpServer> McpServers;
    std::string ResumeSessionId;
    // Picked by the person, so it comes before the agent's preferred ones and also holds for a resumed conversation.
    std::string PickedModeId;
    std::string Instructions;
};

enum class AiChatEntryKind : u8 {
    User,
    Assistant,
    ToolCall,
    ToolResult,
    Status,
    Error,
    PermissionRequest,
    // The chat itself asks the person something.
    Question,
};

struct AiChatChoice {
    std::string Id;
    std::string Name;
};

struct AiChatEntry {
    AiChatEntryKind Kind = AiChatEntryKind::Status;
    std::string Text;
    std::string Detail;
    bool IsError = false;
    std::vector<AiChatChoice> Choices;
    bool Answered = false;
    std::string AnswerName;
    // The finished turn this entry was only a step of (tool calls, what the agent said between them); 0: worth showing
    // by itself.
    u32 FoldedIntoTurn = 0;
};

// How full the agent's context window is.
struct AiChatContextUse {
    u64 UsedTokens = 0;
    u64 WindowTokens = 0;
};

struct AiChatMode {
    std::string Id;
    std::string Name;
};

enum class AiChatNoticeOrder : u8 {
    AfterWaitingMessages,
    BeforeWaitingMessages,
};

[[nodiscard]] std::string StripAiChatContextLines(std::string_view Text);
// A command of the agent itself, such as /compact: it goes out exactly as typed, without a context header.
[[nodiscard]] bool IsAiChatCommand(std::string_view Text);

// In line behind the answer that runs.
struct AiChatWaitingMessage {
    std::string Text;
    // Otherwise the engine's notice.
    bool FromPerson = false;
};

class AiChatSession {
public:
    AiChatSession();
    ~AiChatSession();

    AiChatSession(const AiChatSession&) = delete;
    AiChatSession& operator=(const AiChatSession&) = delete;

    [[nodiscard]] core::Result<void> Start(const AiChatConfig& Config);
    void Stop();

    // What a person sends while the chat is not running goes nowhere, and the chat says so; an engine notice waits for
    // the next start.
    void Send(std::string_view UserText, std::string_view ContextHeader = {});
    void SendEngineNotice(
        std::string_view NoticeText,
        std::string_view ContextHeader = {},
        AiChatNoticeOrder Order = AiChatNoticeOrder::AfterWaitingMessages
    );
    // Returns the new entry's index.
    std::size_t AddNote(AiChatEntryKind Kind, std::string Text);
    void ChangeNote(std::size_t EntryIndex, std::string Text);
    // Asks with buttons. The one who asks acts on the answer; Answer only marks the entry.
    std::size_t AddQuestion(std::string Text, std::vector<AiChatChoice> Choices);
    // The question was settled another way.
    void CloseQuestion(std::size_t EntryIndex, std::string AnswerName);
    // What a person had sent before a restart and the AI did not get yet.
    void QueuePersonMessages(const std::vector<std::string>& Messages, std::string_view ContextHeader = {});
    // Ends the answer that runs; the messages after it stay in line. Without one it takes back what waits.
    void Interrupt();
    // Answers a permission request or a question. False when it was answered before or has no such choice.
    [[nodiscard]] bool Answer(std::size_t EntryIndex, std::string_view ChoiceId);
    [[nodiscard]] bool IsWaitingForPermission() const noexcept;
    void SetMode(std::string_view ModeId);

    u32 Poll();
    void ApplyOutputLine(std::string_view Line);

    [[nodiscard]] bool IsRunning() const noexcept;
    // A conversation is open and takes messages.
    [[nodiscard]] bool IsReady() const noexcept;
    // The agent runs and has not opened the conversation yet.
    [[nodiscard]] bool IsOpening() const noexcept;
    // What the agent's own plan says it does now; empty when it told no plan.
    [[nodiscard]] const std::string& GetCurrentStep() const noexcept;
    [[nodiscard]] bool IsBusy() const noexcept;
    [[nodiscard]] bool IsAnswering() const noexcept;
    // The agent waits for the person to finish signing in outside the chat, in the browser.
    [[nodiscard]] bool IsSigningIn() const noexcept;
    // Answers begun so far: a waiting message can begin the next one in the moment the last one ends.
    [[nodiscard]] u64 GetAnswerCount() const noexcept;
    void SetHoldQueuedTurns(bool Hold);
    // A message that could be sent now, were the queue not held.
    [[nodiscard]] bool HasHeldTurn() const noexcept;
    void SendHeldTurn();
    [[nodiscard]] std::vector<std::string> GetQueuedPersonMessages() const;
    [[nodiscard]] std::vector<AiChatWaitingMessage> GetWaitingMessages() const;
    // What a person sent and the agent never got, since it stopped or the person took it back.
    [[nodiscard]] std::vector<std::string> TakeUnsentPersonMessages();
    [[nodiscard]] const std::vector<AiChatEntry>& GetEntries() const noexcept;
    [[nodiscard]] u64 GetEntriesRevision() const noexcept;
    // The conversation that a later Start can continue; empty when there is none.
    [[nodiscard]] const std::string& GetSessionId() const noexcept;
    [[nodiscard]] const std::string& GetAgentTitle() const noexcept;
    [[nodiscard]] const std::vector<AiChatMode>& GetModes() const noexcept;
    [[nodiscard]] const std::string& GetCurrentModeId() const noexcept;
    // Nothing until the agent reports it.
    [[nodiscard]] std::optional<AiChatContextUse> TryGetContextUse() const noexcept;
    // Forgets the conversation, so that the next start begins a new one.
    void ClearEntries() noexcept;

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::agent

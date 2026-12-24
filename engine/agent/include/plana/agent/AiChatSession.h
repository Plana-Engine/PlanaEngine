#pragma once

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
    std::vector<std::vector<std::string>> Commands;
    std::vector<std::string> PreferredModeIds;
    std::string SetupHint;
};

[[nodiscard]] std::vector<AiChatAgentConfig> GetBuiltinAiChatAgents();
[[nodiscard]] core::Result<std::vector<AiChatAgentConfig>> LoadAiChatAgents(std::string_view AgentsFilePath);

struct AiChatEnvironmentVariable {
    std::string Name;
    std::string Value;
};

struct AiChatMcpServer {
    std::string Name;
    std::string Command;
    std::vector<std::string> Arguments;
    std::vector<AiChatEnvironmentVariable> Environment;
};

[[nodiscard]] AiChatMcpServer MakeEngineMcpServer(
    std::string_view Python,
    std::string_view RelayScript,
    u16 Port,
    std::string_view AuthToken
);

struct AiChatConfig {
    AiChatAgentConfig Agent;
    std::string WorkingDirectory;
    std::vector<AiChatMcpServer> McpServers;
    std::string ResumeSessionId;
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
};

enum class AiChatPermissionKind : u8 { AllowOnce, AllowAlways, RejectOnce, RejectAlways };

struct AiChatPermissionChoice {
    std::string Id;
    std::string Name;
    AiChatPermissionKind Kind = AiChatPermissionKind::RejectOnce;
};

struct AiChatEntry {
    AiChatEntryKind Kind = AiChatEntryKind::Status;
    std::string Text;
    std::string Detail;
    bool IsError = false;
    std::vector<AiChatPermissionChoice> Choices;
    bool Answered = false;
    std::string AnswerName;
    // The finished turn this entry was only a step of (tool calls, what the agent said between them); 0: worth showing
    // by itself.
    u32 StepOfTurn = 0;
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

class AiChatSession {
public:
    AiChatSession();
    ~AiChatSession();

    AiChatSession(const AiChatSession&) = delete;
    AiChatSession& operator=(const AiChatSession&) = delete;

    [[nodiscard]] core::Result<void> Start(const AiChatConfig& Config);
    void Stop();

    // What is sent while the chat is not running goes nowhere, and the chat says so.
    void Send(std::string_view UserText, std::string_view ContextHeader = {});
    void SendEngineNotice(
        std::string_view NoticeText,
        std::string_view ContextHeader = {},
        AiChatNoticeOrder Order = AiChatNoticeOrder::AfterWaitingMessages
    );
    void AddNote(AiChatEntryKind Kind, std::string Text);
    void Interrupt();
    void AnswerPermission(std::size_t EntryIndex, std::string_view OptionId);
    [[nodiscard]] bool IsWaitingForPermission() const noexcept;
    void SetMode(std::string_view ModeId);

    u32 Poll();
    void ApplyOutputLine(std::string_view Line);

    [[nodiscard]] bool IsRunning() const noexcept;
    [[nodiscard]] bool IsBusy() const noexcept;
    [[nodiscard]] bool IsAnswering() const noexcept;
    void SetHoldQueuedTurns(bool Hold);
    [[nodiscard]] std::vector<std::string> GetQueuedPersonMessages() const;
    [[nodiscard]] const std::vector<AiChatEntry>& GetEntries() const noexcept;
    [[nodiscard]] u64 GetEntriesRevision() const noexcept;
    [[nodiscard]] const std::string& GetSessionId() const noexcept;
    [[nodiscard]] const std::string& GetAgentTitle() const noexcept;
    [[nodiscard]] const std::vector<AiChatMode>& GetModes() const noexcept;
    [[nodiscard]] const std::string& GetCurrentModeId() const noexcept;
    // Nothing until the agent reports it.
    [[nodiscard]] std::optional<AiChatContextUse> TryGetContextUse() const noexcept;
    void ClearEntries() noexcept;

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::agent

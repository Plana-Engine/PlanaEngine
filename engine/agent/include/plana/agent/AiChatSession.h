#pragma once

#include <memory>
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

struct AiChatMcpServer {
    std::string Name;
    std::string Command;  // absolute path
    std::vector<std::string> Arguments;
};

[[nodiscard]] AiChatMcpServer MakeEngineMcpServer(std::string_view Python, std::string_view RelayScript, u16 Port);

struct AiChatConfig {
    AiChatAgentConfig Agent;
    std::string WorkingDirectory;
    std::vector<AiChatMcpServer> McpServers;
    std::string ResumeSessionId;
    std::string Instructions;
};

enum class AiChatEntryKind : u8 {
    User,  // what the person typed
    Assistant,  // AI reply text (grows while it streams)
    ToolCall,  // a tool the AI called: Text = title, Detail = compact input JSON
    ToolResult,  // what that tool returned: Detail = shortened output, IsError when it failed
    Status,  // connection and turn state notes
    Error,  // agent error output or a failed turn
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
};

struct AiChatMode {
    std::string Id;
    std::string Name;
};

// BeforeWaitingMessages: the AI needs the notice to answer what the person wrote meanwhile (a build result).
enum class AiChatNoticeOrder : u8 {
    AfterWaitingMessages,
    BeforeWaitingMessages,
};

[[nodiscard]] std::string StripAiChatContextLines(std::string_view Text);

// One AI conversation backed by an ACP agent child process. Owner-thread only: call Poll() once per frame to turn the
// agent's messages into entries; Send() queues a user turn (turns are sent one at a time).
class AiChatSession {
public:
    AiChatSession();
    ~AiChatSession();

    AiChatSession(const AiChatSession&) = delete;
    AiChatSession& operator=(const AiChatSession&) = delete;

    [[nodiscard]] core::Result<void> Start(const AiChatConfig& Config);
    void Stop();

    [[nodiscard]] bool Send(std::string_view UserText, std::string_view ContextHeader = {});
    [[nodiscard]] bool SendEngineNotice(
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
    void ClearEntries() noexcept;

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::agent

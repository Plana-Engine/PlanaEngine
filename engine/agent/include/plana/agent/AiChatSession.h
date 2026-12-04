#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Types.h"
#include "plana/platform/Process.h"

namespace plana::agent {

// How DevTools starts the local Claude Code CLI for its AI chat. The CLI runs as a child process in print mode with
// stream-json input and output (one JSON message per line), so one process carries the whole conversation.
struct AiChatConfig {
    // Claude Code executable. A bare name is searched on PATH (`claude`, on Windows also `claude.exe`/`claude.cmd`).
    std::string ExecutablePath = "claude";
    // Arguments placed before the generated ones (tests use this to run a fake CLI script).
    std::vector<std::string> LeadingArguments;
    // Directory the CLI works in: the engine repository, so it reads AGENTS.md and can edit and build the code.
    std::string WorkingDirectory;
    // `--mcp-config` file that points the CLI at this engine's MCP bridge (WriteAiChatMcpConfig).
    std::string McpConfigPath;
    // Conversation to continue (`--resume`); empty starts a new one.
    std::string ResumeSessionId;
    // Extra system prompt text (`--append-system-prompt`).
    std::string AppendSystemPrompt;
    // Tools that run without asking (`--allowedTools`).
    std::vector<std::string> AllowedTools;
    // `--permission-mode`: file edits inside WorkingDirectory are accepted without asking.
    std::string PermissionMode = "acceptEdits";
    // Any other tool use is asked in the chat (`--permission-prompt-tool stdio`): a PermissionRequest entry that
    // the person answers with AnswerPermission. When false the CLI's own default applies.
    bool AskPermissionInChat = true;
};

enum class AiChatEntryKind : u8 {
    User,  // what the person typed
    Assistant,  // AI reply text (grows while it streams)
    ToolCall,  // a tool the AI called: Text = display name, Detail = compact input JSON
    ToolResult,  // what that tool returned: Detail = shortened output, IsError when it failed
    Status,  // connection and turn state notes
    Error,  // CLI error output or a failed turn
    // The AI wants to run a tool outside the allowed list: Text = display name, Detail = what it would do.
    // The turn waits until AnswerPermission answers it.
    PermissionRequest,
};

struct AiChatEntry {
    AiChatEntryKind Kind = AiChatEntryKind::Status;
    std::string Text;
    std::string Detail;
    bool IsError = false;
    // PermissionRequest only: the CLI's request id, whether it was answered and how.
    std::string RequestId;
    bool Answered = false;
    bool Allowed = false;
};

// Arguments for the CLI: stream-json in/out with partial messages, MCP config, resume, permissions, prompt.
[[nodiscard]] platform::ProcessLaunchRequest BuildAiChatLaunchRequest(const AiChatConfig& Config);

// Writes the `--mcp-config` JSON that starts `<PlanaExecutable> --mcp --connect-port <Port>` as MCP server "plana"
// (the remote bridge finds the connection token itself). Returns false with OutError when the file cannot be written.
[[nodiscard]] bool WriteAiChatMcpConfig(
    std::string_view OutputPath,
    std::string_view PlanaExecutable,
    u16 Port,
    std::string& OutError
);

// One AI conversation backed by a Claude Code child process. Owner-thread only: call Poll() once per frame to turn
// the CLI's output into entries; Send() queues a user turn (the CLI answers turns in order).
class AiChatSession {
public:
    AiChatSession();
    ~AiChatSession();

    AiChatSession(const AiChatSession&) = delete;
    AiChatSession& operator=(const AiChatSession&) = delete;

    // Starts the CLI. On failure an Error entry explains why (CLI not installed, cannot start).
    [[nodiscard]] bool Start(const AiChatConfig& Config, std::string& OutError);
    // Kills the CLI. The conversation stays on disk and can be resumed with its session id.
    void Stop();

    // Sends one user turn. ContextHeader (engine state such as scene and selection) goes before the text for the AI
    // but is not shown in the entry list. False when the CLI is not running.
    [[nodiscard]] bool Send(std::string_view UserText, std::string_view ContextHeader = {});
    // Sends an engine message (not typed by the person, e.g. a rebuild result) as a user turn; shown as a Status
    // entry instead of a User entry.
    [[nodiscard]] bool SendEngineNotice(std::string_view NoticeText, std::string_view ContextHeader = {});
    // Adds a local note to the entry list without sending anything (Status or Error).
    void AddNote(AiChatEntryKind Kind, std::string Text);
    // Asks the CLI to stop the running turn.
    void Interrupt();
    // Answers the PermissionRequest entry at EntryIndex; ignored for any other entry or one already answered.
    void AnswerPermission(std::size_t EntryIndex, bool Allow);
    // True while a PermissionRequest is unanswered.
    [[nodiscard]] bool IsWaitingForPermission() const noexcept;

    // Reads new CLI output; returns the number of output lines handled.
    u32 Poll();
    // Applies one stream-json output line (Poll uses this; tests feed lines directly).
    void ApplyOutputLine(std::string_view Line);

    [[nodiscard]] bool IsRunning() const noexcept;
    // True from Send() until the CLI reports the end of that turn.
    [[nodiscard]] bool IsBusy() const noexcept;
    [[nodiscard]] const std::vector<AiChatEntry>& GetEntries() const noexcept;
    // Claude Code session id reported by the CLI (for `--resume`); empty until the first message.
    [[nodiscard]] const std::string& GetSessionId() const noexcept;
    // Model name reported by the CLI at start; empty until known.
    [[nodiscard]] const std::string& GetModel() const noexcept;
    void ClearEntries() noexcept;

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::agent

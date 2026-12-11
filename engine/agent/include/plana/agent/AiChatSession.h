#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/platform/Process.h"

namespace plana::agent {

// One AI coding agent the DevTools chat can talk to. Every agent speaks the Agent Client Protocol (ACP: JSON-RPC 2.0,
// one message per line on stdin/stdout), natively or through an adapter, so the chat does not depend on one vendor.
struct AiChatAgentConfig {
    // Stable key saved with the conversation ("claude", "codex", "gemini" or a custom one).
    std::string Id;
    std::string DisplayName;
    // Commands tried in order until one is found on PATH (an installed adapter first, then `npx -y <package>`).
    // Each command is the executable followed by its arguments.
    std::vector<std::vector<std::string>> Commands;
    // Session mode ids picked when the agent offers them, first match wins (file edits without asking).
    std::vector<std::string> PreferredModeIds;
    // Shown when no command is found or the agent asks for a login.
    std::string SetupHint;
};

// Claude Code, Codex (ChatGPT) and Gemini CLI.
[[nodiscard]] std::vector<AiChatAgentConfig> GetBuiltinAiChatAgents();
// The built-in agents plus those in an agents JSON file ({"agents": [{"id", "display_name", "commands",
// "preferred_mode_ids", "setup_hint"}]}); an entry with a built-in id replaces it. A missing file is not an error
// (the built-in agents); a malformed one is an InvalidData error naming the file.
[[nodiscard]] core::Result<std::vector<AiChatAgentConfig>> LoadAiChatAgents(std::string_view AgentsFilePath);

// A stdio MCP server the agent starts for this chat (ACP `mcpServers` entry).
struct AiChatMcpServer {
    std::string Name;
    std::string Command;  // absolute path
    std::vector<std::string> Arguments;
};

// The engine's MCP server, named "plana": `<Python> -B <RelayScript> --port <Port>`, the relay
// (scripts/plana_mcp.py) to this engine's agent server, which holds no engine file open while it runs.
[[nodiscard]] AiChatMcpServer MakeEngineMcpServer(std::string_view Python, std::string_view RelayScript, u16 Port);

struct AiChatConfig {
    AiChatAgentConfig Agent;
    // Directory the agent works in: the engine repository, so it reads AGENTS.md and can edit and build the code.
    std::string WorkingDirectory;
    std::vector<AiChatMcpServer> McpServers;
    // Conversation to continue (ACP session/load or session/resume); empty starts a new one.
    std::string ResumeSessionId;
    // Put before the first message of a new conversation (how the agent should work inside DevTools).
    std::string Instructions;
};

enum class AiChatEntryKind : u8 {
    User,  // what the person typed
    Assistant,  // AI reply text (grows while it streams)
    ToolCall,  // a tool the AI called: Text = title, Detail = compact input JSON
    ToolResult,  // what that tool returned: Detail = shortened output, IsError when it failed
    Status,  // connection and turn state notes
    Error,  // agent error output or a failed turn
    // The agent asks before running a tool: Text = title, Detail = what it would do, Choices = the answers it
    // offers. The turn waits until AnswerPermission answers it.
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
    // PermissionRequest only: the options, whether it was answered and the chosen option's name.
    std::vector<AiChatPermissionChoice> Choices;
    bool Answered = false;
    std::string AnswerName;
};

// A session mode the agent offers (e.g. "Ask before edits", "Accept edits").
struct AiChatMode {
    std::string Id;
    std::string Name;
};

// Removes the `[Plana DevTools ...]` lines the chat puts before a message, for showing a replayed message.
[[nodiscard]] std::string StripAiChatContextLines(std::string_view Text);

// One AI conversation backed by an ACP agent child process. Owner-thread only: call Poll() once per frame to turn the
// agent's messages into entries; Send() queues a user turn (turns are sent one at a time).
class AiChatSession {
public:
    AiChatSession();
    ~AiChatSession();

    AiChatSession(const AiChatSession&) = delete;
    AiChatSession& operator=(const AiChatSession&) = delete;

    // Starts the agent and opens (or continues) the conversation. On failure an Error entry explains why.
    [[nodiscard]] core::Result<void> Start(const AiChatConfig& Config);
    // Kills the agent. The agent keeps the conversation and can continue it with its session id.
    void Stop();

    // Sends one user turn. ContextHeader (engine state such as scene and selection) goes before the text for the AI
    // but is not shown in the entry list. False when the agent is not running.
    [[nodiscard]] bool Send(std::string_view UserText, std::string_view ContextHeader = {});
    // Sends an engine message (not typed by the person, e.g. a rebuild result) as a user turn; shown as a Status
    // entry instead of a User entry.
    [[nodiscard]] bool SendEngineNotice(std::string_view NoticeText, std::string_view ContextHeader = {});
    // Adds a local note to the entry list without sending anything (Status or Error).
    void AddNote(AiChatEntryKind Kind, std::string Text);
    // Cancels the running turn and any queued ones (ACP session/cancel).
    void Interrupt();
    // Answers the PermissionRequest entry at EntryIndex with one of its options; ignored for any other entry or one
    // already answered.
    void AnswerPermission(std::size_t EntryIndex, std::string_view OptionId);
    // True while a PermissionRequest is unanswered.
    [[nodiscard]] bool IsWaitingForPermission() const noexcept;
    // Switches the session mode (ACP session/set_mode); ignored for a mode the agent did not offer.
    void SetMode(std::string_view ModeId);

    // Reads new agent output; returns the number of messages handled.
    u32 Poll();
    // Applies one JSON-RPC line from the agent (Poll uses this; tests feed lines directly).
    void ApplyOutputLine(std::string_view Line);

    [[nodiscard]] bool IsRunning() const noexcept;
    // True from Send() until the agent answers that turn (and while the conversation is still opening).
    [[nodiscard]] bool IsBusy() const noexcept;
    // True while the agent works on a turn (queued turns that have not started do not count).
    [[nodiscard]] bool IsAnswering() const noexcept;
    // While held, queued turns wait after the running turn ends (a rebuild and restart carries them over); releasing
    // sends the next one.
    void SetHoldQueuedTurns(bool Hold);
    // The person's messages still waiting to be sent, oldest first (engine notices left out).
    [[nodiscard]] std::vector<std::string> GetQueuedPersonMessages() const;
    [[nodiscard]] const std::vector<AiChatEntry>& GetEntries() const noexcept;
    // ACP session id of the open conversation; empty until the agent created it.
    [[nodiscard]] const std::string& GetSessionId() const noexcept;
    // Agent name and version reported at start ("Claude Agent 0.114.0"); empty until known.
    [[nodiscard]] const std::string& GetAgentTitle() const noexcept;
    [[nodiscard]] const std::vector<AiChatMode>& GetModes() const noexcept;
    [[nodiscard]] const std::string& GetCurrentModeId() const noexcept;
    void ClearEntries() noexcept;

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::agent

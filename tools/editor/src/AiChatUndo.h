#pragma once

#include <filesystem>
#include <future>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "plana/agent/AiChatCodeCheckpoint.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::editor {

class EditorShell;

// Who the chat's agent is among the agent sessions (EditSource).
inline constexpr std::string_view AiChatSessionId = "ai_chat";

struct UndoneAiChatReply {
    std::string Summary;
    std::vector<std::string> Problems;
    // C++ files changed back, so the engine that runs no longer matches them.
    bool NeedsRebuild = false;
};

// What the AI Chat's Undo button takes back: the world edits and the changed files of each reply. The files are looked
// through with git on another thread, so a reply begins once PrepareReply says that its state before is kept.
class AiChatUndo {
public:
    // InRepositoryRoot is empty outside an engine repository: only world edits are undone then. InDirectory holds the
    // kept copies.
    AiChatUndo(
        agent::EditorCommandRegistry& InCommands,
        EditorShell& InShell,
        std::filesystem::path InRepositoryRoot,
        std::filesystem::path InDirectory
    );
    ~AiChatUndo();

    AiChatUndo(const AiChatUndo&) = delete;
    AiChatUndo& operator=(const AiChatUndo&) = delete;

    // Takes over the replies of the run before, the one that a crash cut off included.
    void ContinueSaved();
    void Forget();

    void Update();
    // True once the files are kept as they are before the reply.
    [[nodiscard]] bool PrepareReply();
    // The reply that was prepared does not come.
    void DropPreparedReply();
    void BeginReply();
    void EndReply();
    [[nodiscard]] bool IsReplyOpen() const noexcept {
        return Phase == ReplyPhase::Open;
    }
    // Files are compared on the other thread.
    [[nodiscard]] bool IsWorking() const noexcept {
        return Phase == ReplyPhase::Preparing || Phase == ReplyPhase::Ending;
    }

    [[nodiscard]] bool CanUndo() const;
    // What the next undo takes back, or why it does not.
    [[nodiscard]] std::string Describe() const;
    // The files the next undo changes; empty when it changes none.
    [[nodiscard]] std::vector<std::string> ListFiles() const;
    [[nodiscard]] UndoneAiChatReply Undo();

private:
    enum class ReplyPhase : u8 { None, Preparing, Prepared, Open, Ending };
    // One reply that changed something: its world edits are the undo steps of Group, its files are in Code.
    struct Reply {
        u64 Group = 0;
        std::optional<agent::AiChatCodeCheckpoint> Code;
        // Its world edits were taken back from under later edits, so its steps are still listed.
        bool WorldReverted = false;
    };

    void EndWorldEdits();
    // Keeps what was edited after the reply.
    void TakeBackWorldEdits(Reply& Of, std::vector<std::string>& Done, std::vector<std::string>& Problems);
    void KeepFilesWrittenByPerson();
    void StartEnding(const agent::AiChatCodeCheckpoint& Code);
    void AddReply(Reply Ended);
    void Save();
    void DeleteCopies(const agent::AiChatCodeCheckpoint& Checkpoint) const;
    // False once its steps were undone with Ctrl+Z.
    [[nodiscard]] bool HasWorldEdits(const Reply& Of) const;
    // The newest reply with anything left to undo.
    [[nodiscard]] const Reply* TryGetNext() const;
    // What the reply changed in the world was edited again later.
    [[nodiscard]] bool IsUnderNewerEdit(const Reply& Of) const;

    agent::EditorCommandRegistry& Commands;
    EditorShell& Shell;
    std::filesystem::path RepositoryRoot;
    std::filesystem::path Directory;
    std::vector<Reply> Replies;
    ReplyPhase Phase = ReplyPhase::None;
    u64 OpenGroup = 0;
    bool LastReplyChangedNothing = false;
    std::optional<agent::AiChatCodeCheckpoint> OpenCode;
    // Written by the person while the other thread worked on OpenCode.
    std::vector<std::string> PersonsFiles;
    std::future<core::Result<agent::AiChatCodeCheckpoint>> Work;
    u64 NextCheckpointNumber = 1;
};

}  // namespace plana::editor

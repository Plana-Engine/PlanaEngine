#pragma once

#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::agent {

enum class AiChatFileBefore : u8 {
    Committed,
    SavedCopy,
    DidNotExist,
};

struct AiChatChangedFile {
    std::string Path;
    AiChatFileBefore Origin = AiChatFileBefore::Committed;
    std::string HashAfter;
};

struct AiChatCodeCheckpoint {
    std::string RepositoryRoot;
    std::string StorageDirectory;
    std::string HeadBefore;
    bool HeadMoved = false;
    struct DirtyFile {
        std::string Path;
        bool Exists = false;
        std::string Hash;
    };
    std::vector<DirtyFile> DirtyBefore;
    // A folder ends in '/' and stands for all it holds.
    std::set<std::string> IgnoredBefore;
    std::vector<AiChatChangedFile> Changed;
    // FinishAiChatCodeCheckpoint has compared the files with the ones before the reply.
    bool Finished = false;
};

struct AiChatCodeUndoResult {
    std::vector<std::string> Restored;
    std::vector<std::string> Skipped;
    std::vector<std::string> Problems;
    bool NeedsRebuild = false;
};

[[nodiscard]] bool IsRebuildFile(std::string_view RepositoryRelativePath);

[[nodiscard]] core::Result<AiChatCodeCheckpoint> BeginAiChatCodeCheckpoint(
    std::string_view RepositoryRoot,
    std::string_view StorageDirectory
);

// The person wrote this file since the reply began: what it holds now is theirs, so an undo goes back to that.
[[nodiscard]] core::Result<void> KeepPersonsFile(AiChatCodeCheckpoint& Checkpoint, std::string_view PhysicalPath);

[[nodiscard]] core::Result<void> FinishAiChatCodeCheckpoint(AiChatCodeCheckpoint& Checkpoint);

[[nodiscard]] AiChatCodeUndoResult UndoAiChatCodeCheckpoint(const AiChatCodeCheckpoint& Checkpoint);

[[nodiscard]] core::Result<std::vector<AiChatCodeCheckpoint>> ReadAiChatCodeCheckpoints(std::string_view Directory);
[[nodiscard]] core::Result<void> WriteAiChatCodeCheckpoints(
    std::string_view Directory,
    const std::vector<AiChatCodeCheckpoint>& Checkpoints
);

}  // namespace plana::agent

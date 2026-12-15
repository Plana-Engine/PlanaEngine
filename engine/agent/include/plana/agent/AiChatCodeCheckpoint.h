#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::agent {

enum class AiChatFileOrigin : u8 {
    Committed,  // unchanged from the last commit: undo restores it from git
    Saved,  // changed but not committed: undo copies back the saved copy
    Missing,  // did not exist: undo deletes it
};

struct AiChatChangedFile {
    std::string Path;  // repository-relative, '/' separated
    AiChatFileOrigin Origin = AiChatFileOrigin::Committed;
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
    std::vector<AiChatChangedFile> Changed;
};

struct AiChatCodeUndoResult {
    std::vector<std::string> Restored;
    std::vector<std::string> Skipped;
    std::vector<std::string> Problems;
    // A restored file needs a rebuild (C++ source, header or CMake file).
    bool NeedsRebuild = false;
};

// True for files whose change needs a C++ rebuild: .cpp .h .hpp .inl .ixx, CMakeLists.txt, .cmake, CMakePresets.json,
// vcpkg.json.
[[nodiscard]] bool IsRebuildFile(std::string_view RepositoryRelativePath);

[[nodiscard]] core::Result<AiChatCodeCheckpoint> BeginAiChatCodeCheckpoint(
    std::string_view RepositoryRoot,
    std::string_view StorageDirectory
);

[[nodiscard]] core::Result<void> FinishAiChatCodeCheckpoint(AiChatCodeCheckpoint& Checkpoint);

[[nodiscard]] AiChatCodeUndoResult UndoAiChatCodeCheckpoint(const AiChatCodeCheckpoint& Checkpoint);

[[nodiscard]] std::vector<AiChatCodeCheckpoint> ReadAiChatCodeCheckpoints(std::string_view Directory);
[[nodiscard]] core::Result<void> WriteAiChatCodeCheckpoints(
    std::string_view Directory,
    const std::vector<AiChatCodeCheckpoint>& Checkpoints
);

}  // namespace plana::agent

#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Types.h"

namespace plana::agent {

// How a file looked when an AI chat turn began.
enum class AiChatFileOrigin : u8 {
    Committed,  // unchanged from the last commit: undo restores it from git
    Saved,  // changed but not committed: undo copies back the saved copy
    Missing,  // did not exist: undo deletes it
};

struct AiChatChangedFile {
    std::string Path;  // repository-relative, '/' separated
    AiChatFileOrigin Origin = AiChatFileOrigin::Committed;
    // Content hash when the turn ended (empty when the turn deleted the file); undo leaves a file alone when it
    // changed again after the turn.
    std::string HashAfter;
};

// The files one AI chat turn changed inside the engine repository, so the chat can put them back. Files the
// repository ignores (build output, local content) are not tracked. A turn that made git commits is not undone.
struct AiChatCodeCheckpoint {
    std::string RepositoryRoot;
    // Directory that holds this checkpoint's copies of files that were changed but not committed when it began.
    std::string StorageDirectory;
    std::string HeadBefore;
    bool HeadMoved = false;
    // Every file not matching the last commit when the turn began: path -> saved copy name and hash.
    struct DirtyFile {
        std::string Path;
        bool Exists = false;
        std::string Hash;
    };
    std::vector<DirtyFile> DirtyBefore;
    // Filled by FinishAiChatCodeCheckpoint.
    std::vector<AiChatChangedFile> Changed;
};

struct AiChatCodeUndoResult {
    std::vector<std::string> Restored;
    // Files changed again after the turn: left as they are.
    std::vector<std::string> Skipped;
    std::vector<std::string> Problems;
    // A restored file needs a rebuild (C++ source, header or CMake file).
    bool NeedsRebuild = false;
};

// Content hash used to tell whether a file changed (FNV-1a 64 of the bytes, hex). Empty for a missing file.
[[nodiscard]] std::string HashFileForCheckpoint(const std::string& PhysicalPath);

// True for files whose change needs a C++ rebuild: .cpp .h .hpp .inl .ixx, CMakeLists.txt, .cmake, CMakePresets.json,
// vcpkg.json.
[[nodiscard]] bool IsRebuildFile(std::string_view RepositoryRelativePath);

// Records the repository state before a turn: HEAD and a copy of every file `git status` lists. Fails when git or
// the repository is missing (the chat then cannot undo code changes).
[[nodiscard]] bool BeginAiChatCodeCheckpoint(
    std::string_view RepositoryRoot,
    std::string_view StorageDirectory,
    AiChatCodeCheckpoint& OutCheckpoint,
    std::string& OutError
);

// Finds the files the turn changed (git status again, then content hashes).
[[nodiscard]] bool FinishAiChatCodeCheckpoint(AiChatCodeCheckpoint& Checkpoint, std::string& OutError);

// Puts the changed files back as they were before the turn.
[[nodiscard]] AiChatCodeUndoResult UndoAiChatCodeCheckpoint(const AiChatCodeCheckpoint& Checkpoint);

// Checkpoints kept on disk (`<directory>/checkpoints.json`), so an undo still works after the chat's rebuild and
// restart. Missing or malformed files read as none.
[[nodiscard]] std::vector<AiChatCodeCheckpoint> ReadAiChatCodeCheckpoints(std::string_view Directory);
[[nodiscard]] bool WriteAiChatCodeCheckpoints(
    std::string_view Directory,
    const std::vector<AiChatCodeCheckpoint>& Checkpoints,
    std::string& OutError
);

}  // namespace plana::agent

#include "plana/agent/AiChatCodeCheckpoint.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <set>
#include <sstream>
#include <thread>
#include <utility>

#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/platform/ChildProcess.h"
#include "plana/platform/FileUtility.h"

namespace plana::agent {

namespace {

constexpr std::chrono::seconds GitTimeout{30};

[[nodiscard]] core::Result<std::vector<std::string>> RunGit(
    std::string_view RepositoryRoot,
    std::vector<std::string> Arguments
) {
    const std::string Git = platform::FindExecutableOnPath("git");
    if (Git.empty()) {
        return core::Fail(core::ErrorCode::NotFound, "git is not on PATH");
    }
    Arguments.insert(Arguments.begin(), {"-c", "core.quotepath=off"});
    platform::ChildProcess Process;
    if (core::Result<void> Started = Process.Start(
            platform::ProcessLaunchRequest{.ExecutablePath = Git, .Arguments = Arguments},
            RepositoryRoot
        );
        !Started) {
        return core::Fail(std::move(Started).error());
    }
    std::vector<std::string> OutLines;
    std::vector<std::string> ErrorLines;
    const auto Deadline = std::chrono::steady_clock::now() + GitTimeout;
    std::optional<i32> ExitCode;
    while (true) {
        for (std::string& Line : Process.TakeOutputLines()) {
            OutLines.push_back(std::move(Line));
        }
        for (std::string& Line : Process.TakeErrorLines()) {
            ErrorLines.push_back(std::move(Line));
        }
        ExitCode = Process.GetExitCode();
        if (ExitCode.has_value()) {
            break;
        }
        if (std::chrono::steady_clock::now() > Deadline) {
            Process.Terminate();
            return core::Fail(core::ErrorCode::Cancelled, "git did not finish in time");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    for (std::string& Line : Process.TakeOutputLines()) {
        OutLines.push_back(std::move(Line));
    }
    if (*ExitCode != 0) {
        std::string Message = std::format("git {} failed", Arguments[2]);
        for (const std::string& Line : Process.TakeErrorLines()) {
            ErrorLines.push_back(Line);
        }
        if (!ErrorLines.empty()) {
            Message += ": " + ErrorLines.front();
        }
        return core::Fail(core::ErrorCode::IoFailed, std::move(Message));
    }
    return OutLines;
}

[[nodiscard]] std::string UnquoteGitPath(std::string_view Text) {
    if (Text.size() < 2u || Text.front() != '"' || Text.back() != '"') {
        return std::string(Text);
    }
    Text = Text.substr(1u, Text.size() - 2u);
    std::string Out;
    for (usize Index = 0; Index < Text.size(); ++Index) {
        const char Character = Text[Index];
        if (Character != '\\' || Index + 1u >= Text.size()) {
            Out.push_back(Character);
            continue;
        }
        const char Next = Text[++Index];
        if (Next >= '0' && Next <= '7' && Index + 2u < Text.size()) {
            const auto Digit = [](char Value) {
                return static_cast<u32>(Value - '0');
            };
            const u32 Byte = (Digit(Next) << 6u) | (Digit(Text[Index + 1u]) << 3u) | Digit(Text[Index + 2u]);
            Out.push_back(static_cast<char>(Byte & 0xFFu));
            Index += 2u;
        } else if (Next == 't') {
            Out.push_back('\t');
        } else if (Next == 'n') {
            Out.push_back('\n');
        } else {
            Out.push_back(Next);
        }
    }
    return Out;
}

struct GitStatus {
    // Files that differ from the last commit, and files git does not track.
    std::set<std::string> Changed;
    // A folder ends in '/' and stands for all it holds.
    std::set<std::string> Ignored;
};

[[nodiscard]] core::Result<GitStatus> ReadStatus(std::string_view RepositoryRoot) {
    core::Result<std::vector<std::string>> Lines = RunGit(
        RepositoryRoot,
        {"status", "--porcelain=v1", "--untracked-files=all", "--ignored=matching", "--no-renames"}
    );
    if (!Lines) {
        return core::Fail(std::move(Lines).error());
    }
    GitStatus Status;
    for (const std::string& Line : *Lines) {
        if (Line.size() >= 4u) {
            (Line.starts_with("!!") ? Status.Ignored : Status.Changed)
                .insert(UnquoteGitPath(std::string_view(Line).substr(3u)));
        }
    }
    return Status;
}

[[nodiscard]] bool WasIgnored(const std::set<std::string>& Ignored, const std::string& Path) {
    return std::ranges::any_of(Ignored, [&Path](const std::string& Entry) {
        return Path == Entry || (Entry.ends_with('/') && Path.starts_with(Entry));
    });
}

[[nodiscard]] core::Result<std::string> ReadHead(std::string_view RepositoryRoot) {
    core::Result<std::vector<std::string>> Lines = RunGit(RepositoryRoot, {"rev-parse", "HEAD"});
    if (!Lines) {
        return core::Fail(std::move(Lines).error());
    }
    return Lines->empty() ? std::string{} : std::move(Lines->front());
}

[[nodiscard]] core::Result<std::set<std::string>> ListCommittedFiles(
    std::string_view RepositoryRoot,
    const std::string& Commit
) {
    core::Result<std::vector<std::string>> Lines =
        RunGit(RepositoryRoot, {"ls-tree", "-r", "--full-tree", "--name-only", Commit});
    if (!Lines) {
        return core::Fail(std::move(Lines).error());
    }
    std::set<std::string> Files;
    for (const std::string& Line : *Lines) {
        Files.insert(UnquoteGitPath(Line));
    }
    return Files;
}

[[nodiscard]] std::filesystem::path PhysicalPath(std::string_view RepositoryRoot, std::string_view RelativePath) {
    return platform::Utf8ToPath(RepositoryRoot) / platform::Utf8ToPath(RelativePath);
}

// Nothing for what is not a file: a missing path, a folder, a link to a folder.
[[nodiscard]] std::string HashPath(const std::filesystem::path& Path) {
    std::error_code FileError;
    if (!std::filesystem::is_regular_file(Path, FileError)) {
        return {};
    }
    std::ifstream Stream(Path, std::ios::binary);
    if (!Stream.is_open()) {
        return {};
    }
    u64 Hash = 14695981039346656037ULL;
    std::array<char, 65536> Buffer{};
    while (Stream) {
        Stream.read(Buffer.data(), static_cast<std::streamsize>(Buffer.size()));
        const std::streamsize Count = Stream.gcount();
        for (std::streamsize Index = 0; Index < Count; ++Index) {
            Hash ^= static_cast<u8>(Buffer[static_cast<usize>(Index)]);
            Hash *= 1099511628211ULL;
        }
    }
    return std::format("{:016x}", Hash);
}

[[nodiscard]] std::filesystem::path SavedCopyPath(const AiChatCodeCheckpoint& Checkpoint, usize Index) {
    return platform::Utf8ToPath(Checkpoint.StorageDirectory) / std::format("file_{}", Index);
}

[[nodiscard]] const char* OriginName(AiChatFileOrigin Origin) {
    switch (Origin) {
        case AiChatFileOrigin::Committed:
            return "committed";
        case AiChatFileOrigin::Saved:
            return "saved";
        case AiChatFileOrigin::Missing:
            return "missing";
    }
    return "committed";
}

[[nodiscard]] AiChatFileOrigin ParseOrigin(std::string_view Name) {
    if (Name == "saved") {
        return AiChatFileOrigin::Saved;
    }
    if (Name == "missing") {
        return AiChatFileOrigin::Missing;
    }
    return AiChatFileOrigin::Committed;
}

// What an undo brings back for this file is what it holds now.
[[nodiscard]] core::Result<void> KeepAsBefore(AiChatCodeCheckpoint& Checkpoint, const std::string& Path) {
    const std::filesystem::path Physical = PhysicalPath(Checkpoint.RepositoryRoot, Path);
    auto Kept = std::ranges::find(Checkpoint.DirtyBefore, Path, &AiChatCodeCheckpoint::DirtyFile::Path);
    if (Kept == Checkpoint.DirtyBefore.end()) {
        Kept = Checkpoint.DirtyBefore.insert(Kept, {.Path = Path});
    }
    std::error_code FileError;
    Kept->Exists = std::filesystem::is_regular_file(Physical, FileError);
    Kept->Hash = Kept->Exists ? HashPath(Physical) : std::string();
    const auto Index = static_cast<usize>(Kept - Checkpoint.DirtyBefore.begin());
    if (Kept->Exists &&
        !std::filesystem::copy_file(
            Physical,
            SavedCopyPath(Checkpoint, Index),
            std::filesystem::copy_options::overwrite_existing,
            FileError
        )) {
        return core::Fail(
            core::ErrorCode::IoFailed,
            std::format("cannot keep a copy of '{}': {}", Path, FileError.message())
        );
    }
    return {};
}

}  // namespace

namespace {

// An undo reads the kept copies of the files that the reply changed; the others only take disk space.
void DeleteUnneededCopies(const AiChatCodeCheckpoint& Checkpoint) {
    for (usize Index = 0; Index < Checkpoint.DirtyBefore.size(); ++Index) {
        if (!std::ranges::contains(Checkpoint.Changed, Checkpoint.DirtyBefore[Index].Path, &AiChatChangedFile::Path)) {
            std::error_code FileError;
            std::filesystem::remove(SavedCopyPath(Checkpoint, Index), FileError);
        }
    }
}

}  // namespace

bool IsRebuildFile(std::string_view RepositoryRelativePath) {
    const std::filesystem::path Path = platform::Utf8ToPath(RepositoryRelativePath);
    const std::string FileName = Path.filename().string();
    if (FileName == "CMakeLists.txt" || FileName == "CMakePresets.json" || FileName == "vcpkg.json") {
        return true;
    }
    const std::string Extension = Path.extension().string();
    return Extension == ".cpp" || Extension == ".h" || Extension == ".hpp" || Extension == ".inl" ||
        Extension == ".ixx" || Extension == ".cmake";
}

core::Result<AiChatCodeCheckpoint> BeginAiChatCodeCheckpoint(
    std::string_view RepositoryRoot,
    std::string_view StorageDirectory
) {
    AiChatCodeCheckpoint OutCheckpoint{};
    OutCheckpoint.RepositoryRoot = std::string(RepositoryRoot);
    OutCheckpoint.StorageDirectory = std::string(StorageDirectory);

    core::Result<GitStatus> Status = ReadStatus(RepositoryRoot);
    if (!Status) {
        return core::Fail(std::move(Status).error());
    }
    core::Result<std::string> Head = ReadHead(RepositoryRoot);
    if (!Head) {
        return core::Fail(std::move(Head).error());
    }
    OutCheckpoint.HeadBefore = *std::move(Head);
    OutCheckpoint.IgnoredBefore = std::move(Status->Ignored);
    std::error_code FileError;
    const std::filesystem::path Storage = platform::Utf8ToPath(OutCheckpoint.StorageDirectory);
    std::filesystem::remove_all(Storage, FileError);
    std::filesystem::create_directories(Storage, FileError);
    if (FileError) {
        return core::Fail(
            core::ErrorCode::IoFailed,
            std::format("cannot create '{}': {}", OutCheckpoint.StorageDirectory, FileError.message())
        );
    }
    for (const std::string& Path : Status->Changed) {
        if (core::Result<void> Kept = KeepAsBefore(OutCheckpoint, Path); !Kept) {
            return core::Fail(std::move(Kept).error());
        }
    }
    return OutCheckpoint;
}

core::Result<void> KeepPersonsFile(AiChatCodeCheckpoint& Checkpoint, std::string_view PhysicalPath) {
    std::error_code Error;
    const std::filesystem::path Relative = std::filesystem::relative(
        platform::Utf8ToPath(PhysicalPath),
        platform::Utf8ToPath(Checkpoint.RepositoryRoot),
        Error
    );
    if (Error || Relative.empty() || *Relative.begin() == "..") {
        return {};  // not in the repository, so no undo touches it
    }
    const std::string Path = platform::PathToUtf8(Relative);
    std::erase_if(Checkpoint.Changed, [&Path](const AiChatChangedFile& File) {
        return File.Path == Path;
    });
    return KeepAsBefore(Checkpoint, Path);
}

core::Result<void> FinishAiChatCodeCheckpoint(AiChatCodeCheckpoint& Checkpoint) {
    Checkpoint.Changed.clear();
    const core::Result<std::string> Head = ReadHead(Checkpoint.RepositoryRoot);
    if (!Head) {
        return core::Fail(Head.error());
    }
    Checkpoint.HeadMoved = *Head != Checkpoint.HeadBefore;
    if (Checkpoint.HeadMoved) {
        Checkpoint.Finished = true;
        return {};
    }
    const core::Result<GitStatus> After = ReadStatus(Checkpoint.RepositoryRoot);
    if (!After) {
        return core::Fail(After.error());
    }
    const core::Result<std::set<std::string>> Committed =
        ListCommittedFiles(Checkpoint.RepositoryRoot, Checkpoint.HeadBefore);
    if (!Committed) {
        return core::Fail(Committed.error());
    }

    std::set<std::string> Candidates;
    for (const AiChatCodeCheckpoint::DirtyFile& File : Checkpoint.DirtyBefore) {
        Candidates.insert(File.Path);
    }
    // A file that was ignored before may have been there already, and no copy of it was kept.
    std::ranges::copy_if(
        After->Changed,
        std::inserter(Candidates, Candidates.end()),
        [&Checkpoint](const std::string& Path) {
            return !WasIgnored(Checkpoint.IgnoredBefore, Path);
        }
    );
    for (const std::string& Path : Candidates) {
        const std::string HashNow = HashPath(PhysicalPath(Checkpoint.RepositoryRoot, Path));
        const auto Before = std::ranges::find(Checkpoint.DirtyBefore, Path, &AiChatCodeCheckpoint::DirtyFile::Path);
        AiChatChangedFile Changed{.Path = Path, .Origin = AiChatFileOrigin::Committed, .HashAfter = HashNow};
        if (Before != Checkpoint.DirtyBefore.end()) {
            if (HashNow == Before->Hash) {
                continue;
            }
            Changed.Origin = Before->Exists ? AiChatFileOrigin::Saved : AiChatFileOrigin::Missing;
        } else {
            Changed.Origin = Committed->contains(Path) ? AiChatFileOrigin::Committed : AiChatFileOrigin::Missing;
        }
        Checkpoint.Changed.push_back(std::move(Changed));
    }
    DeleteUnneededCopies(Checkpoint);
    Checkpoint.IgnoredBefore.clear();
    Checkpoint.Finished = true;
    return {};
}

AiChatCodeUndoResult UndoAiChatCodeCheckpoint(const AiChatCodeCheckpoint& Checkpoint) {
    AiChatCodeUndoResult Result;
    if (Checkpoint.HeadMoved) {
        Result.Problems.emplace_back(
            "The AI made a git commit in that reply, so its file changes were left as they are"
        );
        return Result;
    }
    for (const AiChatChangedFile& File : Checkpoint.Changed) {
        const std::filesystem::path Physical = PhysicalPath(Checkpoint.RepositoryRoot, File.Path);
        if (HashPath(Physical) != File.HashAfter) {
            Result.Skipped.push_back(File.Path);
            continue;
        }
        std::error_code FileError;
        std::string Error;
        bool Done = false;
        switch (File.Origin) {
            case AiChatFileOrigin::Committed: {
                const core::Result<std::vector<std::string>> Restored = RunGit(
                    Checkpoint.RepositoryRoot,
                    {"restore", "--source=" + Checkpoint.HeadBefore, "--worktree", "--", File.Path}
                );
                Done = Restored.has_value();
                if (!Restored) {
                    Error = Restored.error().Message;
                }
                break;
            }
            case AiChatFileOrigin::Saved: {
                const auto Before =
                    std::ranges::find(Checkpoint.DirtyBefore, File.Path, &AiChatCodeCheckpoint::DirtyFile::Path);
                if (Before == Checkpoint.DirtyBefore.end()) {
                    Error = "its saved copy is missing";
                    break;
                }
                const usize Index = static_cast<usize>(Before - Checkpoint.DirtyBefore.begin());
                std::filesystem::create_directories(Physical.parent_path(), FileError);
                Done = std::filesystem::copy_file(
                    SavedCopyPath(Checkpoint, Index),
                    Physical,
                    std::filesystem::copy_options::overwrite_existing,
                    FileError
                );
                if (!Done) {
                    Error = FileError.message();
                }
                break;
            }
            case AiChatFileOrigin::Missing:
                Done = std::filesystem::remove(Physical, FileError) || !FileError;
                if (!Done) {
                    Error = FileError.message();
                }
                break;
        }
        if (!Done) {
            Result.Problems.push_back(std::format("{}: {}", File.Path, Error));
            continue;
        }
        Result.Restored.push_back(File.Path);
        Result.NeedsRebuild = Result.NeedsRebuild || IsRebuildFile(File.Path);
    }
    return Result;
}

std::vector<AiChatCodeCheckpoint> ReadAiChatCodeCheckpoints(std::string_view Directory) {
    std::vector<AiChatCodeCheckpoint> Checkpoints;
    std::ifstream Stream(platform::Utf8ToPath(Directory) / "checkpoints.json");
    if (!Stream.is_open()) {
        return Checkpoints;
    }
    std::stringstream Text;
    Text << Stream.rdbuf();
    const core::Json Root = core::Json::Parse(Text.str()).value_or(core::Json());
    if (!Root.IsObject() || !Root.Contains("checkpoints") || !Root["checkpoints"].IsArray()) {
        return Checkpoints;
    }
    for (const core::Json& Entry : Root["checkpoints"].Elements()) {
        if (!Entry.IsObject()) {
            continue;
        }
        AiChatCodeCheckpoint Checkpoint;
        Checkpoint.RepositoryRoot = Entry.StringOr("repository_root");
        Checkpoint.StorageDirectory = Entry.StringOr("storage_directory");
        Checkpoint.HeadBefore = Entry.StringOr("head_before");
        Checkpoint.HeadMoved = Entry["head_moved"].AsBool().value_or(false);
        Checkpoint.Finished = Entry["finished"].AsBool().value_or(true);
        for (const core::Json& Path : Entry["ignored_before"].Elements()) {
            if (const std::string* const Ignored = Path.AsString(); Ignored != nullptr) {
                Checkpoint.IgnoredBefore.insert(*Ignored);
            }
        }
        for (const core::Json& File : Entry["dirty_before"].Elements()) {
            Checkpoint.DirtyBefore.push_back(
                AiChatCodeCheckpoint::DirtyFile{
                    .Path = File.StringOr("path"),
                    .Exists = File["exists"].AsBool().value_or(false),
                    .Hash = File.StringOr("hash"),
                }
            );
        }
        for (const core::Json& File : Entry["changed"].Elements()) {
            Checkpoint.Changed.push_back(
                AiChatChangedFile{
                    .Path = File.StringOr("path"),
                    .Origin = ParseOrigin(File.StringOr("origin")),
                    .HashAfter = File.StringOr("hash_after"),
                }
            );
        }
        Checkpoints.push_back(std::move(Checkpoint));
    }
    return Checkpoints;
}

core::Result<void> WriteAiChatCodeCheckpoints(
    std::string_view Directory,
    const std::vector<AiChatCodeCheckpoint>& Checkpoints
) {
    core::Json List = core::Json::MakeArray();
    for (const AiChatCodeCheckpoint& Checkpoint : Checkpoints) {
        core::Json Dirty = core::Json::MakeArray();
        for (const AiChatCodeCheckpoint::DirtyFile& File : Checkpoint.DirtyBefore) {
            Dirty.PushBack({{"path", File.Path}, {"exists", File.Exists}, {"hash", File.Hash}});
        }
        core::Json Changed = core::Json::MakeArray();
        for (const AiChatChangedFile& File : Checkpoint.Changed) {
            Changed.PushBack(
                {{"path", File.Path}, {"origin", OriginName(File.Origin)}, {"hash_after", File.HashAfter}}
            );
        }
        List.PushBack({
            {"repository_root", Checkpoint.RepositoryRoot},
            {"storage_directory", Checkpoint.StorageDirectory},
            {"head_before", Checkpoint.HeadBefore},
            {"head_moved", Checkpoint.HeadMoved},
            {"finished", Checkpoint.Finished},
            {"ignored_before",
             std::vector<std::string>(Checkpoint.IgnoredBefore.begin(), Checkpoint.IgnoredBefore.end())},
            {"dirty_before", std::move(Dirty)},
            {"changed", std::move(Changed)},
        });
    }
    std::error_code FileError;
    const std::filesystem::path Root = platform::Utf8ToPath(Directory);
    std::filesystem::create_directories(Root, FileError);
    std::ofstream Stream(Root / "checkpoints.json", std::ios::binary | std::ios::trunc);
    if (!Stream.is_open()) {
        return core::Fail(core::ErrorCode::IoFailed, std::format("cannot write checkpoints.json in '{}'", Directory));
    }
    Stream << core::ToCanonicalJsonText(core::Json{{"checkpoints", std::move(List)}});
    return {};
}

}  // namespace plana::agent

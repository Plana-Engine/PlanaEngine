#include "plana/agent/AiChatCodeCheckpoint.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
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

// Runs git in the repository, waits for it and returns its stdout lines.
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
        // Arguments[2] is the git command after the leading "-c core.quotepath=off".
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

// Undoes git's C-style quoting of a path ("a\"b" -> a"b, \t, \n, \\ and \ooo octal bytes).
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

// `git status` entries: repository-relative path -> two-letter status ("??", " M", "A ", ...).
[[nodiscard]] core::Result<std::map<std::string, std::string>> ReadStatus(std::string_view RepositoryRoot) {
    core::Result<std::vector<std::string>> Lines =
        RunGit(RepositoryRoot, {"status", "--porcelain=v1", "--untracked-files=all", "--no-renames"});
    if (!Lines) {
        return core::Fail(std::move(Lines).error());
    }
    std::map<std::string, std::string> OutStatus;
    for (const std::string& Line : *Lines) {
        if (Line.size() < 4u) {
            continue;
        }
        OutStatus[UnquoteGitPath(std::string_view(Line).substr(3u))] = Line.substr(0u, 2u);
    }
    return OutStatus;
}

[[nodiscard]] std::string ReadHead(std::string_view RepositoryRoot) {
    const core::Result<std::vector<std::string>> Lines = RunGit(RepositoryRoot, {"rev-parse", "HEAD"});
    if (!Lines || Lines->empty()) {
        return {};  // a repository without commits yet
    }
    return Lines->front();
}

[[nodiscard]] std::filesystem::path PhysicalPath(std::string_view RepositoryRoot, std::string_view RelativePath) {
    return platform::Utf8ToPath(RepositoryRoot) / platform::Utf8ToPath(RelativePath);
}

[[nodiscard]] std::string HashPath(const std::filesystem::path& Path) {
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
    OutCheckpoint.HeadBefore = ReadHead(RepositoryRoot);

    core::Result<std::map<std::string, std::string>> Status = ReadStatus(RepositoryRoot);
    if (!Status) {
        return core::Fail(std::move(Status).error());
    }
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
    for (const auto& [Path, Code] : *Status) {
        (void)Code;
        const std::filesystem::path Physical = PhysicalPath(RepositoryRoot, Path);
        AiChatCodeCheckpoint::DirtyFile File{.Path = Path};
        File.Exists = std::filesystem::is_regular_file(Physical, FileError);
        if (File.Exists) {
            File.Hash = HashPath(Physical);
            const std::filesystem::path Copy = SavedCopyPath(OutCheckpoint, OutCheckpoint.DirtyBefore.size());
            if (!std::filesystem::copy_file(
                    Physical,
                    Copy,
                    std::filesystem::copy_options::overwrite_existing,
                    FileError
                )) {
                return core::Fail(
                    core::ErrorCode::IoFailed,
                    std::format("cannot keep a copy of '{}': {}", Path, FileError.message())
                );
            }
        }
        OutCheckpoint.DirtyBefore.push_back(std::move(File));
    }
    return OutCheckpoint;
}

core::Result<void> FinishAiChatCodeCheckpoint(AiChatCodeCheckpoint& Checkpoint) {
    Checkpoint.Changed.clear();
    Checkpoint.HeadMoved = ReadHead(Checkpoint.RepositoryRoot) != Checkpoint.HeadBefore;
    if (Checkpoint.HeadMoved) {
        return {};
    }
    core::Result<std::map<std::string, std::string>> ReadAfter = ReadStatus(Checkpoint.RepositoryRoot);
    if (!ReadAfter) {
        return core::Fail(std::move(ReadAfter).error());
    }
    std::map<std::string, std::string>& StatusAfter = *ReadAfter;

    std::set<std::string> Candidates;
    for (const AiChatCodeCheckpoint::DirtyFile& File : Checkpoint.DirtyBefore) {
        Candidates.insert(File.Path);
    }
    for (const auto& [Path, Code] : StatusAfter) {
        (void)Code;
        Candidates.insert(Path);
    }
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
            // Matched the last commit before the turn. New files show as untracked (??) or added (A).
            const std::string& Code = StatusAfter[Path];
            Changed.Origin =
                (Code == "??" || Code.front() == 'A') ? AiChatFileOrigin::Missing : AiChatFileOrigin::Committed;
        }
        Checkpoint.Changed.push_back(std::move(Changed));
    }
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
                const core::Result<std::vector<std::string>> Restored =
                    RunGit(Checkpoint.RepositoryRoot, {"restore", "--source=HEAD", "--worktree", "--", File.Path});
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

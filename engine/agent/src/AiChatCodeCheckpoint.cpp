#include "plana/agent/AiChatCodeCheckpoint.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <nlohmann/json.hpp>
#include <optional>
#include <set>
#include <sstream>
#include <thread>
#include <utility>

#include "plana/core/CanonicalJson.h"
#include "plana/platform/ChildProcess.h"

namespace plana::agent {

namespace {

constexpr std::chrono::seconds GitTimeout{30};

// Runs git in the repository and waits for it. OutLines gets its stdout lines.
[[nodiscard]] bool RunGit(
    std::string_view RepositoryRoot,
    std::vector<std::string> Arguments,
    std::vector<std::string>& OutLines,
    std::string& OutError
) {
    const std::string Git = platform::FindExecutableOnPath("git");
    if (Git.empty()) {
        OutError = "git is not on PATH";
        return false;
    }
    Arguments.insert(Arguments.begin(), {"-c", "core.quotepath=off"});
    platform::ChildProcess Process;
    if (!Process.Start(
            platform::ProcessLaunchRequest{.ExecutablePath = Git, .Arguments = Arguments},
            RepositoryRoot,
            OutError
        )) {
        return false;
    }
    std::vector<std::string> ErrorLines;
    const auto Deadline = std::chrono::steady_clock::now() + GitTimeout;
    std::optional<int> ExitCode;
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
            OutError = "git did not finish in time";
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    for (std::string& Line : Process.TakeOutputLines()) {
        OutLines.push_back(std::move(Line));
    }
    if (*ExitCode != 0) {
        OutError = std::format("git {} failed", Arguments.size() > 2u ? Arguments[2] : std::string());
        for (const std::string& Line : Process.TakeErrorLines()) {
            ErrorLines.push_back(Line);
        }
        if (!ErrorLines.empty()) {
            OutError += ": " + ErrorLines.front();
        }
        return false;
    }
    return true;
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
[[nodiscard]] bool ReadStatus(
    std::string_view RepositoryRoot,
    std::map<std::string, std::string>& OutStatus,
    std::string& OutError
) {
    std::vector<std::string> Lines;
    if (!RunGit(
            RepositoryRoot,
            {"status", "--porcelain=v1", "--untracked-files=all", "--no-renames"},
            Lines,
            OutError
        )) {
        return false;
    }
    for (const std::string& Line : Lines) {
        if (Line.size() < 4u) {
            continue;
        }
        OutStatus[UnquoteGitPath(std::string_view(Line).substr(3u))] = Line.substr(0u, 2u);
    }
    return true;
}

[[nodiscard]] std::string ReadHead(std::string_view RepositoryRoot) {
    std::vector<std::string> Lines;
    std::string Ignored;
    if (!RunGit(RepositoryRoot, {"rev-parse", "HEAD"}, Lines, Ignored) || Lines.empty()) {
        return {};  // a repository without commits yet
    }
    return Lines.front();
}

// UTF-8 text (git output, saved JSON) to a path, also on Windows where std::string paths use the ANSI code page.
[[nodiscard]] std::filesystem::path Utf8Path(std::string_view Text) {
    return {std::u8string(Text.begin(), Text.end())};
}

[[nodiscard]] std::filesystem::path PhysicalPath(std::string_view RepositoryRoot, std::string_view RelativePath) {
    return Utf8Path(RepositoryRoot) / Utf8Path(RelativePath);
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
    return Utf8Path(Checkpoint.StorageDirectory) / std::format("file_{}", Index);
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

std::string HashFileForCheckpoint(const std::string& PhysicalPath) {
    return HashPath(Utf8Path(PhysicalPath));
}

bool IsRebuildFile(std::string_view RepositoryRelativePath) {
    const std::filesystem::path Path = Utf8Path(RepositoryRelativePath);
    const std::string FileName = Path.filename().string();
    if (FileName == "CMakeLists.txt" || FileName == "CMakePresets.json" || FileName == "vcpkg.json") {
        return true;
    }
    const std::string Extension = Path.extension().string();
    return Extension == ".cpp" || Extension == ".h" || Extension == ".hpp" || Extension == ".inl" ||
        Extension == ".ixx" || Extension == ".cmake";
}

bool BeginAiChatCodeCheckpoint(
    std::string_view RepositoryRoot,
    std::string_view StorageDirectory,
    AiChatCodeCheckpoint& OutCheckpoint,
    std::string& OutError
) {
    OutCheckpoint = AiChatCodeCheckpoint{};
    OutCheckpoint.RepositoryRoot = std::string(RepositoryRoot);
    OutCheckpoint.StorageDirectory = std::string(StorageDirectory);
    OutCheckpoint.HeadBefore = ReadHead(RepositoryRoot);

    std::map<std::string, std::string> Status;
    if (!ReadStatus(RepositoryRoot, Status, OutError)) {
        return false;
    }
    std::error_code FileError;
    const std::filesystem::path Storage = Utf8Path(OutCheckpoint.StorageDirectory);
    std::filesystem::remove_all(Storage, FileError);
    std::filesystem::create_directories(Storage, FileError);
    if (FileError) {
        OutError = std::format("cannot create '{}': {}", OutCheckpoint.StorageDirectory, FileError.message());
        return false;
    }
    for (const auto& [Path, Code] : Status) {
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
                OutError = std::format("cannot keep a copy of '{}': {}", Path, FileError.message());
                return false;
            }
        }
        OutCheckpoint.DirtyBefore.push_back(std::move(File));
    }
    return true;
}

bool FinishAiChatCodeCheckpoint(AiChatCodeCheckpoint& Checkpoint, std::string& OutError) {
    Checkpoint.Changed.clear();
    Checkpoint.HeadMoved = ReadHead(Checkpoint.RepositoryRoot) != Checkpoint.HeadBefore;
    if (Checkpoint.HeadMoved) {
        return true;
    }
    std::map<std::string, std::string> StatusAfter;
    if (!ReadStatus(Checkpoint.RepositoryRoot, StatusAfter, OutError)) {
        return false;
    }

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
    return true;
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
                std::vector<std::string> Ignored;
                Done = RunGit(
                    Checkpoint.RepositoryRoot,
                    {"restore", "--source=HEAD", "--worktree", "--", File.Path},
                    Ignored,
                    Error
                );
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
    std::ifstream Stream(Utf8Path(Directory) / "checkpoints.json");
    if (!Stream.is_open()) {
        return Checkpoints;
    }
    std::stringstream Text;
    Text << Stream.rdbuf();
    const nlohmann::json Root = nlohmann::json::parse(Text.str(), nullptr, false);
    if (!Root.is_object() || !Root.contains("checkpoints") || !Root["checkpoints"].is_array()) {
        return Checkpoints;
    }
    for (const nlohmann::json& Entry : Root["checkpoints"]) {
        if (!Entry.is_object()) {
            continue;
        }
        AiChatCodeCheckpoint Checkpoint;
        Checkpoint.RepositoryRoot = Entry.value("repository_root", "");
        Checkpoint.StorageDirectory = Entry.value("storage_directory", "");
        Checkpoint.HeadBefore = Entry.value("head_before", "");
        Checkpoint.HeadMoved = Entry.value("head_moved", false);
        for (const nlohmann::json& File : Entry.value("dirty_before", nlohmann::json::array())) {
            Checkpoint.DirtyBefore.push_back(
                AiChatCodeCheckpoint::DirtyFile{
                    .Path = File.value("path", ""),
                    .Exists = File.value("exists", false),
                    .Hash = File.value("hash", ""),
                }
            );
        }
        for (const nlohmann::json& File : Entry.value("changed", nlohmann::json::array())) {
            Checkpoint.Changed.push_back(
                AiChatChangedFile{
                    .Path = File.value("path", ""),
                    .Origin = ParseOrigin(File.value("origin", "")),
                    .HashAfter = File.value("hash_after", ""),
                }
            );
        }
        Checkpoints.push_back(std::move(Checkpoint));
    }
    return Checkpoints;
}

bool WriteAiChatCodeCheckpoints(
    std::string_view Directory,
    const std::vector<AiChatCodeCheckpoint>& Checkpoints,
    std::string& OutError
) {
    nlohmann::json List = nlohmann::json::array();
    for (const AiChatCodeCheckpoint& Checkpoint : Checkpoints) {
        nlohmann::json Dirty = nlohmann::json::array();
        for (const AiChatCodeCheckpoint::DirtyFile& File : Checkpoint.DirtyBefore) {
            Dirty.push_back({{"path", File.Path}, {"exists", File.Exists}, {"hash", File.Hash}});
        }
        nlohmann::json Changed = nlohmann::json::array();
        for (const AiChatChangedFile& File : Checkpoint.Changed) {
            Changed.push_back(
                {{"path", File.Path}, {"origin", OriginName(File.Origin)}, {"hash_after", File.HashAfter}}
            );
        }
        List.push_back({
            {"repository_root", Checkpoint.RepositoryRoot},
            {"storage_directory", Checkpoint.StorageDirectory},
            {"head_before", Checkpoint.HeadBefore},
            {"head_moved", Checkpoint.HeadMoved},
            {"dirty_before", std::move(Dirty)},
            {"changed", std::move(Changed)},
        });
    }
    std::error_code FileError;
    const std::filesystem::path Root = Utf8Path(Directory);
    std::filesystem::create_directories(Root, FileError);
    std::ofstream Stream(Root / "checkpoints.json", std::ios::binary | std::ios::trunc);
    if (!Stream.is_open()) {
        OutError = std::format("cannot write checkpoints.json in '{}'", Directory);
        return false;
    }
    Stream << core::ToCanonicalJsonText(nlohmann::json{{"checkpoints", std::move(List)}});
    return true;
}

}  // namespace plana::agent

#include "plana/platform/FileSystem.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <shared_mutex>
#include <unordered_set>
#include <utility>
#include <variant>

#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/PakFile.h"
#include "plana/platform/Process.h"

namespace plana::platform {

namespace {

// Where several folders hold the same path, the highest priority wins.
enum MountPriority : i32 {
    ExecutableParents = 20,
    BesideExecutable = 50,
    Package = 55,
    SourceTree = 60,
    ChosenByConfig = 100,
};

struct MountEntry {
    std::string Alias;
    std::filesystem::path PhysicalRoot;
    i32 Priority = 0;
    bool Writable = false;
    std::shared_ptr<const PakIndex> Pak{};
    // A build copies content beside the executable. While the folder it was copied from is mounted too, only what the
    // cooker wrote into the copy counts: a file deleted at the source is gone, not back as the build left it.
    bool CookedOnly = false;
};

constexpr std::string_view CookedFolder = "cooked/";

struct FileLocation {
    std::filesystem::path PhysicalPath;
    u64 OffsetBytes = 0;
    u64 SizeBytes = 0;
    bool InPak = false;
};

std::optional<FileLocation> LocateLooseFile(const std::filesystem::path& Path) {
    std::error_code Ec;
    if (!std::filesystem::exists(Path, Ec) || std::filesystem::is_directory(Path, Ec)) {
        return std::nullopt;
    }
    const std::uintmax_t Size = std::filesystem::file_size(Path, Ec);
    if (Ec) {
        return std::nullopt;
    }
    return FileLocation{.PhysicalPath = Path, .SizeBytes = static_cast<u64>(Size)};
}

std::optional<FileLocation> FindInMount(const MountEntry& Entry, std::string_view Subpath) {
    if (Entry.CookedOnly && !Subpath.starts_with(CookedFolder)) {
        return std::nullopt;
    }
    if (Entry.Pak == nullptr) {
        return LocateLooseFile(Entry.PhysicalRoot / Utf8ToPath(Subpath));
    }
    const auto Found = Entry.Pak->Files.find(Entry.Alias + "://" + std::string(Subpath));
    if (Found == Entry.Pak->Files.end()) {
        return std::nullopt;
    }
    return FileLocation{
        .PhysicalPath = Entry.PhysicalRoot,
        .OffsetBytes = Found->second.OffsetBytes,
        .SizeBytes = Found->second.SizeBytes,
        .InPak = true,
    };
}

core::Result<void> ReadLocatedBytes(const FileLocation& Location, u64 OffsetBytes, std::span<u8> Out) {
    if (Out.empty()) {
        return {};
    }
    std::ifstream Stream(Location.PhysicalPath, std::ios::binary);
    if (!Stream.is_open()) {
        return core::Fail(
            core::ErrorCode::IoFailed,
            std::format("'{}' could not be opened", PathToUtf8(Location.PhysicalPath))
        );
    }
    Stream.seekg(static_cast<std::streamoff>(Location.OffsetBytes + OffsetBytes), std::ios::beg);
    if (!Stream.good() || !Stream.read(reinterpret_cast<char*>(Out.data()), static_cast<std::streamsize>(Out.size()))) {
        return core::Fail(
            core::ErrorCode::IoFailed,
            std::format("'{}': reading {} bytes failed", PathToUtf8(Location.PhysicalPath), Out.size())
        );
    }
    return {};
}

std::string NormalizeSlashes(std::string_view Raw) {
    std::string Out(Raw);
    std::ranges::replace(Out, '\\', '/');
    while (Out.size() > 2 && Out[0] == '/' && Out[1] == '/' && Out[2] == '/') {
        Out.erase(Out.begin());
    }
    return Out;
}

[[nodiscard]] bool StaysBelowMount(std::string_view Subpath) {
    if (Subpath.empty() || Subpath.contains(':')) {
        return false;
    }
    const std::filesystem::path Candidate = Utf8ToPath(Subpath);
    return !Candidate.has_root_path() && std::ranges::none_of(Candidate, [](const std::filesystem::path& Part) {
        return Part == "..";
    });
}

[[nodiscard]] bool IsContentRootAlias(std::string_view Alias) noexcept {
    return Alias == "engine" || Alias == "game";
}

struct MountedPath {
    std::string Alias;
    std::string Subpath;
};
struct PhysicalPath {
    std::filesystem::path Path;
};
struct RefusedPath {};
using ParsedPath = std::variant<MountedPath, PhysicalPath, RefusedPath>;

[[nodiscard]] ParsedPath MountedOrRefused(std::string_view Alias, std::string_view Subpath) {
    if (Alias.empty() || !StaysBelowMount(Subpath)) {
        return RefusedPath{};
    }
    return MountedPath{.Alias = std::string(Alias), .Subpath = std::string(Subpath)};
}

}  // namespace

struct VirtualFileSystem::ImplState {
    explicit ImplState(VfsConfig InConfig)
        : Config(std::move(InConfig)) {}

    const VfsConfig Config;
    mutable std::shared_mutex MountMutex;
    std::filesystem::path ExecutableDirectory;
    std::vector<MountEntry> Mounts;
    mutable std::atomic<u64> ReadCount{0};
    mutable std::atomic<u64> RangeReadCount{0};
    mutable std::atomic<u64> RangeBytesRead{0};
    mutable std::mutex WriteMutex;
    u64 WriteCount = 0;
    // Each file with the number of its newest write.
    std::map<std::string, u64> Writes;
    bool Initialized = false;
    mutable std::mutex WarnMutex;
    mutable std::unordered_set<std::string> WarnedBarePaths;

    // "alias://a/b", "alias/a/b" and "/alias/a/b" name a mount; content roots are named only by "engine://" and
    // "game://". Everything else is a path of the operating system.
    [[nodiscard]] ParsedPath Parse(std::string_view RawPath) const {
        const std::string Clean = NormalizeSlashes(RawPath);
        const std::string_view Text(Clean);
        if (const usize Scheme = Text.find("://"); Scheme != std::string_view::npos) {
            std::string_view Subpath = Text.substr(Scheme + 3);
            Subpath.remove_prefix(std::min(Subpath.find_first_not_of('/'), Subpath.size()));
            return MountedOrRefused(Text.substr(0, Scheme), Subpath);
        }

        const bool Rooted = Text.starts_with('/');
        const std::string_view Names = Rooted ? Text.substr(1) : Text;
        const usize Slash = Names.find('/');
        const std::string_view Leading = Names.substr(0, Slash);
        if (Slash != std::string_view::npos && IsMounted(Leading)) {
            if (!IsContentRootAlias(Leading)) {
                return MountedOrRefused(Leading, Names.substr(Slash + 1));
            }
            if (Rooted) {
                return RefusedPath{};
            }
        }
        return RawPath.empty() ? ParsedPath(RefusedPath{}) : PhysicalPath{Utf8ToPath(RawPath)};
    }

    [[nodiscard]] bool IsBareRelativePath(std::string_view RawPath) const {
        const ParsedPath Parsed = Parse(RawPath);
        const auto* Physical = std::get_if<PhysicalPath>(&Parsed);
        return Physical != nullptr && !Physical->Path.has_root_path();
    }

    void WarnIfBareReadPath(std::string_view Path) const {
        if (!IsBareRelativePath(Path)) {
            return;
        }
        {
            std::scoped_lock WarnLock(WarnMutex);
            if (!WarnedBarePaths.emplace(Path).second) {
                return;
            }
        }
        PLANA_LOG_ERROR(
            "'{}' has no 'engine://' or 'game://' prefix; content paths must name their root (e.g. 'engine://{}')",
            Path,
            Path
        );
    }

    [[nodiscard]] bool IsMounted(std::string_view Alias) const {
        std::shared_lock Lock(MountMutex);
        return std::ranges::contains(Mounts, Alias, &MountEntry::Alias);
    }

    [[nodiscard]] std::optional<FileLocation> Locate(std::string_view Path, bool AllowPhysical) const {
        const ParsedPath Parsed = Parse(Path);
        if (const auto* Mounted = std::get_if<MountedPath>(&Parsed)) {
            std::shared_lock Lock(MountMutex);
            for (const MountEntry& Entry : Mounts) {
                if (Entry.Alias == Mounted->Alias) {
                    if (std::optional<FileLocation> Found = FindInMount(Entry, Mounted->Subpath)) {
                        return Found;
                    }
                }
            }
            return std::nullopt;
        }
        const auto* Physical = std::get_if<PhysicalPath>(&Parsed);
        return Physical != nullptr && AllowPhysical ? LocateLooseFile(Physical->Path) : std::nullopt;
    }

    [[nodiscard]] std::string PathForWriting(std::string_view Path, bool AllowPhysical) const {
        const ParsedPath Parsed = Parse(Path);
        if (const auto* Mounted = std::get_if<MountedPath>(&Parsed)) {
            std::shared_lock Lock(MountMutex);
            const auto Target = std::ranges::find_if(Mounts, [Mounted](const MountEntry& Entry) {
                return Entry.Alias == Mounted->Alias && Entry.Writable;
            });
            return Target != Mounts.end() ? PathToUtf8(Target->PhysicalRoot / Utf8ToPath(Mounted->Subpath))
                                          : std::string{};
        }
        const auto* Physical = std::get_if<PhysicalPath>(&Parsed);
        const bool Allowed = Physical != nullptr && AllowPhysical && Physical->Path.has_root_path();
        return Allowed ? PathToUtf8(Physical->Path) : std::string{};
    }

    [[nodiscard]] core::Result<FileLocation> LocateForRead(std::string_view Path) const {
        const std::optional<FileLocation> Location = Locate(Path, Config.AllowPhysicalPathFallback);
        if (!Location) {
            WarnIfBareReadPath(Path);
            return core::Fail(core::ErrorCode::NotFound, std::format("'{}': file not found", Path));
        }
        return *Location;
    }

    [[nodiscard]] std::optional<std::string> FindLooseFile(std::string_view Path, bool AllowPhysical) const {
        const std::optional<FileLocation> Location = Locate(Path, AllowPhysical);
        if (!Location || Location->InPak) {
            return std::nullopt;
        }
        return PathToUtf8(Location->PhysicalPath);
    }

    core::Result<void> MountPakLocked(std::string_view PakPath, i32 Priority) {
        core::Result<PakIndex> Index = ReadPakIndex(PakPath);
        if (!Index) {
            return core::Fail(Index.error());
        }
        auto Shared = std::make_shared<const PakIndex>(std::move(*Index));
        std::vector<std::string> Aliases;
        for (const auto& [LogicalPath, Entry] : Shared->Files) {
            std::string Alias = LogicalPath.substr(0, LogicalPath.find("://"));
            if (std::ranges::find(Aliases, Alias) == Aliases.end()) {
                Aliases.push_back(std::move(Alias));
            }
        }
        for (std::string& Alias : Aliases) {
            Mounts.push_back(
                MountEntry{
                    .Alias = std::move(Alias),
                    .PhysicalRoot = Utf8ToPath(PakPath),
                    .Priority = Priority,
                    .Pak = Shared,
                }
            );
        }
        SortMountsLocked();
        return {};
    }

    void MountContentOfLocked(const std::filesystem::path& Root, i32 Priority) {
        std::error_code Ec;
        MountLocked("engine", PathToUtf8(Root / "content"), Priority, true);
        const std::filesystem::path GameContent = Root / "games" / Utf8ToPath(Config.GameProjectName) / "content";
        if (!Config.GameProjectName.empty() && std::filesystem::is_directory(GameContent, Ec)) {
            MountLocked("game", PathToUtf8(GameContent), Priority, true);
        }
        MountLocked("cooked", PathToUtf8(Root / "content" / "cooked"), Priority, true);
    }

    void MountPackagesLocked() {
        std::error_code Ec;
        std::vector<std::filesystem::path> PakFiles;
        for (const auto& Entry : std::filesystem::directory_iterator(ExecutableDirectory / PackageDataFolderName, Ec)) {
            if (Entry.path().extension() == ".pak") {
                PakFiles.push_back(Entry.path());
            }
        }
        std::ranges::sort(PakFiles);
        for (const std::filesystem::path& PakFile : PakFiles) {
            if (core::Result<void> Mounted = MountPakLocked(PathToUtf8(PakFile), MountPriority::Package); !Mounted) {
                PLANA_LOG_ERROR("{}", Mounted.error().Message);
            }
        }
    }

    // Mounts what the folders above the executable hold and returns the repository root when the game runs from one.
    std::filesystem::path MountSourceFoldersLocked() {
        constexpr i32 SearchedLevels = 4;
        std::error_code Ec;
        std::filesystem::path RepoRoot;
        std::filesystem::path Folder = ExecutableDirectory;
        for (i32 Level = 0; Level < SearchedLevels && !Folder.empty(); ++Level) {
            const bool IsRepoRoot = std::filesystem::exists(Folder / "CMakeLists.txt", Ec);
            const i32 Priority = IsRepoRoot ? MountPriority::SourceTree : MountPriority::ExecutableParents;
            if (std::filesystem::exists(Folder / "content", Ec)) {
                MountContentOfLocked(Folder, Priority);
                if (IsRepoRoot && RepoRoot.empty()) {
                    RepoRoot = Folder;
                }
            }
            const std::filesystem::path Shaders = Folder / "engine" / "render" / "shaders";
            if (std::filesystem::exists(Shaders, Ec)) {
                MountLocked("shader", PathToUtf8(Shaders), Priority, false);
            }
            if (Folder.parent_path() == Folder) {
                break;
            }
            Folder = Folder.parent_path();
        }
        return RepoRoot;
    }

    // A content folder that stands in for another hides its files. Its cooked files stay: only a build makes them.
    void HideReplacedContentLocked() {
        const auto Replaces = [](const MountEntry& Source, const MountEntry& Replaced) {
            if (Source.Alias != Replaced.Alias) {
                return false;
            }
            return Source.Priority == MountPriority::ChosenByConfig ? Replaced.Priority != MountPriority::ChosenByConfig
                                                                    : Source.Priority == MountPriority::SourceTree &&
                    Replaced.Priority == MountPriority::BesideExecutable && Replaced.Pak == nullptr;
        };
        for (MountEntry& Replaced : Mounts) {
            Replaced.CookedOnly =
                IsContentRootAlias(Replaced.Alias) && std::ranges::any_of(Mounts, [&](const MountEntry& Source) {
                    return Replaces(Source, Replaced);
                });
        }
    }

    [[nodiscard]] std::filesystem::path FindCaptureFolder(const std::filesystem::path& RepoRoot) const {
        if (!Config.CaptureDirectory.empty()) {
            return Utf8ToPath(Config.CaptureDirectory);
        }
        return RepoRoot.empty() ? ExecutableDirectory / "captures" : RepoRoot / "scratch" / "captures";
    }

    [[nodiscard]] std::filesystem::path FindSaveFolder(const std::filesystem::path& RepoRoot) const {
        if (!Config.SaveDirectory.empty()) {
            return Utf8ToPath(Config.SaveDirectory);
        }
        const std::string GameName = Config.GameProjectName.empty() ? std::string("plana") : Config.GameProjectName;
        if (!RepoRoot.empty()) {
            return RepoRoot / "scratch" / "saves" / Utf8ToPath(GameName);
        }
        const std::string UserData = GetUserDataDirectory(GameName);
        return (UserData.empty() ? ExecutableDirectory / Utf8ToPath(GameName) : Utf8ToPath(UserData)) / "saves";
    }

    void SortMountsLocked() {
        std::ranges::stable_sort(Mounts, [](const MountEntry& Lhs, const MountEntry& Rhs) {
            return Lhs.Priority > Rhs.Priority;
        });
    }

    void MountLocked(std::string_view Alias, std::string_view PhysicalDirectory, i32 Priority, bool Writable) {
        std::error_code Ec;
        const std::filesystem::path RawRoot = Utf8ToPath(PhysicalDirectory);
        std::filesystem::path NormalizedRoot = std::filesystem::weakly_canonical(RawRoot, Ec);
        if (Ec || NormalizedRoot.empty()) {
            NormalizedRoot = RawRoot.lexically_normal();
        }

        for (MountEntry& Existing : Mounts) {
            if (Existing.Alias == Alias && Existing.PhysicalRoot == NormalizedRoot) {
                Existing.Priority = std::max(Existing.Priority, Priority);
                Existing.Writable = Existing.Writable || Writable;
                Existing.CookedOnly = false;
                SortMountsLocked();
                return;
            }
        }

        Mounts.push_back(
            MountEntry{
                .Alias = std::string(Alias),
                .PhysicalRoot = std::move(NormalizedRoot),
                .Priority = Priority,
                .Writable = Writable,
            }
        );
        SortMountsLocked();
    }
};

VirtualFileSystem::VirtualFileSystem()
    : Impl(std::make_unique<ImplState>(VfsConfig{})) {}

VirtualFileSystem::~VirtualFileSystem() {
    Shutdown();
}

std::string VirtualFileSystem::GetUserDataDirectory(std::string_view AppFolderName) {
    std::filesystem::path Base;
#if defined(_WIN32)
    Base = Utf8ToPath(ReadEnvironmentVariable("LOCALAPPDATA"));
#else
    if (const std::string DataHome = ReadEnvironmentVariable("XDG_DATA_HOME"); !DataHome.empty()) {
        Base = Utf8ToPath(DataHome);
    } else if (const std::string Home = ReadEnvironmentVariable("HOME"); !Home.empty()) {
        Base = Utf8ToPath(Home) / ".local" / "share";
    }
#endif
    return Base.empty() ? std::string{} : PathToUtf8(Base / Utf8ToPath(AppFolderName));
}

std::string VirtualFileSystem::GetExecutableDirectory() {
    const std::filesystem::path Executable = Utf8ToPath(GetCurrentExecutablePath());
    std::error_code Ec;
    return PathToUtf8(Executable.empty() ? std::filesystem::current_path(Ec) : Executable.parent_path());
}

void VirtualFileSystem::Initialize(const VfsConfig& Config) {
    Impl = std::make_unique<ImplState>(Config);
    std::unique_lock Lock(Impl->MountMutex);
    Impl->ExecutableDirectory = Utf8ToPath(GetExecutableDirectory());

    Impl->MountContentOfLocked(Impl->ExecutableDirectory, MountPriority::BesideExecutable);
    Impl->MountLocked(
        "shader",
        PathToUtf8(Impl->ExecutableDirectory / "shaders"),
        MountPriority::BesideExecutable,
        false
    );
    Impl->MountPackagesLocked();
    const std::filesystem::path RepoRoot = Impl->MountSourceFoldersLocked();

    if (!Config.CustomContentRoot.empty()) {
        const std::filesystem::path Custom = Utf8ToPath(Config.CustomContentRoot);
        Impl->MountLocked("engine", PathToUtf8(Custom), MountPriority::ChosenByConfig, true);
        Impl->MountLocked("cooked", PathToUtf8(Custom / "cooked"), MountPriority::ChosenByConfig, true);
    }
    if (!Config.GameContentRoot.empty()) {
        Impl->MountLocked("game", Config.GameContentRoot, MountPriority::ChosenByConfig, true);
    }
    Impl->HideReplacedContentLocked();
    Impl->MountLocked("capture", PathToUtf8(Impl->FindCaptureFolder(RepoRoot)), MountPriority::ChosenByConfig, true);
    Impl->MountLocked("save", PathToUtf8(Impl->FindSaveFolder(RepoRoot)), MountPriority::ChosenByConfig, true);
    if (!RepoRoot.empty()) {
        Impl->MountLocked("golden", PathToUtf8(RepoRoot / "tests" / "golden"), MountPriority::SourceTree, false);
    }

    Impl->Initialized = true;
}

void VirtualFileSystem::Shutdown() {
    std::unique_lock Lock(Impl->MountMutex);
    Impl->Mounts.clear();
    Impl->Initialized = false;
}

bool VirtualFileSystem::IsInitialized() const noexcept {
    std::shared_lock Lock(Impl->MountMutex);
    return Impl->Initialized;
}

void VirtualFileSystem::MountDirectory(
    std::string_view Alias,
    std::string_view PhysicalDirectory,
    i32 Priority,
    bool Writable
) {
    std::unique_lock Lock(Impl->MountMutex);
    Impl->MountLocked(Alias, PhysicalDirectory, Priority, Writable);
}

core::Result<void> VirtualFileSystem::MountPak(std::string_view PakFilePath, i32 Priority) {
    std::unique_lock Lock(Impl->MountMutex);
    return Impl->MountPakLocked(PakFilePath, Priority);
}

std::optional<std::string> VirtualFileSystem::FindLooseFile(std::string_view LogicalOrPhysicalPath) const {
    return Impl->FindLooseFile(LogicalOrPhysicalPath, Impl->Config.AllowPhysicalPathFallback);
}

std::optional<std::string> VirtualFileSystem::FindMountedLooseFile(std::string_view LogicalPath) const {
    return Impl->FindLooseFile(LogicalPath, false);
}

std::optional<std::string> VirtualFileSystem::FindContentPath(std::string_view FilePath) const {
    const std::filesystem::path Asked = Utf8ToPath(FilePath);
    if (!Asked.is_absolute()) {
        return std::nullopt;
    }
    // One folder can have several names: a link, a short 8.3 name or other letter case on Windows. Mounts keep the
    // real one.
    std::error_code Error;
    const std::filesystem::path File = std::filesystem::weakly_canonical(Asked, Error);
    std::shared_lock Lock(Impl->MountMutex);
    for (const MountEntry& Mount : Impl->Mounts) {
        if (Mount.Pak != nullptr || Mount.CookedOnly) {
            continue;
        }
        const std::filesystem::path Inside = File.lexically_relative(Mount.PhysicalRoot);
        if (!Inside.empty() && *Inside.begin() != "..") {
            return std::format("{}://{}", Mount.Alias, PathToUtf8(Inside));
        }
    }
    return std::nullopt;
}

std::string VirtualFileSystem::ResolveWritePath(std::string_view LogicalOrPhysicalPath) const {
    return Impl->PathForWriting(LogicalOrPhysicalPath, Impl->Config.AllowPhysicalPathFallback);
}

std::string VirtualFileSystem::ResolveMountedWritePath(std::string_view LogicalPath) const {
    return Impl->PathForWriting(LogicalPath, false);
}

bool VirtualFileSystem::Exists(std::string_view LogicalOrPhysicalPath) const {
    return Impl->Locate(LogicalOrPhysicalPath, Impl->Config.AllowPhysicalPathFallback).has_value();
}

std::optional<u64> VirtualFileSystem::FindFileSizeBytes(std::string_view LogicalOrPhysicalPath) const {
    const std::optional<FileLocation> Location =
        Impl->Locate(LogicalOrPhysicalPath, Impl->Config.AllowPhysicalPathFallback);
    return Location ? std::optional(Location->SizeBytes) : std::nullopt;
}

std::optional<i64> VirtualFileSystem::FindWriteTimeUnixSec(std::string_view LogicalOrPhysicalPath) const {
    const std::optional<FileLocation> Location =
        Impl->Locate(LogicalOrPhysicalPath, Impl->Config.AllowPhysicalPathFallback);
    if (!Location) {
        return std::nullopt;
    }
    std::error_code Ec;
    const std::filesystem::file_time_type WriteTime = std::filesystem::last_write_time(Location->PhysicalPath, Ec);
    if (Ec) {
        return std::nullopt;
    }
    const auto SystemTime = std::chrono::clock_cast<std::chrono::system_clock>(WriteTime);
    return std::chrono::floor<std::chrono::seconds>(SystemTime.time_since_epoch()).count();
}

namespace {

struct ListedFolder {
    std::string Alias;
    std::string BelowMount;  // Without slashes at either end; empty for the whole mount.
    std::string LogicalPrefix;  // "alias://folder/"
};

std::optional<ListedFolder> ParseListedFolder(std::string_view LogicalDirectory) {
    if (LogicalDirectory.empty()) {
        return std::nullopt;
    }
    const std::string Clean = NormalizeSlashes(LogicalDirectory);
    const usize Scheme = Clean.find("://");
    if (Scheme == std::string::npos || Scheme == 0) {
        PLANA_LOG_ERROR("ListFiles('{}') needs an 'alias://' prefix such as 'engine://' or 'game://'", Clean);
        return std::nullopt;
    }
    std::string_view Below = std::string_view(Clean).substr(Scheme + 3);
    Below.remove_prefix(std::min(Below.find_first_not_of('/'), Below.size()));
    Below = Below.substr(0, Below.find_last_not_of('/') + 1);
    if (!Below.empty() && !StaysBelowMount(Below)) {
        return std::nullopt;
    }
    const std::string Alias = Clean.substr(0, Scheme);
    return ListedFolder{
        .Alias = Alias,
        .BelowMount = std::string(Below),
        .LogicalPrefix = std::format("{}://{}{}", Alias, Below, Below.empty() ? "" : "/"),
    };
}

void ListPakFiles(
    const PakIndex& Pak,
    const std::string& LogicalPrefix,
    bool Recursive,
    std::set<std::string>& OutLogicalPaths
) {
    for (auto It = Pak.Files.lower_bound(LogicalPrefix); It != Pak.Files.end() && It->first.starts_with(LogicalPrefix);
         ++It) {
        if (Recursive || It->first.find('/', LogicalPrefix.size()) == std::string::npos) {
            OutLogicalPaths.insert(It->first);
        }
    }
}

template <typename Iterator>
void ListLooseFiles(
    const std::filesystem::path& Folder,
    const std::string& LogicalPrefix,
    std::set<std::string>& OutLogicalPaths
) {
    std::error_code Ec;
    for (Iterator Entries(Folder, std::filesystem::directory_options::skip_permission_denied, Ec);
         !Ec && Entries != Iterator{};
         Entries.increment(Ec)) {
        // A link to nothing, or a file deleted meanwhile, is only left out; it must not end the listing.
        std::error_code EntryError;
        if (Entries->is_regular_file(EntryError)) {
            OutLogicalPaths.insert(LogicalPrefix + PathToUtf8(Entries->path().lexically_relative(Folder)));
        }
    }
    if (Ec) {
        PLANA_LOG_WARN("ListFiles('{}') stopped early: {}", LogicalPrefix, Ec.message());
    }
}

}  // namespace

std::vector<std::string> VirtualFileSystem::ListFiles(
    std::string_view LogicalDirectory,
    std::string_view SuffixFilter,
    bool Recursive
) const {
    const std::optional<ListedFolder> Folder = ParseListedFolder(LogicalDirectory);
    if (!Folder) {
        return {};
    }
    std::shared_lock Lock(Impl->MountMutex);
    std::set<std::string> LogicalPaths;
    for (const MountEntry& Entry : Impl->Mounts) {
        if (Entry.Alias != Folder->Alias) {
            continue;
        }
        if (Entry.Pak != nullptr) {
            ListPakFiles(*Entry.Pak, Folder->LogicalPrefix, Recursive, LogicalPaths);
            continue;
        }
        const std::filesystem::path Physical =
            Folder->BelowMount.empty() ? Entry.PhysicalRoot : Entry.PhysicalRoot / Utf8ToPath(Folder->BelowMount);
        std::error_code Ec;
        if (!std::filesystem::is_directory(Physical, Ec)) {
            continue;
        }
        std::set<std::string> InMount;
        if (Recursive) {
            ListLooseFiles<std::filesystem::recursive_directory_iterator>(Physical, Folder->LogicalPrefix, InMount);
        } else {
            ListLooseFiles<std::filesystem::directory_iterator>(Physical, Folder->LogicalPrefix, InMount);
        }
        if (Entry.CookedOnly) {
            std::erase_if(InMount, [Cooked = Entry.Alias + "://" + std::string(CookedFolder)](const std::string& Path) {
                return !Path.starts_with(Cooked);
            });
        }
        LogicalPaths.merge(InMount);
    }
    std::erase_if(LogicalPaths, [&](const std::string& Path) {
        return !Path.ends_with(SuffixFilter);
    });
    return {LogicalPaths.begin(), LogicalPaths.end()};
}

core::Result<std::string> VirtualFileSystem::ReadText(std::string_view LogicalOrPhysicalPath) const {
    const core::Result<FileLocation> Location = Impl->LocateForRead(LogicalOrPhysicalPath);
    if (!Location) {
        return core::Fail(Location.error());
    }
    std::string Text(static_cast<usize>(Location->SizeBytes), '\0');
    if (core::Result<void> Read =
            ReadLocatedBytes(*Location, 0, std::span(reinterpret_cast<u8*>(Text.data()), Text.size()));
        !Read) {
        return core::Fail(Read.error());
    }
    Impl->ReadCount.fetch_add(1, std::memory_order_relaxed);
    return Text;
}

core::Result<core::Json> VirtualFileSystem::ReadJson(std::string_view LogicalOrPhysicalPath) const {
    const core::Result<std::string> Text = ReadText(LogicalOrPhysicalPath);
    if (!Text) {
        return core::Fail(Text.error());
    }
    core::Result<core::Json> Root = core::Json::Parse(*Text);
    if (!Root) {
        return core::Fail(
            std::move(Root).error().WithContext(std::format("'{}' is not valid JSON", LogicalOrPhysicalPath))
        );
    }
    return Root;
}

core::Result<std::vector<u8>> VirtualFileSystem::ReadBytes(std::string_view LogicalOrPhysicalPath) const {
    const core::Result<FileLocation> Location = Impl->LocateForRead(LogicalOrPhysicalPath);
    if (!Location) {
        return core::Fail(Location.error());
    }
    std::vector<u8> Bytes(static_cast<usize>(Location->SizeBytes));
    if (core::Result<void> Read = ReadLocatedBytes(*Location, 0, Bytes); !Read) {
        return core::Fail(Read.error());
    }
    Impl->ReadCount.fetch_add(1, std::memory_order_relaxed);
    return Bytes;
}

core::Result<usize> VirtualFileSystem::ReadRange(
    std::string_view LogicalOrPhysicalPath,
    u64 OffsetBytes,
    usize SizeBytes,
    std::span<u8> OutBuffer
) const {
    if (OutBuffer.size() < SizeBytes) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "'{}': buffer of {} bytes is smaller than the {} asked for",
                LogicalOrPhysicalPath,
                OutBuffer.size(),
                SizeBytes
            )
        );
    }
    const core::Result<FileLocation> Location = Impl->LocateForRead(LogicalOrPhysicalPath);
    if (!Location) {
        return core::Fail(Location.error());
    }
    if (OffsetBytes > Location->SizeBytes) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "'{}': offset {} is past the end ({} bytes)",
                LogicalOrPhysicalPath,
                OffsetBytes,
                Location->SizeBytes
            )
        );
    }
    const auto ToRead = static_cast<usize>(std::min<u64>(Location->SizeBytes - OffsetBytes, SizeBytes));
    if (core::Result<void> Read = ReadLocatedBytes(*Location, OffsetBytes, OutBuffer.first(ToRead)); !Read) {
        return core::Fail(Read.error());
    }
    Impl->RangeReadCount.fetch_add(1, std::memory_order_relaxed);
    Impl->RangeBytesRead.fetch_add(static_cast<u64>(ToRead), std::memory_order_relaxed);
    return ToRead;
}

core::Result<void> VirtualFileSystem::WriteTextAtomic(std::string_view LogicalOrPhysicalPath, std::string_view Text) {
    const std::span<const u8> RawSpan(reinterpret_cast<const u8*>(Text.data()), Text.size());
    return WriteBytesAtomic(LogicalOrPhysicalPath, RawSpan);
}

core::Result<void> VirtualFileSystem::WriteBytesAtomic(
    std::string_view LogicalOrPhysicalPath,
    std::span<const u8> Bytes
) {
    const std::string Physical = ResolveWritePath(LogicalOrPhysicalPath);
    if (Physical.empty()) {
        if (Impl->IsBareRelativePath(LogicalOrPhysicalPath)) {
            return core::Fail(
                core::ErrorCode::Refused,
                std::format(
                    "'{}' names no mount; write to a mounted root such as 'engine://{}', never the working directory",
                    LogicalOrPhysicalPath,
                    LogicalOrPhysicalPath
                )
            );
        }
        return core::Fail(
            core::ErrorCode::Refused,
            std::format("'{}' resolves to no writable location", LogicalOrPhysicalPath)
        );
    }
    if (core::Result<void> Written = WriteFileAtomic(Utf8ToPath(Physical), Bytes); !Written) {
        return core::Fail(Written.error().WithContext(std::format("atomic write failed for '{}'", Physical)));
    }
    const std::scoped_lock Lock(Impl->WriteMutex);
    Impl->Writes[Physical] = ++Impl->WriteCount;
    return {};
}

core::Result<void> VirtualFileSystem::RemoveFile(std::string_view LogicalPath) {
    const std::string Physical = ResolveMountedWritePath(LogicalPath);
    if (Physical.empty()) {
        return core::Fail(core::ErrorCode::Refused, std::format("'{}' resolves to no writable location", LogicalPath));
    }
    const std::filesystem::path Path = Utf8ToPath(Physical);
    if (!LocateLooseFile(Path)) {
        return core::Fail(core::ErrorCode::NotFound, std::format("'{}': file not found", LogicalPath));
    }
    std::error_code Ec;
    std::filesystem::remove(Path, Ec);
    if (Ec) {
        return core::Fail(core::ErrorCode::IoFailed, std::format("'{}' was not deleted: {}", Physical, Ec.message()));
    }
    return {};
}

u64 VirtualFileSystem::GetWriteCount() const {
    const std::scoped_lock Lock(Impl->WriteMutex);
    return Impl->WriteCount;
}

std::vector<std::string> VirtualFileSystem::ListFilesWrittenSince(u64 WriteCount) const {
    const std::scoped_lock Lock(Impl->WriteMutex);
    std::vector<std::string> Files;
    for (const auto& [File, Number] : Impl->Writes) {
        if (Number > WriteCount) {
            Files.push_back(File);
        }
    }
    return Files;
}

core::Json VirtualFileSystem::Inspect() const {
    std::shared_lock Lock(Impl->MountMutex);
    core::Json MountsJson = core::Json::MakeArray();
    for (const MountEntry& Entry : Impl->Mounts) {
        MountsJson.PushBack({
            {"alias", Entry.Alias},
            {"physical_root", PathToUtf8(Entry.PhysicalRoot)},
            {"priority", Entry.Priority},
            {"writable", Entry.Writable},
            {"cooked_only", Entry.CookedOnly},
            {"pak", Entry.Pak != nullptr},
        });
    }

    return core::Json{
        {"subsystem", "plana::platform::VirtualFileSystem"},
        {"initialized", Impl->Initialized},
        {"executable_dir", PathToUtf8(Impl->ExecutableDirectory)},
        {"read_count", Impl->ReadCount.load(std::memory_order_relaxed)},
        {"range_read_count", Impl->RangeReadCount.load(std::memory_order_relaxed)},
        {"range_bytes_read", Impl->RangeBytesRead.load(std::memory_order_relaxed)},
        {"write_count", GetWriteCount()},
        {"mounts", std::move(MountsJson)},
    };
}

}  // namespace plana::platform

#include "plana/platform/FileSystem.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <unordered_set>

#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/PakFile.h"
#include "plana/platform/Process.h"

#if defined(_WIN32)
#include <Windows.h>
#elif defined(__linux__)
#include <unistd.h>
#endif

namespace plana::platform {

namespace {

struct MountEntry {
    std::string Alias;
    std::filesystem::path PhysicalRoot;
    i32 Priority = 0;
    bool Writable = false;
    std::shared_ptr<const PakIndex> Pak{};
};

struct FileLocation {
    std::filesystem::path PhysicalPath;
    u64 OffsetBytes = 0;
    u64 SizeBytes = 0;
    bool InPak = false;
};

std::optional<FileLocation> FindLooseFile(const std::filesystem::path& Path) {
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
    if (Entry.Pak == nullptr) {
        return FindLooseFile(Entry.PhysicalRoot / Utf8ToPath(Subpath));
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

bool TrySplitExplicitScheme(std::string_view Clean, std::string& OutAlias, std::string& OutSubpath) {
    const usize SchemePosition = Clean.find("://");
    if (SchemePosition == std::string::npos) {
        OutAlias.clear();
        OutSubpath.clear();
        return false;
    }
    OutAlias.assign(Clean.substr(0, SchemePosition));
    OutSubpath.assign(Clean.substr(SchemePosition + 3));
    while (!OutSubpath.empty() && OutSubpath.front() == '/') {
        OutSubpath.erase(OutSubpath.begin());
    }
    return true;
}

bool IsUnsafeMountSubpath(std::string_view PathText) {
    if (PathText.empty()) {
        return true;
    }
    // ':' is rejected on every platform: on Windows it names a drive ("C:/...") or an NTFS alternate data stream
    // ("file.json:stream"); on Linux it would be a plain directory name, so the same logical path would mean
    // different files per platform. Logical content paths stay portable and sandboxed everywhere.
    if (PathText.find(':') != std::string_view::npos) {
        return true;
    }
    const std::filesystem::path Candidate = Utf8ToPath(PathText);
    if (Candidate.is_absolute() || Candidate.has_root_name() || Candidate.has_root_directory()) {
        return true;
    }
    for (const auto& Part : Candidate) {
        if (Part == "..") {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool IsContentRootAlias(std::string_view Alias) noexcept {
    return Alias == "engine" || Alias == "game";
}

}  // namespace

struct VirtualFileSystem::ImplState {
    mutable std::shared_mutex MountMutex;
    VfsConfig Config{};
    std::filesystem::path ExecutableDirectory;
    std::vector<MountEntry> Mounts;
    mutable std::atomic<u64> ReadCount{0};
    mutable std::atomic<u64> RangeReadCount{0};
    mutable std::atomic<u64> RangeBytesRead{0};
    std::atomic<u64> WriteCount{0};
    bool Initialized = false;
    mutable std::mutex WarnMutex;
    mutable std::unordered_set<std::string> WarnedBarePaths;

    [[nodiscard]] bool IsBareRelativePath(std::string_view RawPath) const {
        const std::string Clean = NormalizeSlashes(RawPath);
        std::string Alias;
        std::string Subpath;
        if (Clean.empty() || TrySplitExplicitScheme(Clean, Alias, Subpath) || Clean.front() == '/') {
            return false;
        }
        const std::filesystem::path Direct = Utf8ToPath(Clean);
        if (Direct.is_absolute() || Direct.has_root_name() || Direct.has_root_directory()) {
            return false;
        }
        const usize FirstSlash = Clean.find('/');
        if (FirstSlash == std::string::npos) {
            return true;
        }
        const std::string_view Leading(Clean.data(), FirstSlash);
        std::shared_lock Lock(MountMutex);
        return IsContentRootAlias(Leading) || !HasMountAliasUnlocked(Leading);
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

    [[nodiscard]] bool HasMountAliasUnlocked(std::string_view Alias) const noexcept {
        for (const MountEntry& Entry : Mounts) {
            if (Entry.Alias == Alias) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] std::optional<FileLocation> FindInAliasUnlocked(
        std::string_view Alias,
        std::string_view Subpath
    ) const {
        for (const MountEntry& Entry : Mounts) {
            if (Entry.Alias == Alias) {
                if (std::optional<FileLocation> Found = FindInMount(Entry, Subpath)) {
                    return Found;
                }
            }
        }
        return std::nullopt;
    }

    [[nodiscard]] std::optional<FileLocation> Locate(std::string_view LogicalOrPhysicalPath, bool AllowPhysical) const {
        if (LogicalOrPhysicalPath.empty()) {
            return std::nullopt;
        }

        std::shared_lock Lock(MountMutex);
        const std::string Clean = NormalizeSlashes(LogicalOrPhysicalPath);

        std::string Alias;
        std::string Subpath;
        if (TrySplitExplicitScheme(Clean, Alias, Subpath)) {
            if (Alias.empty() || IsUnsafeMountSubpath(Subpath)) {
                return std::nullopt;
            }
            return FindInAliasUnlocked(Alias, Subpath);
        }

        // 2. Leading '/alias/subpath' is treated as a mount ONLY when 'alias' is actually mounted
        //    (preserving POSIX '/tmp/...' and UNC '//server/share/...' physical paths).
        if (Clean.size() >= 2 && Clean[0] == '/' && Clean[1] != '/') {
            const std::string_view Trimmed(Clean.data() + 1, Clean.size() - 1);
            const usize SlashPosition = Trimmed.find('/');
            if (SlashPosition != std::string_view::npos) {
                const std::string_view Leading = Trimmed.substr(0, SlashPosition);
                const std::string_view Remainder = Trimmed.substr(SlashPosition + 1);
                if (HasMountAliasUnlocked(Leading)) {
                    if (IsContentRootAlias(Leading) || IsUnsafeMountSubpath(Remainder)) {
                        return std::nullopt;
                    }
                    return FindInAliasUnlocked(Leading, Remainder);
                }
            }
        }

        const std::filesystem::path Direct = Utf8ToPath(LogicalOrPhysicalPath);
        if (Direct.is_absolute() || Direct.has_root_name() || Direct.has_root_directory()) {
            return AllowPhysical ? FindLooseFile(Direct) : std::nullopt;
        }

        if (!IsUnsafeMountSubpath(Clean)) {
            const usize FirstSlash = Clean.find('/');
            if (FirstSlash != std::string::npos) {
                const std::string_view Leading(Clean.data(), FirstSlash);
                const std::string_view Remainder(Clean.data() + FirstSlash + 1, Clean.size() - FirstSlash - 1);
                if (!IsContentRootAlias(Leading) && !IsUnsafeMountSubpath(Remainder)) {
                    if (std::optional<FileLocation> Found = FindInAliasUnlocked(Leading, Remainder)) {
                        return Found;
                    }
                    if (HasMountAliasUnlocked(Leading)) {
                        return std::nullopt;
                    }
                }
            }
        }

        return AllowPhysical ? FindLooseFile(Direct) : std::nullopt;
    }

    [[nodiscard]] std::optional<FileLocation> LocateForRead(std::string_view Path) const {
        std::optional<FileLocation> Location = Locate(Path, Config.AllowPhysicalPathFallback);
        if (!Location) {
            WarnIfBareReadPath(Path);
        }
        return Location;
    }

    [[nodiscard]] std::string LocatedPhysicalPath(std::string_view Path, bool AllowPhysical) const {
        const std::optional<FileLocation> Location = Locate(Path, AllowPhysical);
        return Location && !Location->InPak ? PathToUtf8(Location->PhysicalPath) : std::string{};
    }

    core::Result<void> MountPakUnlocked(std::string_view PakPath, i32 Priority) {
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
        SortMountsUnlocked();
        return {};
    }

    void SortMountsUnlocked() {
        std::ranges::stable_sort(Mounts, [](const MountEntry& Lhs, const MountEntry& Rhs) {
            return Lhs.Priority > Rhs.Priority;
        });
    }

    bool MountUnlocked(std::string_view Alias, std::string_view PhysicalDirectory, i32 Priority, bool Writable) {
        if (Alias.empty() || PhysicalDirectory.empty()) {
            return false;
        }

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
                SortMountsUnlocked();
                return true;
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
        SortMountsUnlocked();
        return true;
    }
};

VirtualFileSystem::VirtualFileSystem()
    : Impl(std::make_unique<ImplState>()) {}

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
    std::error_code Ec;
#if defined(_WIN32)
    std::wstring Buffer(2048, L'\0');
    const DWORD Length = GetModuleFileNameW(nullptr, Buffer.data(), static_cast<DWORD>(Buffer.size()));
    if (Length > 0 && Length < Buffer.size()) {
        Buffer.resize(Length);
        const std::filesystem::path ExePath(Buffer);
        return PathToUtf8(ExePath.parent_path());
    }
#elif defined(__linux__)
    std::string Buffer(2048, '\0');
    const ssize_t Length = readlink("/proc/self/exe", Buffer.data(), Buffer.size() - 1);
    if (Length > 0) {
        Buffer.resize(static_cast<usize>(Length));
        const std::filesystem::path ExePath = Utf8ToPath(Buffer);
        return PathToUtf8(ExePath.parent_path());
    }
#endif
    return PathToUtf8(std::filesystem::current_path(Ec));
}

bool VirtualFileSystem::Initialize(const VfsConfig& Config) {
    std::unique_lock Lock(Impl->MountMutex);
    Impl->Mounts.clear();
    Impl->Config = Config;
    Impl->ReadCount.store(0, std::memory_order_relaxed);
    Impl->RangeReadCount.store(0, std::memory_order_relaxed);
    Impl->RangeBytesRead.store(0, std::memory_order_relaxed);
    Impl->WriteCount.store(0, std::memory_order_relaxed);

    std::error_code Ec;
    Impl->ExecutableDirectory = Utf8ToPath(GetExecutableDirectory());
    if (Impl->ExecutableDirectory.empty()) {
        Impl->ExecutableDirectory = std::filesystem::current_path(Ec);
    }

    const auto MountEngineContent = [this](const std::filesystem::path& Root, i32 Priority) {
        Impl->MountUnlocked("engine", PathToUtf8(Root), Priority, true);
    };

    const std::filesystem::path GameRelative = Config.GameProjectName.empty()
        ? std::filesystem::path{}
        : std::filesystem::path("games") / Utf8ToPath(Config.GameProjectName) / "content";
    const auto MountGameContent = [this, &GameRelative, &Ec](const std::filesystem::path& Base, i32 Priority) {
        if (!GameRelative.empty() && std::filesystem::is_directory(Base / GameRelative, Ec)) {
            Impl->MountUnlocked("game", PathToUtf8(Base / GameRelative), Priority, true);
        }
    };

    MountEngineContent(Impl->ExecutableDirectory / "content", 50);
    MountGameContent(Impl->ExecutableDirectory, 50);
    Impl->MountUnlocked("cooked", PathToUtf8(Impl->ExecutableDirectory / "content" / "cooked"), 50, true);
    Impl->MountUnlocked("shader", PathToUtf8(Impl->ExecutableDirectory / "shaders"), 50, false);
    std::vector<std::filesystem::path> PakFiles;
    for (const auto& Entry :
         std::filesystem::directory_iterator(Impl->ExecutableDirectory / PackageDataFolderName, Ec)) {
        if (Entry.path().extension() == ".pak") {
            PakFiles.push_back(Entry.path());
        }
    }
    std::ranges::sort(PakFiles);
    for (const std::filesystem::path& PakFile : PakFiles) {
        if (core::Result<void> Mounted = Impl->MountPakUnlocked(PathToUtf8(PakFile), 55); !Mounted) {
            PLANA_LOG_ERROR("{}", Mounted.error().Message);
        }
    }

    std::filesystem::path Probe = Impl->ExecutableDirectory;
    std::filesystem::path SourceRepoRoot;
    for (i32 Depth = 0; Depth < 4 && !Probe.empty(); ++Depth) {
        const bool IsSourceRepoRoot = std::filesystem::exists(Probe / "CMakeLists.txt", Ec);
        if (IsSourceRepoRoot && SourceRepoRoot.empty() && std::filesystem::exists(Probe / "content", Ec)) {
            SourceRepoRoot = Probe;
        }
        const i32 SourceRootPriority = IsSourceRepoRoot ? 60 : 20;
        if (std::filesystem::exists(Probe / "content", Ec)) {
            MountEngineContent(Probe / "content", SourceRootPriority);
            MountGameContent(Probe, SourceRootPriority);
            Impl->MountUnlocked("cooked", PathToUtf8(Probe / "content" / "cooked"), SourceRootPriority, true);
        }
        if (std::filesystem::exists(Probe / "engine" / "render" / "shaders", Ec)) {
            Impl->MountUnlocked(
                "shader",
                PathToUtf8(Probe / "engine" / "render" / "shaders"),
                SourceRootPriority,
                false
            );
        }
        const std::filesystem::path Parent = Probe.parent_path();
        if (Parent == Probe) {
            break;
        }
        Probe = Parent;
    }

    if (!Config.CustomContentRoot.empty()) {
        MountEngineContent(Utf8ToPath(Config.CustomContentRoot), 100);
        const std::filesystem::path CustomCooked = Utf8ToPath(Config.CustomContentRoot) / "cooked";
        Impl->MountUnlocked("cooked", PathToUtf8(CustomCooked), 100, true);
    }
    if (!Config.GameContentRoot.empty()) {
        Impl->MountUnlocked("game", Config.GameContentRoot, 100, true);
    }

    std::filesystem::path CaptureRoot = Utf8ToPath(Config.CaptureDirectory);
    if (CaptureRoot.empty()) {
        CaptureRoot =
            SourceRepoRoot.empty() ? Impl->ExecutableDirectory / "captures" : SourceRepoRoot / "scratch" / "captures";
    }
    Impl->MountUnlocked("capture", PathToUtf8(CaptureRoot), 100, true);
    const std::string SaveFolderName = Config.GameProjectName.empty() ? std::string("plana") : Config.GameProjectName;
    std::filesystem::path SaveRoot = Utf8ToPath(Config.SaveDirectory);
    if (SaveRoot.empty()) {
        std::filesystem::path UserData = Utf8ToPath(GetUserDataDirectory(SaveFolderName));
        if (UserData.empty()) {
            UserData = Impl->ExecutableDirectory / Utf8ToPath(SaveFolderName);
        }
        SaveRoot = SourceRepoRoot.empty() ? UserData / "saves"
                                          : SourceRepoRoot / "scratch" / "saves" / Utf8ToPath(SaveFolderName);
    }
    Impl->MountUnlocked("save", PathToUtf8(SaveRoot), 100, true);
    if (!SourceRepoRoot.empty()) {
        Impl->MountUnlocked("golden", PathToUtf8(SourceRepoRoot / "tests" / "golden"), 60, false);
    }

    Impl->Initialized = true;
    return true;
}

void VirtualFileSystem::Shutdown() {
    if (!Impl) {
        return;
    }
    std::unique_lock Lock(Impl->MountMutex);
    Impl->Mounts.clear();
    Impl->Initialized = false;
}

bool VirtualFileSystem::IsInitialized() const noexcept {
    if (!Impl) {
        return false;
    }
    std::shared_lock Lock(Impl->MountMutex);
    return Impl->Initialized;
}

bool VirtualFileSystem::MountDirectory(
    std::string_view Alias,
    std::string_view PhysicalDirectory,
    i32 Priority,
    bool Writable
) {
    std::unique_lock Lock(Impl->MountMutex);
    return Impl->MountUnlocked(Alias, PhysicalDirectory, Priority, Writable);
}

core::Result<void> VirtualFileSystem::MountPak(std::string_view PakFilePath, i32 Priority) {
    std::unique_lock Lock(Impl->MountMutex);
    return Impl->MountPakUnlocked(PakFilePath, Priority);
}

std::string VirtualFileSystem::ResolveReadPath(std::string_view LogicalOrPhysicalPath) const {
    return Impl->LocatedPhysicalPath(LogicalOrPhysicalPath, Impl->Config.AllowPhysicalPathFallback);
}

std::string VirtualFileSystem::ResolveMountedReadPath(std::string_view LogicalPath) const {
    return Impl->LocatedPhysicalPath(LogicalPath, false);
}

std::string VirtualFileSystem::ResolveWritePath(std::string_view LogicalOrPhysicalPath) const {
    return ResolveWritePathImpl(LogicalOrPhysicalPath, Impl->Config.AllowPhysicalPathFallback);
}

std::string VirtualFileSystem::ResolveMountedWritePath(std::string_view LogicalPath) const {
    return ResolveWritePathImpl(LogicalPath, false);
}

std::string VirtualFileSystem::ResolveWritePathImpl(std::string_view LogicalOrPhysicalPath, bool AllowPhysical) const {
    if (LogicalOrPhysicalPath.empty()) {
        return {};
    }

    std::shared_lock Lock(Impl->MountMutex);
    const std::string Clean = NormalizeSlashes(LogicalOrPhysicalPath);

    std::string Alias;
    std::string Subpath;
    if (TrySplitExplicitScheme(Clean, Alias, Subpath)) {
        if (Alias.empty() || IsUnsafeMountSubpath(Subpath)) {
            return {};
        }
        const std::filesystem::path RelativeSubpath = Utf8ToPath(Subpath);
        for (const MountEntry& Entry : Impl->Mounts) {
            if (Entry.Alias == Alias && Entry.Writable) {
                return PathToUtf8(Entry.PhysicalRoot / RelativeSubpath);
            }
        }
        return {};
    }

    if (Clean.size() >= 2 && Clean[0] == '/' && Clean[1] != '/') {
        const std::string_view Trimmed(Clean.data() + 1, Clean.size() - 1);
        const usize SlashPosition = Trimmed.find('/');
        if (SlashPosition != std::string_view::npos) {
            const std::string_view Leading = Trimmed.substr(0, SlashPosition);
            const std::string_view Remainder = Trimmed.substr(SlashPosition + 1);
            if (Impl->HasMountAliasUnlocked(Leading)) {
                if (IsContentRootAlias(Leading) || IsUnsafeMountSubpath(Remainder)) {
                    return {};
                }
                const std::filesystem::path RelativeRemainder = Utf8ToPath(Remainder);
                for (const MountEntry& Entry : Impl->Mounts) {
                    if (Entry.Alias == Leading && Entry.Writable) {
                        return PathToUtf8(Entry.PhysicalRoot / RelativeRemainder);
                    }
                }
                return {};
            }
        }
    }

    const std::filesystem::path RawPath = Utf8ToPath(LogicalOrPhysicalPath);
    if (RawPath.is_absolute() || RawPath.has_root_name() || RawPath.has_root_directory()) {
        if (AllowPhysical) {
            return PathToUtf8(RawPath);
        }
        return {};
    }

    if (!IsUnsafeMountSubpath(Clean)) {
        const usize FirstSlash = Clean.find('/');
        if (FirstSlash != std::string::npos) {
            const std::string_view Leading(Clean.data(), FirstSlash);
            const std::string_view Remainder(Clean.data() + FirstSlash + 1, Clean.size() - FirstSlash - 1);
            if (!IsContentRootAlias(Leading) && !IsUnsafeMountSubpath(Remainder)) {
                const std::filesystem::path RelativeRemainder = Utf8ToPath(Remainder);
                for (const MountEntry& Entry : Impl->Mounts) {
                    if (Entry.Alias == Leading && Entry.Writable) {
                        return PathToUtf8(Entry.PhysicalRoot / RelativeRemainder);
                    }
                }
                if (Impl->HasMountAliasUnlocked(Leading)) {
                    return {};
                }
            }
        }
    }

    return {};
}

bool VirtualFileSystem::Exists(std::string_view LogicalOrPhysicalPath) const {
    return Impl->Locate(LogicalOrPhysicalPath, Impl->Config.AllowPhysicalPathFallback).has_value();
}

bool VirtualFileSystem::GetFileSize(std::string_view LogicalOrPhysicalPath, u64& OutSizeBytes) const {
    const std::optional<FileLocation> Location =
        Impl->Locate(LogicalOrPhysicalPath, Impl->Config.AllowPhysicalPathFallback);
    OutSizeBytes = Location ? Location->SizeBytes : 0;
    return Location.has_value();
}

std::vector<std::string> VirtualFileSystem::ListFiles(
    std::string_view LogicalDirectory,
    std::string_view SuffixFilter,
    bool Recursive
) const {
    std::vector<std::string> Results;
    if (LogicalDirectory.empty()) {
        return Results;
    }

    const std::string Clean = NormalizeSlashes(LogicalDirectory);
    std::string Alias;
    std::string SubDirectory;
    if (!TrySplitExplicitScheme(Clean, Alias, SubDirectory) || Alias.empty()) {
        PLANA_LOG_ERROR("ListFiles('{}') needs an 'alias://' prefix such as 'engine://' or 'game://'", Clean);
        return Results;
    }
    const std::string ResultPrefix = Alias + "://";

    std::shared_lock Lock(Impl->MountMutex);
    while (!SubDirectory.empty() && SubDirectory.back() == '/') {
        SubDirectory.pop_back();
    }
    if (!SubDirectory.empty() && IsUnsafeMountSubpath(SubDirectory)) {
        return Results;
    }

    std::unordered_set<std::string> Seen;
    std::error_code Ec;
    const std::filesystem::path RelativeSubDirectory =
        SubDirectory.empty() ? std::filesystem::path{} : Utf8ToPath(SubDirectory);
    for (const MountEntry& Entry : Impl->Mounts) {
        if (Entry.Alias != Alias) {
            continue;
        }
        if (Entry.Pak != nullptr) {
            const std::string Prefix = SubDirectory.empty() ? ResultPrefix : ResultPrefix + SubDirectory + "/";
            for (auto It = Entry.Pak->Files.lower_bound(Prefix);
                 It != Entry.Pak->Files.end() && It->first.starts_with(Prefix);
                 ++It) {
                const std::string_view Below = std::string_view(It->first).substr(Prefix.size());
                if ((Recursive || Below.find('/') == std::string_view::npos) && Below.ends_with(SuffixFilter) &&
                    Seen.insert(It->first).second) {
                    Results.push_back(It->first);
                }
            }
            continue;
        }
        const std::filesystem::path DirectoryPath =
            SubDirectory.empty() ? Entry.PhysicalRoot : (Entry.PhysicalRoot / RelativeSubDirectory);
        if (!std::filesystem::exists(DirectoryPath, Ec) || !std::filesystem::is_directory(DirectoryPath, Ec)) {
            continue;
        }
        const auto AddEntry = [&](const std::filesystem::directory_entry& DirectoryEntry) {
            if (!DirectoryEntry.is_regular_file(Ec)) {
                return;
            }
            const std::string FileName = PathToUtf8(DirectoryEntry.path().filename());
            if (!SuffixFilter.empty() && !FileName.ends_with(SuffixFilter)) {
                return;
            }
            const std::string RelativePath = PathToUtf8(DirectoryEntry.path().lexically_relative(DirectoryPath));
            std::string LogicalPath = ResultPrefix;
            if (SubDirectory.empty()) {
                LogicalPath.append(RelativePath);
            } else {
                LogicalPath.reserve(ResultPrefix.size() + SubDirectory.size() + 1u + RelativePath.size());
                LogicalPath.append(SubDirectory);
                LogicalPath.push_back('/');
                LogicalPath.append(RelativePath);
            }
            if (Seen.insert(LogicalPath).second) {
                Results.push_back(std::move(LogicalPath));
            }
        };
        if (Recursive) {
            for (const auto& DirectoryEntry : std::filesystem::recursive_directory_iterator(
                     DirectoryPath,
                     std::filesystem::directory_options::skip_permission_denied,
                     Ec
                 )) {
                if (Ec) {
                    break;
                }
                AddEntry(DirectoryEntry);
            }
        } else {
            for (const auto& DirectoryEntry : std::filesystem::directory_iterator(DirectoryPath, Ec)) {
                if (Ec) {
                    break;
                }
                AddEntry(DirectoryEntry);
            }
        }
    }

    std::ranges::sort(Results);
    return Results;
}

core::Result<std::string> VirtualFileSystem::ReadText(std::string_view LogicalOrPhysicalPath) const {
    const std::optional<FileLocation> Location = Impl->LocateForRead(LogicalOrPhysicalPath);
    if (!Location) {
        return core::Fail(core::ErrorCode::NotFound, std::format("'{}': file not found", LogicalOrPhysicalPath));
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

core::Result<std::vector<u8>> VirtualFileSystem::ReadBytes(std::string_view LogicalOrPhysicalPath) const {
    const std::optional<FileLocation> Location = Impl->LocateForRead(LogicalOrPhysicalPath);
    if (!Location) {
        return core::Fail(core::ErrorCode::NotFound, std::format("'{}': file not found", LogicalOrPhysicalPath));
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
    const std::optional<FileLocation> Location = Impl->LocateForRead(LogicalOrPhysicalPath);
    if (!Location) {
        return core::Fail(core::ErrorCode::NotFound, std::format("'{}': file not found", LogicalOrPhysicalPath));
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
    Impl->WriteCount.fetch_add(1, std::memory_order_relaxed);
    return {};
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
        {"write_count", Impl->WriteCount.load(std::memory_order_relaxed)},
        {"mounts", std::move(MountsJson)},
    };
}

}  // namespace plana::platform

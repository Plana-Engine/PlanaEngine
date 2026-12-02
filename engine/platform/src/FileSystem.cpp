#include "plana/platform/FileSystem.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <mutex>
#include <nlohmann/json.hpp>
#include <shared_mutex>
#include <unordered_set>

#include "plana/core/Log.h"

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
};

std::filesystem::path Utf8ToPath(std::string_view Utf8) {
    const std::u8string_view U8View(reinterpret_cast<const char8_t*>(Utf8.data()), Utf8.size());
    return {U8View};
}

std::string PathToUtf8(const std::filesystem::path& Path) {
    const std::u8string U8Str = Path.generic_u8string();
    return {reinterpret_cast<const char*>(U8Str.data()), U8Str.size()};
}

std::string NormalizeSlashes(std::string_view Raw) {
    std::string Out(Raw);
    std::ranges::replace(Out, '\\', '/');
    // Collapse 3+ leading slashes to '//' so UNC '//server/share' stays intact.
    while (Out.size() > 2 && Out[0] == '/' && Out[1] == '/' && Out[2] == '/') {
        Out.erase(Out.begin());
    }
    return Out;
}

bool TrySplitExplicitScheme(std::string_view Clean, std::string& OutAlias, std::string& OutSubpath) {
    const usize SchemePos = Clean.find("://");
    if (SchemePos == std::string::npos) {
        OutAlias.clear();
        OutSubpath.clear();
        return false;
    }
    OutAlias.assign(Clean.substr(0, SchemePos));
    OutSubpath.assign(Clean.substr(SchemePos + 3));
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

std::atomic<u64> TempFileCounter{1};

bool WriteBufferAtomicToPath(const std::string& Physical, std::span<const u8> Bytes) {
    if (Physical.empty()) {
        return false;
    }

    std::error_code Ec;
    const std::filesystem::path TargetPath = Utf8ToPath(Physical);
    if (TargetPath.has_parent_path()) {
        std::filesystem::create_directories(TargetPath.parent_path(), Ec);
    }

    const u64 Seq = TempFileCounter.fetch_add(1, std::memory_order_relaxed);
    std::filesystem::path TempPath = TargetPath;
    TempPath += ".tmp." + std::to_string(Seq);

    {
        std::ofstream Out(TempPath, std::ios::binary | std::ios::trunc);
        if (!Out.is_open()) {
            PLANA_LOG_ERROR("VFS", "Failed to open temp file for atomic write: {}", PathToUtf8(TempPath));
            return false;
        }
        if (!Bytes.empty()) {
            Out.write(reinterpret_cast<const char*>(Bytes.data()), static_cast<std::streamsize>(Bytes.size()));
        }
        Out.flush();
        if (!Out.good()) {
            Out.close();
            std::filesystem::remove(TempPath, Ec);
            return false;
        }
    }

    std::filesystem::rename(TempPath, TargetPath, Ec);
    if (Ec) {
        std::filesystem::remove(TargetPath, Ec);
        Ec.clear();
        std::filesystem::rename(TempPath, TargetPath, Ec);
        if (Ec) {
            std::filesystem::remove(TempPath, Ec);
            PLANA_LOG_ERROR("VFS", "Atomic rename failed for '{}'", PathToUtf8(TargetPath));
            return false;
        }
    }

    return true;
}

// Content roots ('engine', 'game') are addressed only as 'engine://x' / 'game://x', never as 'engine/x' or
// '/engine/x', so one content file has exactly one spelling.
[[nodiscard]] bool IsContentRootAlias(std::string_view Alias) noexcept {
    return Alias == "engine" || Alias == "game";
}

}  // namespace

struct VirtualFileSystem::ImplState {
    mutable std::shared_mutex MountMutex;
    VfsConfig Config{};
    std::filesystem::path ExecutableDir;
    std::vector<MountEntry> Mounts;
    mutable std::atomic<u64> ReadCount{0};
    mutable std::atomic<u64> RangeReadCount{0};
    mutable std::atomic<u64> RangeBytesRead{0};
    std::atomic<u64> WriteCount{0};
    bool Initialized = false;
    mutable std::mutex WarnMutex;
    mutable std::unordered_set<std::string> WarnedBarePaths;

    // A relative path that names no mount: neither 'alias://x' nor a leading non-content mount ('cooked/x').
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

    // Logs once per path when a read or write used a relative path without a content root prefix: reads fail
    // (no prefix-less fallback into a content root), writes go to the working directory.
    void WarnIfBarePath(std::string_view Path, bool UsedWorkingDirectory) const {
        if (!IsBareRelativePath(Path)) {
            return;
        }
        {
            std::scoped_lock WarnLock(WarnMutex);
            if (!WarnedBarePaths.emplace(Path).second) {
                return;
            }
        }
        if (UsedWorkingDirectory) {
            PLANA_LOG_WARN(
                "VFS",
                "'{}' has no 'engine://' or 'game://' prefix and is treated as a path relative to the working "
                "directory",
                Path
            );
        } else {
            PLANA_LOG_ERROR(
                "VFS",
                "'{}' has no 'engine://' or 'game://' prefix; content paths must name their root (e.g. 'engine://{}')",
                Path,
                Path
            );
        }
    }

    [[nodiscard]] bool HasMountAliasUnlocked(std::string_view Alias) const noexcept {
        for (const MountEntry& Entry : Mounts) {
            if (Entry.Alias == Alias) {
                return true;
            }
        }
        return false;
    }

    void SortMountsUnlocked() {
        std::ranges::stable_sort(Mounts, [](const MountEntry& Lhs, const MountEntry& Rhs) {
            return Lhs.Priority > Rhs.Priority;
        });
    }

    bool MountUnlocked(std::string_view Alias, std::string_view PhysicalDir, i32 Priority, bool Writable) {
        if (Alias.empty() || PhysicalDir.empty()) {
            return false;
        }

        std::error_code Ec;
        const std::filesystem::path RawRoot = Utf8ToPath(PhysicalDir);
        std::filesystem::path NormRoot = std::filesystem::weakly_canonical(RawRoot, Ec);
        if (Ec || NormRoot.empty()) {
            NormRoot = RawRoot.lexically_normal();
        }

        for (MountEntry& Existing : Mounts) {
            if (Existing.Alias == Alias && Existing.PhysicalRoot == NormRoot) {
                Existing.Priority = std::max(Existing.Priority, Priority);
                Existing.Writable = Existing.Writable || Writable;
                SortMountsUnlocked();
                return true;
            }
        }

        Mounts.push_back(
            MountEntry{
                .Alias = std::string(Alias),
                .PhysicalRoot = std::move(NormRoot),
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

std::string VirtualFileSystem::GetExecutableDirectory() {
    std::error_code Ec;
#if defined(_WIN32)
    std::wstring Buffer(2048, L'\0');
    const DWORD Len = GetModuleFileNameW(nullptr, Buffer.data(), static_cast<DWORD>(Buffer.size()));
    if (Len > 0 && Len < Buffer.size()) {
        Buffer.resize(Len);
        const std::filesystem::path ExePath(Buffer);
        return PathToUtf8(ExePath.parent_path());
    }
#elif defined(__linux__)
    std::string Buffer(2048, '\0');
    const ssize_t Len = readlink("/proc/self/exe", Buffer.data(), Buffer.size() - 1);
    if (Len > 0) {
        Buffer.resize(static_cast<usize>(Len));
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
    Impl->ExecutableDir = Utf8ToPath(GetExecutableDirectory());
    if (Impl->ExecutableDir.empty()) {
        Impl->ExecutableDir = std::filesystem::current_path(Ec);
    }

    // Every engine content root is the 'engine' alias. Content files are only reachable through an explicit
    // 'engine://' or 'game://' prefix; there is no prefix-less fallback into a content root.
    const auto MountEngineContent = [this](const std::filesystem::path& Root, i32 Priority) {
        Impl->MountUnlocked("engine", PathToUtf8(Root), Priority, true);
    };

    // The active game project's own content root ('game://'); 'local' and 'cooked' stay inside it.
    const std::filesystem::path GameRel = Config.GameProjectName.empty()
        ? std::filesystem::path{}
        : std::filesystem::path("games") / Utf8ToPath(Config.GameProjectName) / "content";
    const auto MountGameContent = [this, &GameRel, &Ec](const std::filesystem::path& Base, i32 Priority) {
        if (!GameRel.empty() && std::filesystem::is_directory(Base / GameRel, Ec)) {
            Impl->MountUnlocked("game", PathToUtf8(Base / GameRel), Priority, true);
        }
    };

    // 1. Staged runtime directories adjacent to executable binary.
    MountEngineContent(Impl->ExecutableDir / "content", 50);
    MountGameContent(Impl->ExecutableDir, 50);
    Impl->MountUnlocked("cooked", PathToUtf8(Impl->ExecutableDir / "content" / "cooked"), 50, true);
    Impl->MountUnlocked("shaders", PathToUtf8(Impl->ExecutableDir / "shaders"), 50, false);

    // 2. Repository source directories take precedence over configure-time build copies during dev.
    std::filesystem::path Probe = Impl->ExecutableDir;
    std::filesystem::path SourceRepoRoot;
    for (int Depth = 0; Depth < 4 && !Probe.empty(); ++Depth) {
        const bool IsSourceRepoRoot = std::filesystem::exists(Probe / "CMakeLists.txt", Ec);
        if (IsSourceRepoRoot && SourceRepoRoot.empty() && std::filesystem::exists(Probe / "content", Ec)) {
            SourceRepoRoot = Probe;
        }
        const i32 DevPriority = IsSourceRepoRoot ? 60 : 20;
        if (std::filesystem::exists(Probe / "content", Ec)) {
            MountEngineContent(Probe / "content", DevPriority);
            MountGameContent(Probe, DevPriority);
            Impl->MountUnlocked("cooked", PathToUtf8(Probe / "content" / "cooked"), DevPriority, true);
        }
        if (std::filesystem::exists(Probe / "engine" / "render" / "shaders", Ec)) {
            Impl->MountUnlocked("shaders", PathToUtf8(Probe / "engine" / "render" / "shaders"), DevPriority, false);
        }
        const std::filesystem::path Parent = Probe.parent_path();
        if (Parent == Probe) {
            break;
        }
        Probe = Parent;
    }

    // 3. Explicit custom content root takes highest priority when injected via RuntimeConfig.
    if (!Config.CustomContentRoot.empty()) {
        MountEngineContent(Utf8ToPath(Config.CustomContentRoot), 100);
        const std::filesystem::path CustomCooked = Utf8ToPath(Config.CustomContentRoot) / "cooked";
        Impl->MountUnlocked("cooked", PathToUtf8(CustomCooked), 100, true);
    }
    if (!Config.GameContentRoot.empty()) {
        Impl->MountUnlocked("game", Config.GameContentRoot, 100, true);
    }

    // 4. Writable screenshot output, kept out of 'content' so captures never land next to source data.
    std::filesystem::path CaptureRoot = Utf8ToPath(Config.CaptureDir);
    if (CaptureRoot.empty()) {
        CaptureRoot = SourceRepoRoot.empty() ? Impl->ExecutableDir / "captures" : SourceRepoRoot / "build" / "captures";
    }
    Impl->MountUnlocked("captures", PathToUtf8(CaptureRoot), 100, true);
    // Read-only golden references so agents can verify captures with logical 'golden/<name>.png' paths.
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
    std::string_view PhysicalDir,
    i32 Priority,
    bool Writable
) {
    std::unique_lock Lock(Impl->MountMutex);
    return Impl->MountUnlocked(Alias, PhysicalDir, Priority, Writable);
}

std::string VirtualFileSystem::ResolveReadPath(std::string_view LogicalOrPhysicalPath) const {
    return ResolveReadPathImpl(LogicalOrPhysicalPath, Impl->Config.AllowPhysicalPathFallback);
}

std::string VirtualFileSystem::ResolveMountedReadPath(std::string_view LogicalPath) const {
    return ResolveReadPathImpl(LogicalPath, false);
}

std::string VirtualFileSystem::ResolveReadPathImpl(std::string_view LogicalOrPhysicalPath, bool AllowPhysical) const {
    if (LogicalOrPhysicalPath.empty()) {
        return {};
    }

    std::shared_lock Lock(Impl->MountMutex);
    std::error_code Ec;
    const std::string Clean = NormalizeSlashes(LogicalOrPhysicalPath);

    // 1. Explicit logical scheme ('alias://subpath') never falls back to physical paths.
    std::string Alias;
    std::string Subpath;
    if (TrySplitExplicitScheme(Clean, Alias, Subpath)) {
        if (Alias.empty() || IsUnsafeMountSubpath(Subpath)) {
            return {};
        }
        const std::filesystem::path RelSubpath = Utf8ToPath(Subpath);
        for (const MountEntry& Entry : Impl->Mounts) {
            if (Entry.Alias == Alias) {
                const std::filesystem::path Candidate = Entry.PhysicalRoot / RelSubpath;
                if (std::filesystem::exists(Candidate, Ec) && !std::filesystem::is_directory(Candidate, Ec)) {
                    return PathToUtf8(Candidate);
                }
            }
        }
        return {};
    }

    // 2. Leading '/alias/subpath' is treated as a mount ONLY when 'alias' is actually mounted
    //    (preserving POSIX '/tmp/...' and UNC '//server/share/...' physical paths).
    if (Clean.size() >= 2 && Clean[0] == '/' && Clean[1] != '/') {
        const std::string_view Trimmed(Clean.data() + 1, Clean.size() - 1);
        const usize SlashPos = Trimmed.find('/');
        if (SlashPos != std::string_view::npos) {
            const std::string_view Leading = Trimmed.substr(0, SlashPos);
            const std::string_view Remainder = Trimmed.substr(SlashPos + 1);
            if (Impl->HasMountAliasUnlocked(Leading)) {
                if (IsContentRootAlias(Leading) || IsUnsafeMountSubpath(Remainder)) {
                    return {};
                }
                const std::filesystem::path RelRemainder = Utf8ToPath(Remainder);
                for (const MountEntry& Entry : Impl->Mounts) {
                    if (Entry.Alias == Leading) {
                        const std::filesystem::path Candidate = Entry.PhysicalRoot / RelRemainder;
                        if (std::filesystem::exists(Candidate, Ec) && !std::filesystem::is_directory(Candidate, Ec)) {
                            return PathToUtf8(Candidate);
                        }
                    }
                }
                return {};
            }
        }
    }

    // 3. Explicit physical absolute / drive / UNC path.
    const std::filesystem::path Direct = Utf8ToPath(LogicalOrPhysicalPath);
    if (Direct.is_absolute() || Direct.has_root_name() || Direct.has_root_directory()) {
        if (AllowPhysical && std::filesystem::exists(Direct, Ec) && !std::filesystem::is_directory(Direct, Ec)) {
            return PathToUtf8(Direct);
        }
        return {};
    }

    // 4. Relative 'alias/sub' path into a non-content mount ('cooked/x', 'shaders/x').
    if (!IsUnsafeMountSubpath(Clean)) {
        const usize FirstSlash = Clean.find('/');
        if (FirstSlash != std::string::npos) {
            const std::string_view Leading(Clean.data(), FirstSlash);
            const std::string_view Remainder(Clean.data() + FirstSlash + 1, Clean.size() - FirstSlash - 1);
            if (!IsContentRootAlias(Leading) && !IsUnsafeMountSubpath(Remainder)) {
                const std::filesystem::path RelRemainder = Utf8ToPath(Remainder);
                for (const MountEntry& Entry : Impl->Mounts) {
                    if (Entry.Alias == Leading) {
                        const std::filesystem::path Candidate = Entry.PhysicalRoot / RelRemainder;
                        if (std::filesystem::exists(Candidate, Ec) && !std::filesystem::is_directory(Candidate, Ec)) {
                            return PathToUtf8(Candidate);
                        }
                    }
                }
                if (Impl->HasMountAliasUnlocked(Leading)) {
                    return {};
                }
            }
        }
    }

    // 5. Optional physical CWD fallback for relative paths. A relative path never falls back into a content
    //    root: content files need 'engine://' or 'game://'.
    if (AllowPhysical && std::filesystem::exists(Direct, Ec) && !std::filesystem::is_directory(Direct, Ec)) {
        return PathToUtf8(Direct);
    }

    return {};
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

    // 1. Explicit logical scheme ('alias://subpath').
    std::string Alias;
    std::string Subpath;
    if (TrySplitExplicitScheme(Clean, Alias, Subpath)) {
        if (Alias.empty() || IsUnsafeMountSubpath(Subpath)) {
            return {};
        }
        const std::filesystem::path RelSubpath = Utf8ToPath(Subpath);
        for (const MountEntry& Entry : Impl->Mounts) {
            if (Entry.Alias == Alias && Entry.Writable) {
                return PathToUtf8(Entry.PhysicalRoot / RelSubpath);
            }
        }
        return {};
    }

    // 2. Leading '/alias/subpath' when 'alias' is a mounted alias.
    if (Clean.size() >= 2 && Clean[0] == '/' && Clean[1] != '/') {
        const std::string_view Trimmed(Clean.data() + 1, Clean.size() - 1);
        const usize SlashPos = Trimmed.find('/');
        if (SlashPos != std::string_view::npos) {
            const std::string_view Leading = Trimmed.substr(0, SlashPos);
            const std::string_view Remainder = Trimmed.substr(SlashPos + 1);
            if (Impl->HasMountAliasUnlocked(Leading)) {
                if (IsContentRootAlias(Leading) || IsUnsafeMountSubpath(Remainder)) {
                    return {};
                }
                const std::filesystem::path RelRemainder = Utf8ToPath(Remainder);
                for (const MountEntry& Entry : Impl->Mounts) {
                    if (Entry.Alias == Leading && Entry.Writable) {
                        return PathToUtf8(Entry.PhysicalRoot / RelRemainder);
                    }
                }
                return {};
            }
        }
    }

    // 3. Explicit physical absolute / drive / UNC path.
    const std::filesystem::path RawPath = Utf8ToPath(LogicalOrPhysicalPath);
    if (RawPath.is_absolute() || RawPath.has_root_name() || RawPath.has_root_directory()) {
        if (AllowPhysical) {
            return PathToUtf8(RawPath);
        }
        return {};
    }

    // 4. Relative 'alias/sub' path into a writable non-content mount ('cooked/x', 'captures/x'), matching
    // ResolveReadPath so mounts are never bypassed by CWD folders.
    if (!IsUnsafeMountSubpath(Clean)) {
        const usize FirstSlash = Clean.find('/');
        if (FirstSlash != std::string::npos) {
            const std::string_view Leading(Clean.data(), FirstSlash);
            const std::string_view Remainder(Clean.data() + FirstSlash + 1, Clean.size() - FirstSlash - 1);
            if (!IsContentRootAlias(Leading) && !IsUnsafeMountSubpath(Remainder)) {
                const std::filesystem::path RelRemainder = Utf8ToPath(Remainder);
                for (const MountEntry& Entry : Impl->Mounts) {
                    if (Entry.Alias == Leading && Entry.Writable) {
                        return PathToUtf8(Entry.PhysicalRoot / RelRemainder);
                    }
                }
                if (Impl->HasMountAliasUnlocked(Leading)) {
                    return {};
                }
            }
        }
    }

    // 5. Optional physical CWD fallback when no writable mount matched (never into a content root).
    if (AllowPhysical) {
        return PathToUtf8(RawPath);
    }
    return {};
}

bool VirtualFileSystem::Exists(std::string_view LogicalOrPhysicalPath) const {
    return !ResolveReadPath(LogicalOrPhysicalPath).empty();
}

bool VirtualFileSystem::GetFileSize(std::string_view LogicalOrPhysicalPath, u64& OutSizeBytes) const {
    OutSizeBytes = 0;
    const std::string Physical = ResolveReadPath(LogicalOrPhysicalPath);
    if (Physical.empty()) {
        return false;
    }

    std::error_code Ec;
    const std::uintmax_t RawSize = std::filesystem::file_size(Utf8ToPath(Physical), Ec);
    if (Ec) {
        return false;
    }
    OutSizeBytes = static_cast<u64>(RawSize);
    return true;
}

std::vector<std::string> VirtualFileSystem::ListFiles(
    std::string_view LogicalDir,
    std::string_view SuffixFilter,
    bool Recursive
) const {
    std::vector<std::string> Results;
    if (LogicalDir.empty()) {
        return Results;
    }

    // Only an explicit 'alias://dir' query lists files; results keep that form ('alias://dir/x') so callers can
    // pass them straight back to the VFS.
    const std::string Clean = NormalizeSlashes(LogicalDir);
    std::string Alias;
    std::string SubDir;
    if (!TrySplitExplicitScheme(Clean, Alias, SubDir) || Alias.empty()) {
        PLANA_LOG_ERROR("VFS", "ListFiles('{}') needs an 'alias://' prefix such as 'engine://' or 'game://'", Clean);
        return Results;
    }
    const std::string ResultPrefix = Alias + "://";

    std::shared_lock Lock(Impl->MountMutex);
    while (!SubDir.empty() && SubDir.back() == '/') {
        SubDir.pop_back();
    }
    if (!SubDir.empty() && IsUnsafeMountSubpath(SubDir)) {
        return Results;
    }

    std::unordered_set<std::string> Seen;
    std::error_code Ec;
    const std::filesystem::path RelSubDir = SubDir.empty() ? std::filesystem::path{} : Utf8ToPath(SubDir);
    for (const MountEntry& Entry : Impl->Mounts) {
        if (Entry.Alias != Alias) {
            continue;
        }
        const std::filesystem::path DirPath = SubDir.empty() ? Entry.PhysicalRoot : (Entry.PhysicalRoot / RelSubDir);
        if (!std::filesystem::exists(DirPath, Ec) || !std::filesystem::is_directory(DirPath, Ec)) {
            continue;
        }
        const auto AddEntry = [&](const std::filesystem::directory_entry& DirEntry) {
            if (!DirEntry.is_regular_file(Ec)) {
                return;
            }
            const std::string FileName = PathToUtf8(DirEntry.path().filename());
            if (!SuffixFilter.empty() && !FileName.ends_with(SuffixFilter)) {
                return;
            }
            const std::string RelPath = PathToUtf8(DirEntry.path().lexically_relative(DirPath));
            std::string LogicalPath = ResultPrefix;
            if (SubDir.empty()) {
                LogicalPath.append(RelPath);
            } else {
                LogicalPath.reserve(ResultPrefix.size() + SubDir.size() + 1u + RelPath.size());
                LogicalPath.append(SubDir);
                LogicalPath.push_back('/');
                LogicalPath.append(RelPath);
            }
            if (Seen.insert(LogicalPath).second) {
                Results.push_back(std::move(LogicalPath));
            }
        };
        if (Recursive) {
            for (const auto& DirEntry : std::filesystem::recursive_directory_iterator(
                     DirPath,
                     std::filesystem::directory_options::skip_permission_denied,
                     Ec
                 )) {
                if (Ec) {
                    break;
                }
                AddEntry(DirEntry);
            }
        } else {
            for (const auto& DirEntry : std::filesystem::directory_iterator(DirPath, Ec)) {
                if (Ec) {
                    break;
                }
                AddEntry(DirEntry);
            }
        }
    }

    std::ranges::sort(Results);
    return Results;
}

bool VirtualFileSystem::ReadText(std::string_view LogicalOrPhysicalPath, std::string& OutText) const {
    OutText.clear();
    const std::string Physical = ResolveReadPath(LogicalOrPhysicalPath);
    if (Physical.empty()) {
        Impl->WarnIfBarePath(LogicalOrPhysicalPath, false);
        return false;
    }

    std::ifstream Stream(Utf8ToPath(Physical), std::ios::binary | std::ios::ate);
    if (!Stream.is_open()) {
        return false;
    }
    const std::streamsize Size = Stream.tellg();
    if (Size < 0) {
        return false;
    }
    OutText.resize(static_cast<usize>(Size));
    Stream.seekg(0, std::ios::beg);
    if (Size > 0 && !Stream.read(OutText.data(), Size)) {
        OutText.clear();
        return false;
    }

    Impl->ReadCount.fetch_add(1, std::memory_order_relaxed);
    return true;
}

bool VirtualFileSystem::ReadBytes(std::string_view LogicalOrPhysicalPath, std::vector<u8>& OutBytes) const {
    OutBytes.clear();
    const std::string Physical = ResolveReadPath(LogicalOrPhysicalPath);
    if (Physical.empty()) {
        Impl->WarnIfBarePath(LogicalOrPhysicalPath, false);
        return false;
    }

    std::ifstream Stream(Utf8ToPath(Physical), std::ios::binary | std::ios::ate);
    if (!Stream.is_open()) {
        return false;
    }
    const std::streamsize Size = Stream.tellg();
    if (Size < 0) {
        return false;
    }
    OutBytes.resize(static_cast<usize>(Size));
    Stream.seekg(0, std::ios::beg);
    if (Size > 0 && !Stream.read(reinterpret_cast<char*>(OutBytes.data()), Size)) {
        OutBytes.clear();
        return false;
    }

    Impl->ReadCount.fetch_add(1, std::memory_order_relaxed);
    return true;
}

bool VirtualFileSystem::ReadRange(
    std::string_view LogicalOrPhysicalPath,
    u64 OffsetBytes,
    usize SizeBytes,
    std::span<u8> OutBuffer,
    usize& OutBytesRead
) const {
    OutBytesRead = 0;
    if (OutBuffer.size() < SizeBytes) {
        return false;
    }
    if (OffsetBytes > static_cast<u64>(std::numeric_limits<std::streamoff>::max())) {
        return false;
    }

    const std::string Physical = ResolveReadPath(LogicalOrPhysicalPath);
    if (Physical.empty()) {
        Impl->WarnIfBarePath(LogicalOrPhysicalPath, false);
        return false;
    }

    std::ifstream Stream(Utf8ToPath(Physical), std::ios::binary | std::ios::ate);
    if (!Stream.is_open()) {
        return false;
    }

    const std::streamoff TotalSize = Stream.tellg();
    if (TotalSize < 0) {
        return false;
    }
    const auto FileBytes = static_cast<u64>(TotalSize);
    if (OffsetBytes > FileBytes) {
        return false;
    }

    if (SizeBytes == 0 || OffsetBytes == FileBytes) {
        Impl->RangeReadCount.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    const u64 Available = FileBytes - OffsetBytes;
    const usize ToRead = static_cast<usize>(std::min<u64>(Available, static_cast<u64>(SizeBytes)));

    Stream.seekg(static_cast<std::streamoff>(OffsetBytes), std::ios::beg);
    if (!Stream.good()) {
        return false;
    }

    if (!Stream.read(reinterpret_cast<char*>(OutBuffer.data()), static_cast<std::streamsize>(ToRead))) {
        return false;
    }

    OutBytesRead = ToRead;
    Impl->RangeReadCount.fetch_add(1, std::memory_order_relaxed);
    Impl->RangeBytesRead.fetch_add(static_cast<u64>(ToRead), std::memory_order_relaxed);
    return true;
}

bool VirtualFileSystem::WriteTextAtomic(std::string_view LogicalOrPhysicalPath, std::string_view Text) {
    const std::span<const u8> RawSpan(reinterpret_cast<const u8*>(Text.data()), Text.size());
    return WriteBytesAtomic(LogicalOrPhysicalPath, RawSpan);
}

bool VirtualFileSystem::WriteBytesAtomic(std::string_view LogicalOrPhysicalPath, std::span<const u8> Bytes) {
    const std::string Physical = ResolveWritePath(LogicalOrPhysicalPath);
    Impl->WarnIfBarePath(LogicalOrPhysicalPath, !Physical.empty());
    if (!WriteBufferAtomicToPath(Physical, Bytes)) {
        return false;
    }
    Impl->WriteCount.fetch_add(1, std::memory_order_relaxed);
    return true;
}

nlohmann::json VirtualFileSystem::Inspect() const {
    std::shared_lock Lock(Impl->MountMutex);
    nlohmann::json MountsJson = nlohmann::json::array();
    for (const MountEntry& Entry : Impl->Mounts) {
        MountsJson.push_back({
            {"alias", Entry.Alias},
            {"physical_root", PathToUtf8(Entry.PhysicalRoot)},
            {"priority", Entry.Priority},
            {"writable", Entry.Writable},
        });
    }

    return nlohmann::json{
        {"subsystem", "plana::platform::VirtualFileSystem"},
        {"initialized", Impl->Initialized},
        {"executable_dir", PathToUtf8(Impl->ExecutableDir)},
        {"read_count", Impl->ReadCount.load(std::memory_order_relaxed)},
        {"range_read_count", Impl->RangeReadCount.load(std::memory_order_relaxed)},
        {"range_bytes_read", Impl->RangeBytesRead.load(std::memory_order_relaxed)},
        {"write_count", Impl->WriteCount.load(std::memory_order_relaxed)},
        {"mounts", std::move(MountsJson)},
    };
}

}  // namespace plana::platform

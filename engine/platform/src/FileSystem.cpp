#include "plana/platform/FileSystem.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>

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

std::string NormalizeSlashes(std::string_view Raw) {
    std::string Out(Raw);
    std::ranges::replace(Out, '\\', '/');
    while (Out.size() > 1 && Out.front() == '/' && Out[1] == '/') {
        Out.erase(Out.begin());
    }
    return Out;
}

void SplitAliasAndSubpath(std::string_view Input, std::string& OutAlias, std::string& OutSubpath) {
    std::string Clean = NormalizeSlashes(Input);

    if (const usize SchemePos = Clean.find("://"); SchemePos != std::string::npos) {
        OutAlias = Clean.substr(0, SchemePos);
        OutSubpath = Clean.substr(SchemePos + 3);
        while (!OutSubpath.empty() && OutSubpath.front() == '/') {
            OutSubpath.erase(OutSubpath.begin());
        }
        return;
    }

    if (!Clean.empty() && Clean.front() == '/') {
        const std::string Trimmed = Clean.substr(1);
        const usize SlashPos = Trimmed.find('/');
        if (SlashPos != std::string::npos) {
            OutAlias = Trimmed.substr(0, SlashPos);
            OutSubpath = Trimmed.substr(SlashPos + 1);
            return;
        }
    }

    OutAlias.clear();
    OutSubpath = std::move(Clean);
}

bool ContainsParentTraversal(std::string_view PathText) {
    std::filesystem::path Candidate(PathText);
    for (const auto& Part : Candidate) {
        if (Part == "..") {
            return true;
        }
    }
    return false;
}

std::atomic<u64> TempFileCounter{1};

}  // namespace

struct VirtualFileSystem::ImplState {
    VfsConfig Config{};
    std::filesystem::path ExecutableDir;
    std::vector<MountEntry> Mounts;
    mutable u64 ReadCount = 0;
    u64 WriteCount = 0;
    bool Initialized = false;

    void SortMounts() {
        std::ranges::stable_sort(Mounts, [](const MountEntry& Lhs, const MountEntry& Rhs) {
            return Lhs.Priority > Rhs.Priority;
        });
    }
};

VirtualFileSystem::VirtualFileSystem() : Impl(std::make_unique<ImplState>()) {}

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
        return ExePath.parent_path().generic_string();
    }
#elif defined(__linux__)
    std::string Buffer(2048, '\0');
    const ssize_t Len = readlink("/proc/self/exe", Buffer.data(), Buffer.size() - 1);
    if (Len > 0) {
        Buffer.resize(static_cast<usize>(Len));
        const std::filesystem::path ExePath(Buffer);
        return ExePath.parent_path().generic_string();
    }
#endif
    return std::filesystem::current_path(Ec).generic_string();
}

bool VirtualFileSystem::Initialize(const VfsConfig& Config) {
    Impl->Mounts.clear();
    Impl->Config = Config;
    Impl->ReadCount = 0;
    Impl->WriteCount = 0;

    std::error_code Ec;
    Impl->ExecutableDir = std::filesystem::path(GetExecutableDirectory());
    if (Impl->ExecutableDir.empty()) {
        Impl->ExecutableDir = std::filesystem::current_path(Ec);
    }

    // 1. Staged runtime directories adjacent to executable binary.
    MountDirectory("content", (Impl->ExecutableDir / "content").generic_string(), 50, true);
    MountDirectory("shaders", (Impl->ExecutableDir / "shaders").generic_string(), 50, false);

    // 2. Repository source directories take precedence over configure-time build copies during dev.
    std::filesystem::path Probe = Impl->ExecutableDir;
    for (int Depth = 0; Depth < 4 && !Probe.empty(); ++Depth) {
        const bool IsSourceRepoRoot = std::filesystem::exists(Probe / "CMakeLists.txt", Ec);
        const i32 DevPriority = IsSourceRepoRoot ? 60 : 20;
        if (std::filesystem::exists(Probe / "content", Ec)) {
            MountDirectory("content", (Probe / "content").generic_string(), DevPriority, true);
        }
        if (std::filesystem::exists(Probe / "engine" / "render" / "shaders", Ec)) {
            MountDirectory("shaders", (Probe / "engine" / "render" / "shaders").generic_string(),
                           DevPriority, false);
        }
        const std::filesystem::path Parent = Probe.parent_path();
        if (Parent == Probe) {
            break;
        }
        Probe = Parent;
    }

    // 3. Explicit custom content root takes highest priority when injected via RuntimeConfig.
    if (!Config.CustomContentRoot.empty()) {
        MountDirectory("content", Config.CustomContentRoot, 100, true);
    }

    Impl->Initialized = true;
    return true;
}

void VirtualFileSystem::Shutdown() {
    if (!Impl) {
        return;
    }
    Impl->Mounts.clear();
    Impl->Initialized = false;
}

bool VirtualFileSystem::IsInitialized() const noexcept {
    return Impl && Impl->Initialized;
}

bool VirtualFileSystem::MountDirectory(std::string_view Alias, std::string_view PhysicalDir,
                                       i32 Priority, bool Writable) {
    if (Alias.empty() || PhysicalDir.empty()) {
        return false;
    }

    std::error_code Ec;
    std::filesystem::path NormRoot = std::filesystem::weakly_canonical(PhysicalDir, Ec);
    if (Ec || NormRoot.empty()) {
        NormRoot = std::filesystem::path(PhysicalDir).lexically_normal();
    }

    for (MountEntry& Existing : Impl->Mounts) {
        if (Existing.Alias == Alias && Existing.PhysicalRoot == NormRoot) {
            Existing.Priority = std::max(Existing.Priority, Priority);
            Existing.Writable = Existing.Writable || Writable;
            Impl->SortMounts();
            return true;
        }
    }

    Impl->Mounts.push_back(MountEntry{
        .Alias = std::string(Alias),
        .PhysicalRoot = std::move(NormRoot),
        .Priority = Priority,
        .Writable = Writable,
    });
    Impl->SortMounts();
    return true;
}

std::string VirtualFileSystem::ResolveReadPath(std::string_view LogicalOrPhysicalPath) const {
    if (LogicalOrPhysicalPath.empty()) {
        return {};
    }

    std::error_code Ec;
    std::string Alias;
    std::string Subpath;
    SplitAliasAndSubpath(LogicalOrPhysicalPath, Alias, Subpath);

    if (!Alias.empty()) {
        if (ContainsParentTraversal(Subpath)) {
            return {};
        }
        for (const MountEntry& Entry : Impl->Mounts) {
            if (Entry.Alias == Alias) {
                const std::filesystem::path Candidate = Entry.PhysicalRoot / Subpath;
                if (std::filesystem::exists(Candidate, Ec) &&
                    !std::filesystem::is_directory(Candidate, Ec)) {
                    return Candidate.generic_string();
                }
            }
        }
        return {};
    }

    // Implicit logical lookup under "content" or matching leading directory alias (e.g.
    // "shaders/Common.slang" or "scenes/default.scene.json").
    if (!ContainsParentTraversal(Subpath)) {
        const usize FirstSlash = Subpath.find('/');
        if (FirstSlash != std::string::npos) {
            const std::string Leading = Subpath.substr(0, FirstSlash);
            const std::string Remainder = Subpath.substr(FirstSlash + 1);
            for (const MountEntry& Entry : Impl->Mounts) {
                if (Entry.Alias == Leading) {
                    const std::filesystem::path Candidate = Entry.PhysicalRoot / Remainder;
                    if (std::filesystem::exists(Candidate, Ec) &&
                        !std::filesystem::is_directory(Candidate, Ec)) {
                        return Candidate.generic_string();
                    }
                }
            }
        }

        for (const MountEntry& Entry : Impl->Mounts) {
            if (Entry.Alias == "content") {
                const std::filesystem::path Candidate = Entry.PhysicalRoot / Subpath;
                if (std::filesystem::exists(Candidate, Ec) &&
                    !std::filesystem::is_directory(Candidate, Ec)) {
                    return Candidate.generic_string();
                }
            }
        }
    }

    if (Impl->Config.AllowPhysicalPathFallback) {
        const std::filesystem::path Direct(LogicalOrPhysicalPath);
        if (std::filesystem::exists(Direct, Ec) && !std::filesystem::is_directory(Direct, Ec)) {
            return Direct.generic_string();
        }
    }

    return {};
}

std::string VirtualFileSystem::ResolveWritePath(std::string_view LogicalOrPhysicalPath) const {
    if (LogicalOrPhysicalPath.empty()) {
        return {};
    }

    std::string Alias;
    std::string Subpath;
    SplitAliasAndSubpath(LogicalOrPhysicalPath, Alias, Subpath);

    if (!Alias.empty()) {
        if (ContainsParentTraversal(Subpath)) {
            return {};
        }
        for (const MountEntry& Entry : Impl->Mounts) {
            if (Entry.Alias == Alias && Entry.Writable) {
                return (Entry.PhysicalRoot / Subpath).generic_string();
            }
        }
        return {};
    }

    const std::filesystem::path RawPath(LogicalOrPhysicalPath);
    if (RawPath.is_absolute() && Impl->Config.AllowPhysicalPathFallback) {
        return RawPath.generic_string();
    }

    if (Impl->Config.AllowPhysicalPathFallback) {
        std::error_code Ec;
        // If parent directory exists relative to CWD (e.g. CLI --capture build/out.png), honor it.
        const std::filesystem::path Parent = RawPath.parent_path();
        if (Parent.empty() || std::filesystem::exists(Parent, Ec)) {
            return RawPath.generic_string();
        }
    }

    if (!ContainsParentTraversal(Subpath)) {
        for (const MountEntry& Entry : Impl->Mounts) {
            if (Entry.Alias == "content" && Entry.Writable) {
                return (Entry.PhysicalRoot / Subpath).generic_string();
            }
        }
    }

    if (Impl->Config.AllowPhysicalPathFallback) {
        return RawPath.generic_string();
    }
    return {};
}

bool VirtualFileSystem::Exists(std::string_view LogicalOrPhysicalPath) const {
    return !ResolveReadPath(LogicalOrPhysicalPath).empty();
}

bool VirtualFileSystem::ReadText(std::string_view LogicalOrPhysicalPath,
                                 std::string& OutText) const {
    OutText.clear();
    const std::string Physical = ResolveReadPath(LogicalOrPhysicalPath);
    if (Physical.empty()) {
        return false;
    }

    std::ifstream Stream(Physical, std::ios::binary | std::ios::ate);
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

    ++Impl->ReadCount;
    return true;
}

bool VirtualFileSystem::ReadBytes(std::string_view LogicalOrPhysicalPath,
                                  std::vector<u8>& OutBytes) const {
    OutBytes.clear();
    const std::string Physical = ResolveReadPath(LogicalOrPhysicalPath);
    if (Physical.empty()) {
        return false;
    }

    std::ifstream Stream(Physical, std::ios::binary | std::ios::ate);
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

    ++Impl->ReadCount;
    return true;
}

bool VirtualFileSystem::WriteTextAtomic(std::string_view LogicalOrPhysicalPath,
                                        std::string_view Text) {
    const std::string Physical = ResolveWritePath(LogicalOrPhysicalPath);
    if (Physical.empty()) {
        return false;
    }

    std::error_code Ec;
    const std::filesystem::path TargetPath(Physical);
    if (TargetPath.has_parent_path()) {
        std::filesystem::create_directories(TargetPath.parent_path(), Ec);
    }

    const u64 Seq = TempFileCounter.fetch_add(1, std::memory_order_relaxed);
    std::filesystem::path TempPath = TargetPath;
    TempPath += ".tmp." + std::to_string(Seq);

    {
        std::ofstream Out(TempPath, std::ios::binary | std::ios::trunc);
        if (!Out.is_open()) {
            PLANA_LOG_ERROR("VFS", "Failed to open temp file for atomic write: {}",
                            TempPath.generic_string());
            return false;
        }
        if (!Text.empty()) {
            Out.write(Text.data(), static_cast<std::streamsize>(Text.size()));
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
            PLANA_LOG_ERROR("VFS", "Atomic rename failed for '{}'", TargetPath.generic_string());
            return false;
        }
    }

    ++Impl->WriteCount;
    return true;
}

nlohmann::json VirtualFileSystem::Inspect() const {
    nlohmann::json MountsJson = nlohmann::json::array();
    for (const MountEntry& Entry : Impl->Mounts) {
        MountsJson.push_back({
            {"alias", Entry.Alias},
            {"physical_root", Entry.PhysicalRoot.generic_string()},
            {"priority", Entry.Priority},
            {"writable", Entry.Writable},
        });
    }

    return nlohmann::json{
        {"subsystem", "plana::platform::VirtualFileSystem"},
        {"initialized", Impl->Initialized},
        {"executable_dir", Impl->ExecutableDir.generic_string()},
        {"read_count", Impl->ReadCount},
        {"write_count", Impl->WriteCount},
        {"mounts", std::move(MountsJson)},
    };
}

}  // namespace plana::platform

#include "plana/agent/AiAgentInstaller.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <format>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

#include "plana/core/AsciiText.h"
#include "plana/core/ByteIo.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Thread.h"
#include "plana/platform/Archive.h"
#include "plana/platform/ChildProcess.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/HttpDownload.h"
#include "plana/platform/Sha256.h"

namespace plana::agent {

namespace {

namespace fs = std::filesystem;

constexpr std::string_view RegistryUrl = "https://cdn.agentclientprotocol.com/registry/v1/latest/registry.json";
// The long-term support line; the folder always holds its newest release.
constexpr std::string_view NodeFolderUrl = "https://nodejs.org/dist/latest-v24.x";
constexpr std::string_view NodeId = "node";
constexpr std::chrono::milliseconds ProgressInterval{250};

#if defined(_M_ARM64) || defined(__aarch64__)
constexpr std::string_view RegistryCpu = "aarch64";
constexpr std::string_view NodeCpu = "arm64";
#else
constexpr std::string_view RegistryCpu = "x86_64";
constexpr std::string_view NodeCpu = "x64";
#endif

#if defined(_WIN32)
constexpr std::string_view RegistryOs = "windows";
constexpr std::string_view NpmOs = "win32";
constexpr std::string_view NodeArchiveOs = "win";
constexpr std::string_view NodeArchiveExtension = ".zip";
constexpr std::string_view NodeProgram = "node.exe";
constexpr std::string_view NpmScript = "node_modules/npm/bin/npm-cli.js";
#else
constexpr std::string_view RegistryOs = "linux";
constexpr std::string_view NpmOs = "linux";
constexpr std::string_view NodeArchiveOs = "linux";
constexpr std::string_view NodeArchiveExtension = ".tar.gz";
constexpr std::string_view NodeProgram = "bin/node";
constexpr std::string_view NpmScript = "lib/node_modules/npm/bin/npm-cli.js";
#endif

class InternetAiAgentSource final : public IAiAgentSource {
public:
    core::Result<std::string> FetchText(std::string_view Url, const std::stop_token& Stop) override {
        return platform::FetchUrlText(Url, Stop);
    }
    core::Result<u64> FetchSize(std::string_view Url) override {
        return platform::FetchUrlSize(Url);
    }
    core::Result<void> Download(
        std::string_view Url,
        const fs::path& Destination,
        const std::function<void(u64)>& OnBytes,
        const std::stop_token& Stop
    ) override {
        return platform::DownloadUrl(Url, Destination, OnBytes, Stop);
    }
    core::Result<void> Run(
        const platform::ProcessLaunchOptions& Options,
        const fs::path& WorkingDirectory,
        const std::function<void()>& WhileRunning,
        const std::stop_token& Stop
    ) override {
        return platform::RunToEnd(Options, platform::PathToUtf8(WorkingDirectory), Stop, WhileRunning);
    }
};

[[nodiscard]] std::vector<std::string> ReadStrings(const core::Json& List) {
    std::vector<std::string> Out;
    if (List.IsArray()) {
        for (const core::Json& Item : List.Elements()) {
            if (Item.IsString()) {
                Out.push_back(*Item.AsString());
            }
        }
    }
    return Out;
}

// A path of the registry or a package, which must stay inside the folder it was unpacked to.
[[nodiscard]] core::Result<fs::path> ResolveInside(const fs::path& Folder, std::string_view Relative) {
    const fs::path Path = platform::Utf8ToPath(Relative).lexically_normal();
    if (Path.empty() || Path.is_absolute() || Path.has_root_name() || *Path.begin() == "..") {
        return core::Fail(core::ErrorCode::InvalidData, std::format("'{}' leaves its folder", Relative));
    }
    return Folder / Path;
}

[[nodiscard]] core::Result<core::Json> ReadJsonFile(const fs::path& Path) {
    const core::Result<std::vector<u8>> Bytes = platform::ReadFileBytes(Path);
    if (!Bytes) {
        return core::Fail(Bytes.error());
    }
    core::Result<core::Json> Parsed =
        core::Json::Parse(std::string_view(reinterpret_cast<const char*>(Bytes->data()), Bytes->size()));
    if (!Parsed) {
        return core::Fail(std::move(Parsed).error().WithContext(platform::PathToUtf8(Path)));
    }
    return Parsed;
}

[[nodiscard]] u64 GetFolderSize(const fs::path& Folder) {
    u64 Size = 0;
    std::error_code Error;
    for (fs::recursive_directory_iterator Entries(Folder, Error);
         !Error && Entries != fs::recursive_directory_iterator{};
         Entries.increment(Error)) {
        // npm moves files while this looks.
        std::error_code FileError;
        const u64 FileSize = fs::file_size(Entries->path(), FileError);
        Size += FileError ? 0U : FileSize;
    }
    return Size;
}

// "@scope/name@1.2.3" -> "@scope/name"
[[nodiscard]] std::string_view GetPackageName(std::string_view Package) {
    const usize Version = Package.rfind('@');
    return Version == 0 || Version == std::string_view::npos ? Package : Package.substr(0, Version);
}

[[nodiscard]] bool IsArchive(std::string_view FileName) {
    constexpr std::array<std::string_view, 5> Extensions{".zip", ".tar.gz", ".tgz", ".tar.bz2", ".tbz2"};
    return std::ranges::any_of(Extensions, [&](std::string_view Extension) {
        return FileName.ends_with(Extension);
    });
}

// What installed.json keeps; paths are relative to the installer's folder, so the engine can be moved.
struct InstalledProgram {
    std::string Version;
    std::string Program;
    // Run by Program when it is Node.js.
    std::string Script;
    std::vector<std::string> Arguments;
};

struct NodeRelease {
    std::string FolderName;
    std::string FileName;
    std::string Sha256;
};

// Text: SHASUMS256.txt, lines of "<sha256>  <file name>".
[[nodiscard]] core::Result<NodeRelease> FindNodeRelease(std::string_view Text) {
    const std::string Ending = std::format("-{}-{}{}", NodeArchiveOs, NodeCpu, NodeArchiveExtension);
    constexpr usize HashLength = 64;
    while (!Text.empty()) {
        const usize LineEnd = std::min(Text.find('\n'), Text.size());
        const std::string_view Line = Text.substr(0, LineEnd);
        Text.remove_prefix(std::min(LineEnd + 1, Text.size()));
        const usize Name = Line.rfind(' ') + 1;
        if (Name > HashLength && Line.ends_with(Ending)) {
            const std::string FileName(Line.substr(Name));
            return NodeRelease{
                .FolderName = FileName.substr(0, FileName.size() - NodeArchiveExtension.size()),
                .FileName = FileName,
                .Sha256 = std::string(Line.substr(0, HashLength)),
            };
        }
    }
    return core::Fail(core::ErrorCode::NotFound, "nodejs.org lists no Node.js for this PC");
}

// The download addresses in a package-lock.json that npm takes on this PC.
[[nodiscard]] std::vector<std::string> ListLockedDownloads(const core::Json& Lock) {
    const auto Fits = [](const core::Json& Allowed, std::string_view Here) {
        return !Allowed.IsArray() || std::ranges::contains(ReadStrings(Allowed), Here);
    };
    std::vector<std::string> Urls;
    for (const auto& [Path, Package] : Lock["packages"].Members()) {
        const std::string Url = Package.StringOr("resolved");
        if (!Url.empty() && Fits(Package["os"], NpmOs) && Fits(Package["cpu"], NodeCpu)) {
            Urls.push_back(Url);
        }
    }
    return Urls;
}

}  // namespace

std::unique_ptr<IAiAgentSource> MakeInternetAiAgentSource() {
    return std::make_unique<InternetAiAgentSource>();
}

core::Result<AiAgentRelease> FindAiAgentRelease(
    std::string_view RegistryText,
    std::string_view AgentId,
    std::string_view Platform
) {
    const core::Result<core::Json> Registry = core::Json::Parse(RegistryText);
    if (!Registry || !(*Registry)["agents"].IsArray()) {
        return core::Fail(core::ErrorCode::InvalidData, "the list of AI agents cannot be read");
    }
    for (const core::Json& Agent : (*Registry)["agents"].Elements()) {
        if (Agent.StringOr("id") != AgentId) {
            continue;
        }
        AiAgentRelease Release{.Version = Agent.StringOr("version")};
        const core::Json& Distribution = Agent["distribution"];
        if (const core::Json& Binary = Distribution["binary"][Platform]; Binary.IsObject()) {
            Release.Url = Binary.StringOr("archive");
            Release.Sha256 = core::ToLowerAscii(Binary.StringOr("sha256"));
            Release.Program = Binary.StringOr("cmd");
            Release.Arguments = ReadStrings(Binary["args"]);
            if (Release.Sha256.empty()) {
                return core::Fail(
                    core::ErrorCode::InvalidData,
                    std::format("the list of AI agents has no checksum for {}", AgentId)
                );
            }
        } else if (const core::Json& Npm = Distribution["npx"]; Npm.IsObject()) {
            Release.NpmPackage = Npm.StringOr("package");
            Release.Arguments = ReadStrings(Npm["args"]);
        }
        if (Release.Version.empty() || (Release.Url.empty() && Release.NpmPackage.empty())) {
            break;
        }
        return Release;
    }
    return core::Fail(
        core::ErrorCode::NotFound,
        std::format("the list of AI agents has no {} for this PC ({})", AgentId, Platform)
    );
}

struct AiAgentInstaller::ImplState {
    fs::path Folder;
    std::unique_ptr<IAiAgentSource> Source;

    mutable std::mutex Mutex;
    AiAgentInstallProgress Progress;
    std::optional<core::Result<void>> Outcome;
    std::atomic<bool> Running{false};
    // Last: it stops and joins before what it uses is gone.
    std::jthread Worker;

    void BeginStep(std::string Name) {
        const std::scoped_lock Lock(Mutex);
        Progress = AiAgentInstallProgress{.Name = std::move(Name)};
    }

    void SetProgress(u64 Downloaded, u64 Total) {
        const std::scoped_lock Lock(Mutex);
        Progress.DownloadedBytes = std::min(Downloaded, Total);
        Progress.TotalBytes = Total;
    }

    [[nodiscard]] std::optional<InstalledProgram> ReadInstalled(std::string_view Id) const {
        const core::Result<core::Json> Read = ReadJsonFile(Folder / Id / "installed.json");
        if (!Read) {
            return std::nullopt;
        }
        InstalledProgram Installed{
            .Version = Read->StringOr("version"),
            .Program = Read->StringOr("program"),
            .Script = Read->StringOr("script"),
            .Arguments = ReadStrings((*Read)["arguments"]),
        };
        std::error_code Error;
        const auto Exists = [&](std::string_view Relative) {
            return fs::is_regular_file(Folder / platform::Utf8ToPath(Relative), Error);
        };
        const bool Complete = Exists(Installed.Program) && (Installed.Script.empty() || Exists(Installed.Script));
        return Complete ? std::optional(std::move(Installed)) : std::nullopt;
    }

    // Records Installed, whose files are complete, and deletes the other versions.
    [[nodiscard]] core::Result<void> Finish(std::string_view Id, const InstalledProgram& Installed) const {
        const std::string Text = core::ToCanonicalJsonText(
            core::Json{
                {"version", Installed.Version},
                {"program", Installed.Program},
                {"script", Installed.Script},
                {"arguments", Installed.Arguments},
            }
        );
        if (core::Result<void> Written =
                platform::WriteFileAtomic(Folder / Id / "installed.json", core::TextBytes(Text));
            !Written) {
            return Written;
        }
        std::error_code Error;
        for (const fs::directory_entry& Entry : fs::directory_iterator(Folder / Id, Error)) {
            if (Entry.is_directory(Error) && platform::PathToUtf8(Entry.path().filename()) != Installed.Version) {
                fs::remove_all(Entry.path(), Error);
            }
        }
        return {};
    }

    [[nodiscard]] core::Result<void> DownloadChecked(
        const std::string& Url,
        std::string_view Sha256,
        const fs::path& Destination,
        const std::stop_token& Stop
    ) {
        const core::Result<u64> Size = Source->FetchSize(Url);
        if (!Size) {
            return core::Fail(Size.error());
        }
        u64 Downloaded = 0;
        SetProgress(Downloaded, *Size);
        core::Result<void> Got = Source->Download(
            Url,
            Destination,
            [&](u64 Bytes) {
                Downloaded += Bytes;
                SetProgress(Downloaded, *Size);
            },
            Stop
        );
        if (!Got) {
            return Got;
        }
        const core::Result<std::string> Hash = platform::Sha256HexOfFile(Destination);
        if (!Hash) {
            return core::Fail(Hash.error());
        }
        if (*Hash != Sha256) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("{} arrived damaged; try again", Url));
        }
        return {};
    }

    // Work: an empty folder that is deleted afterwards. Target becomes the unpacked archive or the single program.
    [[nodiscard]] core::Result<void> DownloadProgram(
        const std::string& Url,
        std::string_view Sha256,
        std::string_view Program,
        const fs::path& Work,
        const fs::path& Target,
        const std::stop_token& Stop
    ) {
        const std::string FileName = Url.substr(Url.rfind('/') + 1);
        const fs::path Download = Work / "download";
        if (core::Result<void> Got = DownloadChecked(Url, Sha256, Download, Stop); !Got) {
            return Got;
        }
        if (IsArchive(FileName)) {
            return platform::UnpackArchive(Download, Target, Stop);
        }
        const core::Result<fs::path> File = ResolveInside(Target, Program);
        if (!File) {
            return core::Fail(File.error());
        }
        std::error_code Error;
        fs::create_directories(File->parent_path(), Error);
        fs::rename(Download, *File, Error);
        if (!Error) {
            fs::permissions(*File, fs::perms::owner_exec, fs::perm_options::add, Error);
        }
        if (Error) {
            return core::Fail(
                core::ErrorCode::IoFailed,
                std::format("cannot write {}: {}", platform::PathToUtf8(*File), Error.message())
            );
        }
        return {};
    }

    [[nodiscard]] core::Result<void> InstallNode(const fs::path& Work, const std::stop_token& Stop) {
        BeginStep("Node.js");
        const core::Result<std::string> Sums = Source->FetchText(std::format("{}/SHASUMS256.txt", NodeFolderUrl), Stop);
        if (!Sums) {
            return core::Fail(Sums.error());
        }
        const core::Result<NodeRelease> Release = FindNodeRelease(*Sums);
        if (!Release) {
            return core::Fail(Release.error());
        }
        const fs::path Target = Folder / NodeId / Release->FolderName;
        const std::string Url = std::format("{}/{}", NodeFolderUrl, Release->FileName);
        if (core::Result<void> Got = DownloadProgram(Url, Release->Sha256, {}, Work, Target, Stop); !Got) {
            return Got;
        }
        // The archive holds one folder, named like itself.
        const std::string Inside = std::format("{}/{}/{}", NodeId, Release->FolderName, Release->FolderName);
        return Finish(
            NodeId,
            InstalledProgram{
                .Version = Release->FolderName,
                .Program = std::format("{}/{}", Inside, NodeProgram),
                .Script = std::format("{}/{}", Inside, NpmScript),
            }
        );
    }

    [[nodiscard]] core::Result<InstalledProgram> InstallNpmPackage(
        const AiAgentRelease& Release,
        const std::string& AgentId,
        const std::string& DisplayName,
        const fs::path& Work,
        const std::stop_token& Stop
    ) {
        std::optional<InstalledProgram> Node = ReadInstalled(NodeId);
        if (!Node.has_value()) {
            if (core::Result<void> Installed = InstallNode(Work, Stop); !Installed) {
                return core::Fail(std::move(Installed).error().WithContext("Node.js"));
            }
            Node = ReadInstalled(NodeId);
        }
        if (!Node.has_value()) {
            return core::Fail(core::ErrorCode::InvalidData, "the downloaded Node.js is incomplete");
        }
        BeginStep(DisplayName);
        const std::string Inside = std::format("{}/{}", AgentId, Release.Version);
        const fs::path Target = Folder / platform::Utf8ToPath(Inside);
        std::error_code Error;
        fs::create_directories(Target, Error);
        const fs::path Cache = Work / "npm";
        const auto RunNpm = [&](std::vector<std::string> Arguments, const std::function<void()>& WhileRunning) {
            Arguments.insert(Arguments.begin(), platform::PathToUtf8(Folder / platform::Utf8ToPath(Node->Script)));
            // A package may not run a script of its own while it is installed.
            Arguments.insert(
                Arguments.end(),
                {"--ignore-scripts",
                 "--no-audit",
                 "--no-fund",
                 "--no-update-notifier",
                 "--prefix",
                 platform::PathToUtf8(Target),
                 "--cache",
                 platform::PathToUtf8(Cache)}
            );
            return Source->Run(
                platform::ProcessLaunchOptions{
                    .ExecutablePath = platform::PathToUtf8(Folder / platform::Utf8ToPath(Node->Program)),
                    .Arguments = std::move(Arguments),
                },
                Target,
                WhileRunning,
                Stop
            );
        };
        if (core::Result<void> Locked = RunNpm({"install", "--package-lock-only", Release.NpmPackage}, {}); !Locked) {
            return core::Fail(std::move(Locked).error());
        }
        const core::Result<core::Json> Lock = ReadJsonFile(Target / "package-lock.json");
        if (!Lock) {
            return core::Fail(Lock.error());
        }
        u64 Total = 0;
        for (const std::string& Url : ListLockedDownloads(*Lock)) {
            const core::Result<u64> Size = Source->FetchSize(Url);
            if (!Size) {
                return core::Fail(Size.error());
            }
            Total += *Size;
        }
        const u64 Before = GetFolderSize(Cache);
        SetProgress(0, Total);
        auto NextLook = std::chrono::steady_clock::now();
        const auto WatchDownload = [&] {
            if (const auto Now = std::chrono::steady_clock::now(); Now >= NextLook) {
                NextLook = Now + ProgressInterval;
                SetProgress(GetFolderSize(Cache) - Before, Total);
            }
        };
        if (core::Result<void> Installed = RunNpm({"ci"}, WatchDownload); !Installed) {
            return core::Fail(std::move(Installed).error());
        }

        const std::string PackageFolder = std::format("{}/node_modules/{}", Inside, GetPackageName(Release.NpmPackage));
        const fs::path PackagePath = Folder / platform::Utf8ToPath(PackageFolder);
        const core::Result<core::Json> Package = ReadJsonFile(PackagePath / "package.json");
        if (!Package) {
            return core::Fail(Package.error());
        }
        // One script, or a map of command names to scripts, of which npx also takes the only one.
        const core::Json& Programs = (*Package)["bin"];
        const core::Json& Program =
            Programs.IsObject() && !Programs.IsEmpty() ? Programs.Members().begin()->second : Programs;
        const std::string Script = Program.IsString() ? *Program.AsString() : std::string{};
        if (const core::Result<fs::path> Resolved = ResolveInside(PackagePath, Script); !Resolved) {
            return core::Fail(Resolved.error());
        }
        return InstalledProgram{
            .Version = Release.Version,
            .Program = Node->Program,
            .Script = std::format("{}/{}", PackageFolder, Script),
            .Arguments = Release.Arguments,
        };
    }

    [[nodiscard]] core::Result<InstalledProgram> InstallReadyProgram(
        const AiAgentRelease& Release,
        const std::string& AgentId,
        const fs::path& Work,
        const std::stop_token& Stop
    ) {
        const std::string Inside = std::format("{}/{}", AgentId, Release.Version);
        const fs::path Target = Folder / platform::Utf8ToPath(Inside);
        if (core::Result<void> Got = DownloadProgram(Release.Url, Release.Sha256, Release.Program, Work, Target, Stop);
            !Got) {
            return core::Fail(std::move(Got).error());
        }
        const core::Result<fs::path> Program = ResolveInside(Target, Release.Program);
        if (!Program) {
            return core::Fail(Program.error());
        }
        return InstalledProgram{
            .Version = Release.Version,
            .Program = platform::PathToUtf8(Program->lexically_relative(Folder)),
            .Script = {},
            .Arguments = Release.Arguments,
        };
    }

    [[nodiscard]] core::Result<void> Install(
        const std::string& AgentId,
        const std::string& DisplayName,
        const std::stop_token& Stop
    ) {
        BeginStep(DisplayName);
        const core::Result<platform::ExclusiveFileLock> Lock =
            platform::ExclusiveFileLock::TryAcquire(Folder / "install.lock");
        if (!Lock) {
            return core::Fail(
                Lock.error().Code == core::ErrorCode::Refused
                    ? core::Error{
                          .Code = core::ErrorCode::Refused,
                          .Message = "another Editor is downloading an AI right now; try again when it is done",
                      }
                    : Lock.error()
            );
        }
        const core::Result<std::string> Registry = Source->FetchText(RegistryUrl, Stop);
        if (!Registry) {
            return core::Fail(Registry.error());
        }
        const core::Result<AiAgentRelease> Release =
            FindAiAgentRelease(*Registry, AgentId, std::format("{}-{}", RegistryOs, RegistryCpu));
        if (!Release) {
            return core::Fail(Release.error());
        }

        const fs::path Work = Folder / "downloading";
        std::error_code Error;
        fs::remove_all(Work, Error);
        fs::create_directories(Work, Error);
        core::Result<InstalledProgram> Installed = Release->Url.empty()
            ? InstallNpmPackage(*Release, AgentId, DisplayName, Work, Stop)
            : InstallReadyProgram(*Release, AgentId, Work, Stop);
        fs::remove_all(Work, Error);
        if (!Installed) {
            return core::Fail(std::move(Installed).error());
        }
        if (core::Result<void> Finished = Finish(AgentId, *Installed); !Finished) {
            return Finished;
        }
        if (!ReadInstalled(AgentId).has_value()) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("the downloaded {} is incomplete", DisplayName)
            );
        }
        PLANA_LOG_INFO("Downloaded {} {} into '{}'", AgentId, Installed->Version, platform::PathToUtf8(Folder));
        return {};
    }
};

AiAgentInstaller::AiAgentInstaller(fs::path InFolder, std::unique_ptr<IAiAgentSource> InSource)
    : Impl(std::make_unique<ImplState>()) {
    Impl->Folder = std::move(InFolder);
    Impl->Source = std::move(InSource);
}

AiAgentInstaller::~AiAgentInstaller() = default;

std::optional<platform::ProcessLaunchOptions> AiAgentInstaller::FindInstalled(std::string_view AgentId) const {
    std::optional<InstalledProgram> Installed = Impl->ReadInstalled(AgentId);
    if (!Installed.has_value()) {
        return std::nullopt;
    }
    const auto Resolve = [this](std::string_view Relative) {
        return platform::PathToUtf8(Impl->Folder / platform::Utf8ToPath(Relative));
    };
    platform::ProcessLaunchOptions Options{
        .ExecutablePath = Resolve(Installed->Program),
        .Arguments = std::move(Installed->Arguments),
    };
    if (!Installed->Script.empty()) {
        Options.Arguments.insert(Options.Arguments.begin(), Resolve(Installed->Script));
    }
    return Options;
}

void AiAgentInstaller::Start(std::string AgentId, std::string DisplayName) {
    if (Impl->Running.exchange(true)) {
        return;
    }
    Impl->Worker = core::StartThread([State = Impl.get(),
                                      AgentId = std::move(AgentId),
                                      DisplayName = std::move(DisplayName)](const std::stop_token& Stop) {
        core::Result<void> Installed = State->Install(AgentId, DisplayName, Stop);
        if (!Installed && Stop.stop_requested()) {
            Installed = core::Fail(core::ErrorCode::Cancelled, "the download was stopped");
        }
        const std::scoped_lock Lock(State->Mutex);
        State->Outcome = std::move(Installed);
        State->Running.store(false);
    });
}

void AiAgentInstaller::Cancel() {
    Impl->Worker.request_stop();
}

bool AiAgentInstaller::IsRunning() const noexcept {
    return Impl->Running.load();
}

AiAgentInstallProgress AiAgentInstaller::GetProgress() const {
    const std::scoped_lock Lock(Impl->Mutex);
    return Impl->Progress;
}

std::optional<core::Result<void>> AiAgentInstaller::TakeResult() {
    const std::scoped_lock Lock(Impl->Mutex);
    return std::exchange(Impl->Outcome, std::nullopt);
}

}  // namespace plana::agent

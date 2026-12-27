#include "plana/launcher/LauncherSession.h"

#include <algorithm>
#include <cstdint>
#include <format>
#include <system_error>
#include <utility>
#include <vector>

#include "plana/core/EnumNames.h"
#include "plana/core/Log.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/Process.h"
#include "plana/platform/Sha256.h"

namespace plana::launcher {

namespace {

namespace fs = std::filesystem;

constexpr std::chrono::milliseconds SpeedWindow{800};

bool IsBusy(LauncherPhase Phase) {
    return Phase == LauncherPhase::Checking || Phase == LauncherPhase::Downloading ||
        Phase == LauncherPhase::Installing || Phase == LauncherPhase::Verifying || Phase == LauncherPhase::Removing ||
        Phase == LauncherPhase::Uninstalling;
}

fs::path GetReplacedLauncherProgram(const fs::path& LauncherProgram) {
    fs::path Replaced = LauncherProgram;
    Replaced += ".old";
    return Replaced;
}

struct UpdateSize {
    u64 Download = 0;
    // The archives stay until every pack is unpacked.
    u64 Disk = 0;
};

UpdateSize MeasureUpdate(const LauncherState& State, const std::string& NewProduct) {
    UpdateSize Size;
    if (State.Latest.has_value()) {
        ProductNames Products = ListChosenProducts(State.Installed, *State.Latest);
        Products.insert(NewProduct);
        for (const ReleasePack* Pack : ListMissingPacks(State.Installed, *State.Latest, Products)) {
            Size.Download += Pack->Archive.Size;
            for (const ReleaseFile& File : Pack->Files) {
                Size.Disk += File.Size;
            }
        }
        Size.Disk += Size.Download;
    }
    return Size;
}

const char* GetPageModeName(PageMode Mode) {
    switch (Mode) {
        case PageMode::Install:
            return "install";
        case PageMode::Launcher:
            return "launcher";
        case PageMode::Uninstall:
            return "uninstall";
    }
    return "";
}

}  // namespace

core::Json ToPageJson(const LauncherState& State, const PageContext& Context) {
    core::Json Out = core::Json::MakeObject();
    Out["Mode"] = GetPageModeName(Context.Mode);
    Out["InstallFolder"] = Context.InstallFolder;
    Out["FreeBytes"] = Context.FreeBytes;
    Out["StartError"] = Context.StartError;
    Out["IsGraphicsUnsupported"] = Context.IsGraphicsUnsupported;
    Out["GraphicsAdapter"] = Context.GraphicsAdapter;
    Out["Phase"] = core::EnumName(State.Phase);
    Out["IsOffline"] = State.IsOffline;
    Out["IsEngineRunning"] = State.IsEngineRunning;
    Out["InstalledVersion"] = State.InstalledVersion;
    Out["LatestVersion"] = State.Latest.has_value() ? State.Latest->Version : std::string{};
    Out["DownloadedBytes"] = State.DownloadedBytes;
    Out["DownloadBytes"] = State.DownloadBytes;
    Out["BytesPerSecond"] = State.BytesPerSecond;
    Out["KeptChangeCount"] = State.KeptChangeCount;
    if (State.Failure.has_value()) {
        Out["ErrorCode"] = core::EnumName(State.Failure->Code);
        Out["ErrorMessage"] = State.Failure->Message;
    }
    if (State.Latest.has_value()) {
        const UpdateSize Size = MeasureUpdate(State, {});
        Out["UpdateDownloadBytes"] = Size.Download;
        Out["UpdateDiskBytes"] = Size.Disk;
    }
    core::Json Products = core::Json::MakeArray();
    const std::optional<ReleaseManifest>& Newest = State.Latest.has_value() ? State.Latest : State.Installed;
    if (Newest.has_value()) {
        Out["Title"] = Newest->Title;
        Out["ReleaseDate"] = Newest->ReleaseDate;
        Out["Notes"] = core::Json(Newest->Notes);
        for (const ReleaseProduct& Product : Newest->Products) {
            const ReleaseProduct* Present = FindInstalledProduct(State.Installed, Product.Name);
            const UpdateSize Size = Present != nullptr ? UpdateSize{} : MeasureUpdate(State, Product.Name);
            core::Json Item = core::Json::MakeObject();
            Item["Name"] = Product.Name;
            Item["DisplayName"] = Product.DisplayName;
            Item["Description"] = Product.Description;
            Item["IsGame"] = Product.IsGame;
            Item["IsInstalled"] = Present != nullptr;
            Item["IsRemovable"] = Present != nullptr && !Present->Packs.empty();
            Item["DownloadBytes"] = Size.Download;
            Item["DiskBytes"] = Size.Disk;
            Products.PushBack(std::move(Item));
        }
    }
    Out["Products"] = std::move(Products);
    return Out;
}

LauncherSession::LauncherSession(
    Installation InInstall,
    fs::path InLauncherProgram,
    std::string InLauncherVersion,
    IReleaseSource& InSource
)
    : Install(std::move(InInstall))
    , LauncherProgram(std::move(InLauncherProgram))
    , LauncherVersion(std::move(InLauncherVersion))
    , Source(InSource) {
    SettlePhase({});
}

LauncherSession::~LauncherSession() {
    Worker.request_stop();
}

LauncherState LauncherSession::GetState() const {
    const std::scoped_lock Lock(StateMutex);
    return State;
}

void LauncherSession::ChangeState(const std::function<void(LauncherState&)>& Change) {
    const std::scoped_lock Lock(StateMutex);
    Change(State);
}

void LauncherSession::StartJob(std::function<void(const std::stop_token&)> Job) {
    // The previous job has set its last state; only its thread may still be ending.
    if (Worker.joinable()) {
        Worker.join();
    }
    Worker = std::jthread([Job = std::move(Job)](const std::stop_token& Stop) {
        Job(Stop);
    });
}

void LauncherSession::WaitUntilIdle() {
    if (Worker.joinable()) {
        Worker.join();
    }
}

void LauncherSession::CheckForUpdate() {
    if (IsBusy(GetState().Phase)) {
        return;
    }
    ChangeState([](LauncherState& Changed) {
        Changed.Phase = LauncherPhase::Checking;
        Changed.Failure.reset();
    });
    StartJob([this](const std::stop_token& Stop) {
        core::Result<void> Fetched = FetchLatest();
        // An old launcher still installs and starts the engine, so failing to replace it stops nothing.
        if (Fetched) {
            if (const core::Result<void> Replaced = UpdateLauncherProgram(Stop); !Replaced) {
                PLANA_LOG_WARN("the launcher could not update itself: {}", Replaced.error().Message);
            }
        }
        SettlePhase(std::move(Fetched));
    });
}

void LauncherSession::Update(std::string NewProduct) {
    if (IsBusy(GetState().Phase)) {
        return;
    }
    ChangeState([](LauncherState& Changed) {
        Changed.Phase = LauncherPhase::Downloading;
        Changed.Failure.reset();
        Changed.DownloadedBytes = 0;
        Changed.DownloadBytes = 0;
        Changed.BytesPerSecond = 0.0;
        Changed.KeptChangeCount = 0;
    });
    StartJob([this, NewProduct = std::move(NewProduct)](const std::stop_token& Stop) {
        SettlePhase(DownloadAndInstall(NewProduct, Stop));
    });
}

void LauncherSession::RemoveProduct(std::string Name) {
    if (IsBusy(GetState().Phase)) {
        return;
    }
    ChangeState([](LauncherState& Changed) {
        Changed.Phase = LauncherPhase::Removing;
        Changed.Failure.reset();
        Changed.KeptChangeCount = 0;
    });
    StartJob([this, Name = std::move(Name)](const std::stop_token&) {
        const LauncherState Current = GetState();
        if (!Current.Installed.has_value() || FindInstalledProduct(Current.Installed, Name) == nullptr) {
            SettlePhase(core::Fail(core::ErrorCode::Internal, std::format("'{}' is not installed", Name)));
            return;
        }
        if (Install.IsAnyProductRunning(*Current.Installed)) {
            SettlePhase(core::Fail(core::ErrorCode::Refused, "close the Editor and the games first"));
            return;
        }
        ProductNames Remaining = ListChosenProducts(Current.Installed, *Current.Installed);
        Remaining.erase(Name);
        core::Result<u32> Kept = Install.FinishUpdate(*Current.Installed, Remaining);
        if (!Kept) {
            SettlePhase(core::Fail(std::move(Kept).error()));
            return;
        }
        ChangeState([&Kept](LauncherState& Changed) {
            Changed.KeptChangeCount = *Kept;
        });
        SettlePhase({});
    });
}

void LauncherSession::Repair() {
    if (IsBusy(GetState().Phase)) {
        return;
    }
    ChangeState([](LauncherState& Changed) {
        Changed.Phase = LauncherPhase::Verifying;
        Changed.Failure.reset();
        Changed.DownloadedBytes = 0;
        Changed.DownloadBytes = 0;
        Changed.KeptChangeCount = 0;
    });
    StartJob([this](const std::stop_token& Stop) {
        core::Result<u32> Damaged = Install.MarkDamagedPacks();
        if (!Damaged) {
            SettlePhase(core::Fail(std::move(Damaged).error()));
            return;
        }
        if (*Damaged == 0) {
            SettlePhase({});
            return;
        }
        ChangeState([](LauncherState& Changed) {
            Changed.Phase = LauncherPhase::Downloading;
        });
        SettlePhase(DownloadAndInstall({}, Stop));
    });
}

void LauncherSession::Uninstall() {
    if (IsBusy(GetState().Phase)) {
        return;
    }
    ChangeState([](LauncherState& Changed) {
        Changed.Phase = LauncherPhase::Uninstalling;
        Changed.Failure.reset();
    });
    StartJob([this](const std::stop_token&) {
        const LauncherState Current = GetState();
        if (Current.Installed.has_value() && Install.IsAnyProductRunning(*Current.Installed)) {
            SettlePhase(core::Fail(core::ErrorCode::Refused, "close the Editor and the games first"));
            return;
        }
        core::Result<u32> Kept = Install.RemoveInstalledFiles();
        if (!Kept) {
            SettlePhase(core::Fail(std::move(Kept).error()));
            return;
        }
        ChangeState([&Kept](LauncherState& Changed) {
            Changed.Phase = LauncherPhase::Uninstalled;
            Changed.KeptChangeCount = *Kept;
        });
    });
}

void LauncherSession::Pause() {
    Worker.request_stop();
}

void LauncherSession::SettlePhase(core::Result<void> Outcome) {
    core::Result<std::optional<ReleaseManifest>> Installed = Install.ReadInstalled();
    ChangeState([&Installed, &Outcome](LauncherState& Changed) {
        Changed.Installed.reset();
        if (Installed) {
            Changed.Installed = *std::move(Installed);
        } else {
            Changed.Failure = std::move(Installed).error();
        }
        // installed.json has packs but no version while the first install is unfinished.
        Changed.InstalledVersion = Changed.Installed.has_value() ? Changed.Installed->Version : std::string{};
        // A paused download is not a failure.
        if (!Outcome && Outcome.error().Code != core::ErrorCode::Cancelled) {
            Changed.Failure = std::move(Outcome).error();
        }
        Changed.BytesPerSecond = 0.0;
        if (Changed.InstalledVersion.empty()) {
            Changed.Phase = LauncherPhase::NotInstalled;
        } else if (
            Changed.Latest.has_value() &&
            (Changed.Latest->Version != Changed.InstalledVersion ||
             !ListMissingPacks(
                  Changed.Installed,
                  *Changed.Latest,
                  ListChosenProducts(Changed.Installed, *Changed.Latest)
             )
                  .empty())
        ) {
            Changed.Phase = LauncherPhase::UpdateAvailable;
        } else {
            Changed.Phase = LauncherPhase::Ready;
        }
    });
}

core::Result<void> LauncherSession::FetchLatest() {
    core::Result<std::string> Text = Source.FetchLatestManifest();
    ChangeState([&Text](LauncherState& Changed) {
        Changed.IsOffline = !Text && Text.error().Code == core::ErrorCode::NotFound;
    });
    if (!Text) {
        return core::Fail(std::move(Text).error());
    }
    core::Result<ReleaseManifest> Latest = ParseReleaseManifest(*Text);
    if (!Latest) {
        return core::Fail(std::move(Latest).error());
    }
    // An old release stays signed: whoever offers it again would bring back what a newer one fixed.
    for (const std::string& Present : {LauncherVersion, GetState().InstalledVersion}) {
        if (IsOlderVersion(Latest->Version, Present)) {
            return core::Fail(
                core::ErrorCode::Unsupported,
                std::format("the offered release {} is older than {}, which is here", Latest->Version, Present)
            );
        }
    }
    ChangeState([&Latest](LauncherState& Changed) {
        Changed.Latest = *std::move(Latest);
    });
    return {};
}

void LauncherSession::AddDownloadedBytes(u64 Bytes) {
    ChangeState([this, Bytes](LauncherState& Changed) {
        Changed.DownloadedBytes += Bytes;
        SpeedWindowBytes += Bytes;
        const auto Now = std::chrono::steady_clock::now();
        const std::chrono::duration<f64> Elapsed = Now - SpeedWindowStart;
        if (Elapsed >= SpeedWindow) {
            Changed.BytesPerSecond = static_cast<f64>(SpeedWindowBytes) / Elapsed.count();
            SpeedWindowStart = Now;
            SpeedWindowBytes = 0;
        }
    });
}

core::Result<fs::path> LauncherSession::DownloadAsset(const ReleaseAsset& Asset, const std::stop_token& Stop) {
    // Named by content, so a partial file of an older release is never continued.
    fs::path Path = Install.GetDownloadFolder() / platform::Utf8ToPath(Asset.Sha256);
    std::error_code Error;
    fs::create_directories(Path.parent_path(), Error);
    if (const std::uintmax_t Present = fs::file_size(Path, Error); !Error) {
        AddDownloadedBytes(std::min<u64>(Present, Asset.Size));
    }
    const auto OnBytes = [this](u64 Bytes) {
        AddDownloadedBytes(Bytes);
    };
    if (core::Result<void> Downloaded = Source.Download(Asset, Path, OnBytes, Stop); !Downloaded) {
        return core::Fail(std::move(Downloaded).error());
    }
    core::Result<std::string> Hash = platform::Sha256HexOfFile(Path);
    if (!Hash) {
        return core::Fail(std::move(Hash).error());
    }
    if (*Hash != Asset.Sha256) {
        fs::remove(Path, Error);
        return core::Fail(core::ErrorCode::InvalidData, std::format("{} arrived damaged; try again", Asset.FileName));
    }
    return Path;
}

core::Result<void> LauncherSession::UpdateLauncherProgram(const std::stop_token& Stop) {
    std::error_code Error;
    const LauncherState Current = GetState();
    if (!Current.Latest.has_value() || !fs::exists(LauncherProgram, Error)) {
        return {};
    }
    const ReleaseAsset& Newest = Current.Latest->Launcher;
    const core::Result<std::string> Present = platform::Sha256HexOfFile(LauncherProgram);
    if (Present && *Present == Newest.Sha256) {
        return {};
    }
    core::Result<fs::path> Downloaded = DownloadAsset(Newest, Stop);
    if (!Downloaded) {
        return core::Fail(std::move(Downloaded).error());
    }
    // Windows lets a running program be renamed, not overwritten.
    const fs::path Replaced = GetReplacedLauncherProgram(LauncherProgram);
    fs::remove(Replaced, Error);
    fs::rename(LauncherProgram, Replaced, Error);
    if (!Error) {
        fs::rename(*Downloaded, LauncherProgram, Error);
        if (Error) {
            std::error_code Ignored;
            fs::rename(Replaced, LauncherProgram, Ignored);
        }
    }
    if (Error) {
        return core::Fail(core::ErrorCode::IoFailed, Error.message());
    }
    ChangeState([](LauncherState& Changed) {
        Changed.IsLauncherReplaced = true;
    });
    return {};
}

core::Result<void> LauncherSession::DownloadAndInstall(const std::string& NewProduct, const std::stop_token& Stop) {
    if (core::Result<void> Fetched = FetchLatest(); !Fetched) {
        return Fetched;
    }
    core::Result<std::optional<ReleaseManifest>> Installed = Install.ReadInstalled();
    if (!Installed) {
        return core::Fail(std::move(Installed).error());
    }
    const LauncherState Current = GetState();
    if (!Current.Latest.has_value()) {
        return core::Fail(core::ErrorCode::NotFound, "there is no release to install");
    }
    const ReleaseManifest& Latest = *Current.Latest;
    ProductNames Products = ListChosenProducts(*Installed, Latest);
    if (!NewProduct.empty()) {
        if (FindProduct(Latest, NewProduct) == nullptr) {
            return core::Fail(core::ErrorCode::Internal, std::format("the newest release has no '{}'", NewProduct));
        }
        Products.insert(NewProduct);
    }
    const std::vector<const ReleasePack*> Missing = ListMissingPacks(*Installed, Latest, Products);

    ChangeState([this, &Missing](LauncherState& Changed) {
        for (const ReleasePack* Pack : Missing) {
            Changed.DownloadBytes += Pack->Archive.Size;
        }
        SpeedWindowStart = std::chrono::steady_clock::now();
        SpeedWindowBytes = 0;
    });
    // Every download first: the installed engine stays usable until all of the new one is here.
    std::vector<fs::path> Archives;
    for (const ReleasePack* Pack : Missing) {
        core::Result<fs::path> Archive = DownloadAsset(Pack->Archive, Stop);
        if (!Archive) {
            return core::Fail(std::move(Archive).error());
        }
        Archives.push_back(*std::move(Archive));
    }

    if (Installed->has_value() && Install.IsAnyProductRunning(**Installed)) {
        return core::Fail(core::ErrorCode::Refused, "close the Editor and the games first");
    }
    ChangeState([](LauncherState& Changed) {
        Changed.Phase = LauncherPhase::Installing;
    });
    u32 KeptCount = 0;
    for (usize Index = 0; Index < Missing.size(); ++Index) {
        core::Result<u32> Kept = Install.InstallPack(Latest, *Missing[Index], Archives[Index]);
        if (!Kept) {
            return core::Fail(std::move(Kept).error());
        }
        KeptCount += *Kept;
    }
    core::Result<u32> Kept = Install.FinishUpdate(Latest, Products);
    if (!Kept) {
        return core::Fail(std::move(Kept).error());
    }
    KeptCount += *Kept;
    ChangeState([KeptCount](LauncherState& Changed) {
        Changed.KeptChangeCount = KeptCount;
    });
    return {};
}

core::Result<void> LauncherSession::StartProduct(std::string_view Name, ProductMode Mode) {
    const LauncherState Current = GetState();
    const ReleaseProduct* Product = FindInstalledProduct(Current.Installed, Name);
    if (Product == nullptr) {
        return core::Fail(core::ErrorCode::NotFound, std::format("'{}' is not installed", Name));
    }

    platform::ProcessLaunchOptions Options;
    Options.ExecutablePath =
        platform::PathToUtf8(Install.GetEngineFolder() / platform::Utf8ToPath(Product->Executable));
    Options.HideConsole = true;
    Options.Arguments =
        {Mode == ProductMode::Edit ? "--editor" : "--window", "--scene", Product->DefaultScene, "--maximized"};
    if (core::Result<void> Started = platform::LaunchProcess(Options); !Started) {
        return Started;
    }
    ChangeState([](LauncherState& Changed) {
        Changed.IsEngineRunning = true;
    });
    return {};
}

void LauncherSession::RefreshEngineRunning() {
    const LauncherState Current = GetState();
    if (!Current.Installed.has_value() || IsBusy(Current.Phase)) {
        return;
    }
    const bool IsRunning = Install.IsAnyProductRunning(*Current.Installed);
    ChangeState([IsRunning](LauncherState& Changed) {
        Changed.IsEngineRunning = IsRunning;
    });
}

}  // namespace plana::launcher

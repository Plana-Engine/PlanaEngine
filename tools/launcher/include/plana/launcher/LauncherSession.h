#pragma once

#include <chrono>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/launcher/Installation.h"
#include "plana/launcher/ReleaseManifest.h"
#include "plana/launcher/ReleaseSource.h"

namespace plana::launcher {

enum class LauncherPhase : u8 {
    // Asking for the newest release.
    Checking,
    // No engine here yet.
    NotInstalled,
    UpdateAvailable,
    // The installed engine can start; also when the newest release is unknown (LauncherState::IsOffline).
    Ready,
    Downloading,
    Installing,
    // Comparing every installed file with its release.
    Verifying,
    // Deleting one product.
    Removing,
    Uninstalling,
    Uninstalled,
};

struct LauncherState {
    LauncherPhase Phase = LauncherPhase::NotInstalled;
    bool IsOffline = false;
    bool IsEngineRunning = false;
    // The launcher's own file is now the newest one: start it again.
    bool IsLauncherReplaced = false;
    std::string InstalledVersion;
    std::optional<ReleaseManifest> Latest;
    std::optional<ReleaseManifest> Installed;
    u64 DownloadedBytes = 0;
    u64 DownloadBytes = 0;
    f64 BytesPerSecond = 0.0;
    // Files of the user that the last install or repair moved to Installation::GetKeptChangesFolder().
    u32 KeptChangeCount = 0;
    // Why the last job failed; the page has a sentence for each code.
    std::optional<core::Error> Failure;
};

// Which screen the page shows.
enum class PageMode : u8 {
    Install,
    Launcher,
    Uninstall,
};

// What the page shows beside the session's state.
struct PageContext {
    PageMode Mode = PageMode::Launcher;
    std::string InstallFolder;
    u64 FreeBytes = 0;
    std::string StartError;
    bool IsGraphicsUnsupported = false;
    std::string GraphicsAdapter;
};

// Everything the page of tools/launcher/ui draws. Leaves out the file lists.
[[nodiscard]] core::Json ToPageJson(const LauncherState& State, const PageContext& Context);

enum class ProductMode : u8 {
    Play,
    Edit,
};

// Checks, downloads and installs on a worker thread, one job at a time; every function returns at once and is called
// from the window's thread.
class LauncherSession final {
public:
    // InLauncherProgram: the installed launcher, which a check replaces when the newest release has another one.
    // InLauncherVersion: the release this launcher came with; it refuses older ones.
    LauncherSession(
        Installation InInstall,
        std::filesystem::path InLauncherProgram,
        std::string InLauncherVersion,
        IReleaseSource& InSource
    );
    ~LauncherSession();
    LauncherSession(const LauncherSession&) = delete;
    LauncherSession& operator=(const LauncherSession&) = delete;

    [[nodiscard]] const Installation& GetInstallation() const noexcept {
        return Install;
    }
    [[nodiscard]] LauncherState GetState() const;

    void CheckForUpdate();
    // Installs or updates to the newest release: the products that are here, and NewProduct when it names one.
    void Update(std::string NewProduct = {});
    // Deletes the packs that no other installed product needs.
    void RemoveProduct(std::string Name);
    // Finds changed and missing files and installs them again.
    void Repair();
    void Uninstall();
    // Stops a download; Update() continues it.
    void Pause();
    [[nodiscard]] core::Result<void> StartProduct(std::string_view Name, ProductMode Mode);
    // Notices the Editor and games starting and closing. Call about once a second.
    void RefreshEngineRunning();

    void WaitUntilIdle();

private:
    void StartJob(std::function<void(const std::stop_token&)> Job);
    void ChangeState(const std::function<void(LauncherState&)>& Change);
    void SettlePhase(core::Result<void> Outcome);
    [[nodiscard]] core::Result<void> FetchLatest();
    [[nodiscard]] core::Result<void> DownloadAndInstall(const std::string& NewProduct, const std::stop_token& Stop);
    [[nodiscard]] core::Result<void> UpdateLauncherProgram(const std::stop_token& Stop);
    [[nodiscard]] core::Result<std::filesystem::path> DownloadAsset(
        const ReleaseAsset& Asset,
        const std::stop_token& Stop
    );
    void AddDownloadedBytes(u64 Bytes);

    Installation Install;
    std::filesystem::path LauncherProgram;
    std::string LauncherVersion;
    IReleaseSource& Source;

    mutable std::mutex StateMutex;
    LauncherState State;
    std::chrono::steady_clock::time_point SpeedWindowStart;
    u64 SpeedWindowBytes = 0;

    std::jthread Worker;
};

}  // namespace plana::launcher

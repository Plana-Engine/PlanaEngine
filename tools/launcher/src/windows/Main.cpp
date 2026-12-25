#include <Windows.h>
#include <objbase.h>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "DesktopIntegration.h"
#include "GitHubReleaseSource.h"
#include "LauncherWindow.h"
#include "WideText.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Types.h"
#include "plana/launcher/Installation.h"
#include "plana/launcher/LauncherSession.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/Process.h"
#include "plana/rhi/GraphicsSupport.h"

namespace {

using namespace plana;
using namespace plana::launcher;
namespace fs = std::filesystem;

constexpr i32 TicksPerEngineCheck = 10;

// Which screen the page shows.
enum class PageMode : u8 {
    Install,
    Launcher,
    Uninstall,
};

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

void ShowError(std::string_view Text) {
    MessageBoxW(nullptr, ToWide(Text).c_str(), L"프라나 엔진", MB_ICONERROR);
}

core::Result<void> StartProgram(const fs::path& Program) {
    platform::ProcessLaunchRequest Request;
    Request.ExecutablePath = platform::PathToUtf8(Program);
    return platform::LaunchProcess(Request);
}

class LauncherProgram final {
public:
    LauncherProgram(PageMode InMode, fs::path InInstallFolder)
        : Mode(InMode) {
        OpenSession(std::move(InInstallFolder));
    }

    [[nodiscard]] i32 Run() {
        const core::Result<void> Opened = Window.Open(
            [this](const core::Json& Message) {
                HandlePageMessage(Message);
            },
            [this] {
                Tick();
            }
        );
        if (!Opened) {
            if (Opened.error().Code != core::ErrorCode::NotFound) {
                ShowError(Opened.error().Message);
                return 1;
            }
            const i32 Answer = MessageBoxW(
                nullptr,
                L"런처 화면에 필요한 Microsoft Edge WebView2가 이 PC에 없습니다.\n"
                L"확인을 누르면 Microsoft의 설치 파일을 받습니다. 설치한 뒤 다시 실행해 주세요.",
                L"프라나 엔진",
                MB_OKCANCEL | MB_ICONINFORMATION
            );
            if (Answer == IDOK) {
                OpenInShell(L"https://go.microsoft.com/fwlink/p/?LinkId=2124703");
            }
            return 1;
        }
        if (Mode != PageMode::Uninstall) {
            Session->CheckForUpdate();
        }
        Window.RunUntilClosed();
        return 0;
    }

private:
    void OpenSession(fs::path Folder) {
        const fs::path Program = Folder / LauncherFileName;
        Session =
            std::make_unique<LauncherSession>(Installation(std::move(Folder)), Program, PLANA_RELEASE_VERSION, Source);
    }

    [[nodiscard]] const fs::path& GetInstallFolder() const {
        return Session->GetInstallation().GetRoot();
    }

    void Tick() {
        if (++TickCount % TicksPerEngineCheck == 0) {
            Session->RefreshEngineRunning();
        }
        const LauncherState State = Session->GetState();
        if (State.IsLauncherReplaced && State.Phase != LauncherPhase::Checking) {
            const fs::path Replacement = GetInstallFolder() / LauncherFileName;
            // Closed first: a starting launcher that finds this window would only bring it to the front.
            Window.Close();
            if (!StartProgram(Replacement)) {
                ShowError("새 버전의 런처를 시작하지 못했습니다. 바탕 화면의 바로 가기로 다시 실행해 주세요.");
            }
            return;
        }
        if (State.Phase == LauncherPhase::Uninstalled && !IsUninstalled) {
            IsUninstalled = true;
            UnregisterInstall();
        }
        core::Json Page = ToPageJson(State);
        Page["mode"] = GetPageModeName(Mode);
        Page["install_folder"] = ToUtf8(GetInstallFolder().wstring());
        Page["free_bytes"] = GetFreeBytes(GetInstallFolder());
        Page["start_error"] = StartError;
        const bool IsUnsupported = IsGraphicsUnsupported;
        Page["is_graphics_unsupported"] = IsUnsupported;
        Page["graphics_adapter"] = IsUnsupported ? Adapter.Name : std::string{};
        std::string Text = core::ToCompactJsonText(Page);
        if (Text != LastPageText) {
            Window.SendToPage(Page);
            LastPageText = std::move(Text);
        }
    }

    void HandlePageMessage(const core::Json& Message) {
        const std::string Action = Message.StringOr("action");
        if (Action == "loaded") {
            LastPageText.clear();
        } else if (Action == "drawn") {
            Window.ConfirmPageDrawn();
            CheckGraphics();
        } else if (Action == "minimize") {
            Window.Minimize();
        } else if (Action == "close") {
            Close();
        } else if (Action == "check") {
            Session->CheckForUpdate();
        } else if (Action == "install") {
            StartInstall();
        } else if (Action == "update") {
            Session->Update();
        } else if (Action == "get") {
            Session->Update(Message.StringOr("product"));
        } else if (Action == "remove") {
            Session->RemoveProduct(Message.StringOr("product"));
        } else if (Action == "pause") {
            Session->Pause();
        } else if (Action == "repair") {
            Session->Repair();
        } else if (Action == "uninstall") {
            Session->Uninstall();
        } else if (Action == "start") {
            StartProduct(Message.StringOr("product"), ProductMode::Play);
        } else if (Action == "edit") {
            StartProduct(Message.StringOr("product"), ProductMode::Edit);
        } else if (Action == "choose_folder") {
            ChooseInstallFolder();
        } else if (Action == "update_driver") {
            OpenInShell(Adapter.DriverPage);
        } else if (Action == "open_folder") {
            OpenInShell(GetInstallFolder());
        } else if (Action == "open_kept_changes") {
            OpenInShell(Session->GetInstallation().GetKeptChangesFolder());
        }
    }

    // Loads the graphics driver, which can take seconds and holds up other loading: only once the page is on screen.
    void CheckGraphics() {
        if (Mode != PageMode::Uninstall) {
            GraphicsCheck = std::jthread([this] {
                if (!rhi::CanRunEngine()) {
                    Adapter = FindGraphicsAdapter();
                    IsGraphicsUnsupported = true;
                }
            });
        }
    }

    void Close() {
        const bool IsRemoved = IsUninstalled;
        const fs::path Folder = GetInstallFolder();
        Window.Close();
        if (IsRemoved) {
            DeleteLauncherAfterExit(Folder);
        }
    }

    void ChooseInstallFolder() {
        if (Mode != PageMode::Install) {
            return;
        }
        if (std::optional<fs::path> Chosen = AskForFolder(Window.GetHandle(), GetInstallFolder().root_path())) {
            // Its own folder below the chosen one, so files that are already there never mix with the engine.
            OpenSession(*std::move(Chosen) / "PlanaEngine");
            Session->CheckForUpdate();
        }
    }

    // The launcher and its entry in Windows come first: after a stopped install the shortcut continues it.
    void StartInstall() {
        const fs::path& Folder = GetInstallFolder();
        std::error_code Error;
        fs::create_directories(Folder, Error);
        const fs::path Self = platform::Utf8ToPath(platform::GetCurrentExecutablePath());
        if (!Error) {
            fs::copy_file(Self, Folder / LauncherFileName, fs::copy_options::overwrite_existing, Error);
        }
        if (Error) {
            StartError = std::format("cannot write to the folder: {}", Error.message());
            return;
        }
        if (const core::Result<void> Registered = RegisterInstall(Folder); !Registered) {
            StartError = Registered.error().Message;
            return;
        }
        StartError.clear();
        Mode = PageMode::Launcher;
        Session->Update();
    }

    void StartProduct(const std::string& Name, ProductMode Start) {
        const core::Result<void> Started = Session->StartProduct(Name, Start);
        StartError = Started ? std::string{} : Started.error().Message;
        if (Started) {
            Window.Minimize();
        }
    }

    PageMode Mode;
    GitHubReleaseSource Source;
    std::unique_ptr<LauncherSession> Session;
    LauncherWindow Window;
    i32 TickCount = 0;
    std::string LastPageText;
    std::string StartError;
    bool IsUninstalled = false;
    // Written before IsGraphicsUnsupported turns true, and read only after.
    GraphicsAdapter Adapter;
    std::atomic<bool> IsGraphicsUnsupported{false};
    std::jthread GraphicsCheck;
};

// Outside the installation this program is the installer; with an engine already installed it opens its launcher.
i32 RunLauncher() {
    const std::vector<std::string> Arguments = platform::GetCurrentProcessArguments();
    const fs::path OwnFolder = platform::Utf8ToPath(platform::GetCurrentExecutablePath()).parent_path();
    const std::optional<fs::path> InstallFolder = FindInstallFolder();
    std::error_code Error;
    const bool IsInstalledLauncher = InstallFolder.has_value() && fs::equivalent(OwnFolder, *InstallFolder, Error);
    if (IsInstalledLauncher) {
        fs::remove(OwnFolder / (std::wstring(LauncherFileName) + L".old"), Error);
        const bool IsUninstall = std::ranges::contains(Arguments, "--uninstall");
        return LauncherProgram(IsUninstall ? PageMode::Uninstall : PageMode::Launcher, OwnFolder).Run();
    }
    if (InstallFolder.has_value() && fs::exists(*InstallFolder / LauncherFileName, Error) &&
        StartProgram(*InstallFolder / LauncherFileName)) {
        return 0;
    }
    return LauncherProgram(PageMode::Install, GetDefaultInstallFolder()).Run();
}

}  // namespace

// NOLINTNEXTLINE(readability-identifier-naming,custom-fixed-width-integers): Windows starts a window program by this.
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    // The installer runs from the downloads folder, where any web page can leave a DLL.
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (LauncherWindow::FocusOpenLauncher()) {
        return 0;
    }
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) {
        return 1;
    }
    const i32 ExitCode = RunLauncher();
    CoUninitialize();
    return ExitCode;
}

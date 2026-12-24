#include "DesktopIntegration.h"

#include <ShObjIdl.h>
#include <ShlObj.h>
#include <dxgi.h>
#include <shellapi.h>
#include <wrl/client.h>

#include <array>
#include <format>
#include <string>
#include <system_error>

#include "WideText.h"
#include "plana/platform/Process.h"

namespace plana::launcher {

namespace {

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

constexpr const wchar_t* UninstallKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\PlanaEngine";
constexpr const wchar_t* ShortcutFileName = L"프라나 엔진.lnk";

fs::path GetKnownFolder(const KNOWNFOLDERID& Id) {
    PWSTR Text = nullptr;
    fs::path Folder;
    if (SUCCEEDED(SHGetKnownFolderPath(Id, KF_FLAG_DEFAULT, nullptr, &Text))) {
        Folder = Text;
    }
    CoTaskMemFree(Text);
    return Folder;
}

std::array<fs::path, 2> ListShortcuts() {
    return {
        GetKnownFolder(FOLDERID_Desktop) / ShortcutFileName,
        GetKnownFolder(FOLDERID_Programs) / ShortcutFileName,
    };
}

HRESULT CreateShortcut(const fs::path& Shortcut, const fs::path& Program) {
    ComPtr<IShellLinkW> Link;
    HRESULT Status = CoCreateInstance(
        CLSID_ShellLink,
        nullptr,
        CLSCTX_INPROC_SERVER,
        IID_IShellLinkW,
        reinterpret_cast<void**>(Link.GetAddressOf())
    );
    if (FAILED(Status)) {
        return Status;
    }
    Link->SetPath(Program.c_str());
    Link->SetWorkingDirectory(Program.parent_path().c_str());
    ComPtr<IPersistFile> File;
    Status = Link->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(File.GetAddressOf()));
    return FAILED(Status) ? Status : File->Save(Shortcut.c_str(), TRUE);
}

LSTATUS SetText(HKEY Key, const wchar_t* Name, const std::wstring& Text) {
    return RegSetValueExW(
        Key,
        Name,
        0,
        REG_SZ,
        reinterpret_cast<const BYTE*>(Text.c_str()),
        static_cast<DWORD>((Text.size() + 1) * sizeof(wchar_t))
    );
}

}  // namespace

fs::path GetDefaultInstallFolder() {
    return GetKnownFolder(FOLDERID_LocalAppData) / "Programs" / "PlanaEngine";
}

fs::path GetLauncherDataFolder() {
    return GetKnownFolder(FOLDERID_LocalAppData) / "PlanaLauncher";
}

std::optional<fs::path> FindInstallFolder() {
    std::wstring Text(32768, L'\0');
    auto Size = static_cast<DWORD>(Text.size() * sizeof(wchar_t));
    if (RegGetValueW(HKEY_CURRENT_USER, UninstallKey, L"InstallLocation", RRF_RT_REG_SZ, nullptr, Text.data(), &Size) !=
        ERROR_SUCCESS) {
        return std::nullopt;
    }
    return fs::path(Text.c_str());
}

core::Result<void> RegisterInstall(const fs::path& InstallFolder) {
    const fs::path Launcher = InstallFolder / LauncherFileName;
    HKEY Key = nullptr;
    LSTATUS Status =
        RegCreateKeyExW(HKEY_CURRENT_USER, UninstallKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &Key, nullptr);
    if (Status == ERROR_SUCCESS) {
        const std::array<std::pair<const wchar_t*, std::wstring>, 5> Texts{{
            {L"DisplayName", L"프라나 엔진"},
            {L"DisplayIcon", Launcher.wstring()},
            {L"Publisher", L"Plana Engine"},
            {L"InstallLocation", InstallFolder.wstring()},
            {L"UninstallString", std::format(L"\"{}\" --uninstall", Launcher.wstring())},
        }};
        for (const auto& [Name, Text] : Texts) {
            if (Status == ERROR_SUCCESS) {
                Status = SetText(Key, Name, Text);
            }
        }
        const DWORD Yes = 1;
        for (const wchar_t* Name : {L"NoModify", L"NoRepair"}) {
            RegSetValueExW(Key, Name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&Yes), sizeof(Yes));
        }
        RegCloseKey(Key);
    }
    if (Status != ERROR_SUCCESS) {
        return core::Fail(
            core::ErrorCode::IoFailed,
            std::format("cannot register the installation (error {})", Status)
        );
    }
    for (const fs::path& Shortcut : ListShortcuts()) {
        if (const HRESULT Created = CreateShortcut(Shortcut, Launcher); FAILED(Created)) {
            return core::Fail(
                core::ErrorCode::IoFailed,
                std::format("cannot create a shortcut (error {:#x})", static_cast<u32>(Created))
            );
        }
    }
    return {};
}

void UnregisterInstall() {
    std::error_code Error;
    for (const fs::path& Shortcut : ListShortcuts()) {
        fs::remove(Shortcut, Error);
    }
    RegDeleteKeyW(HKEY_CURRENT_USER, UninstallKey);
}

void DeleteLauncherAfterExit(const fs::path& InstallFolder) {
    // A running program cannot delete its own file, so a hidden cmd does it a few seconds later. It takes the paths
    // from its environment: no character of a path is then read as part of the command.
    SetEnvironmentVariableW(L"PLANA_LAUNCHER_FILE", (InstallFolder / LauncherFileName).c_str());
    SetEnvironmentVariableW(L"PLANA_LAUNCHER_DATA", GetLauncherDataFolder().c_str());
    SetEnvironmentVariableW(L"PLANA_INSTALL_FOLDER", InstallFolder.c_str());
    std::wstring Command =
        L"cmd.exe /d /c ping -n 4 127.0.0.1 >nul & del /q \"%PLANA_LAUNCHER_FILE%\" \"%PLANA_LAUNCHER_FILE%.old\" & "
        L"rmdir /s /q \"%PLANA_LAUNCHER_DATA%\" & rmdir \"%PLANA_INSTALL_FOLDER%\"";
    const std::wstring System = GetKnownFolder(FOLDERID_System).wstring();
    STARTUPINFOW Startup{};
    Startup.cb = sizeof(Startup);
    PROCESS_INFORMATION Started{};
    if (CreateProcessW(
            (System + L"\\cmd.exe").c_str(),
            Command.data(),
            nullptr,
            nullptr,
            FALSE,
            CREATE_NO_WINDOW,
            nullptr,
            System.c_str(),
            &Startup,
            &Started
        ) != FALSE) {
        CloseHandle(Started.hThread);
        CloseHandle(Started.hProcess);
    }
}

std::optional<fs::path> AskForFolder(HWND Owner, const fs::path& Start) {
    ComPtr<IFileOpenDialog> Dialog;
    if (FAILED(CoCreateInstance(
            CLSID_FileOpenDialog,
            nullptr,
            CLSCTX_INPROC_SERVER,
            IID_IFileOpenDialog,
            reinterpret_cast<void**>(Dialog.GetAddressOf())
        ))) {
        return std::nullopt;
    }
    Dialog->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    ComPtr<IShellItem> StartItem;
    if (SUCCEEDED(SHCreateItemFromParsingName(
            Start.c_str(),
            nullptr,
            IID_IShellItem,
            reinterpret_cast<void**>(StartItem.GetAddressOf())
        ))) {
        Dialog->SetFolder(StartItem.Get());
    }
    ComPtr<IShellItem> Chosen;
    PWSTR Text = nullptr;
    if (FAILED(Dialog->Show(Owner)) || FAILED(Dialog->GetResult(&Chosen)) ||
        FAILED(Chosen->GetDisplayName(SIGDN_FILESYSPATH, &Text))) {
        return std::nullopt;
    }
    fs::path Folder(Text);
    CoTaskMemFree(Text);
    return Folder;
}

GraphicsAdapter FindGraphicsAdapter() {
    ComPtr<IDXGIFactory1> Factory;
    ComPtr<IDXGIAdapter1> Adapter;
    DXGI_ADAPTER_DESC1 Description{};
    if (SUCCEEDED(CreateDXGIFactory1(IID_IDXGIFactory1, reinterpret_cast<void**>(Factory.GetAddressOf()))) &&
        SUCCEEDED(Factory->EnumAdapters1(0, &Adapter))) {
        Adapter->GetDesc1(&Description);
    }
    GraphicsAdapter Found{.Name = ToUtf8(Description.Description), .DriverPage = L"ms-settings:windowsupdate"};
    switch (Description.VendorId) {
        case 0x10DE:
            Found.DriverPage = L"https://www.nvidia.com/ko-kr/drivers/";
            break;
        case 0x1002:
            Found.DriverPage = L"https://www.amd.com/en/support/download/drivers.html";
            break;
        case 0x8086:
            Found.DriverPage = L"https://www.intel.com/content/www/us/en/support/detect.html";
            break;
        default:
            break;
    }
    return Found;
}

u64 GetFreeBytes(const fs::path& Folder) {
    // The folder does not have to exist yet; its drive does.
    std::error_code Error;
    const fs::space_info Space = fs::space(Folder.root_path(), Error);
    return Error ? 0U : Space.available;
}

void OpenInShell(const fs::path& FolderOrAddress) {
    ShellExecuteW(nullptr, L"open", FolderOrAddress.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

}  // namespace plana::launcher

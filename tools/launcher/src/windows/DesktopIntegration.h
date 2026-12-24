#pragma once

#include <Windows.h>

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::launcher {

inline constexpr const wchar_t* LauncherFileName = L"PlanaLauncher.exe";

// %LOCALAPPDATA%\Programs\PlanaEngine: a folder the user can write to, so nothing asks for administrator rights.
[[nodiscard]] std::filesystem::path GetDefaultInstallFolder();
[[nodiscard]] std::filesystem::path GetLauncherDataFolder();

// The folder of the engine installed for this user, from the entry in Windows' list of installed apps.
[[nodiscard]] std::optional<std::filesystem::path> FindInstallFolder();
// Adds the shortcuts and the entry in Windows' list of installed apps, whose Uninstall runs the launcher.
[[nodiscard]] core::Result<void> RegisterInstall(const std::filesystem::path& InstallFolder);
void UnregisterInstall();

// Deletes the launcher and its data once this process has ended. The install folder goes too when it is empty.
void DeleteLauncherAfterExit(const std::filesystem::path& InstallFolder);

[[nodiscard]] std::optional<std::filesystem::path> AskForFolder(HWND Owner, const std::filesystem::path& Start);
struct GraphicsAdapter {
    std::string Name;
    // Where its maker hands out drivers, or Windows Update for makers without such a page.
    const wchar_t* DriverPage = nullptr;
};
// The adapter Windows draws the desktop with. Known without any Vulkan driver.
[[nodiscard]] GraphicsAdapter FindGraphicsAdapter();

[[nodiscard]] u64 GetFreeBytes(const std::filesystem::path& Folder);
void OpenInShell(const std::filesystem::path& FolderOrAddress);

}  // namespace plana::launcher

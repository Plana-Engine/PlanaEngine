#pragma once

#include <map>
#include <optional>
#include <string>

#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/Process.h"

namespace plana::runtime {
class Runtime;
struct RuntimeConfig;
}  // namespace plana::runtime

namespace plana::editor {

class EditorShell;

// A second Editor with only this file open: this Editor's content folders, but its own agent port and window.
[[nodiscard]] platform::ProcessLaunchOptions BuildFileWindowLaunch(
    const runtime::RuntimeConfig& Config,
    const std::string& Path,
    std::string ExecutablePath
);

// Prefabs and particle effects open by themselves, each in one Editor window at a time across every Editor on this
// computer.
[[nodiscard]] bool IsOpenInAWindow(const runtime::Runtime& Engine, std::string_view FilePath);

class FileWindows {
public:
    explicit FileWindows(const EditorShell& InShell)
        : Shell(InShell) {}

    [[nodiscard]] core::Result<void> Open(
        const runtime::Runtime& Engine,
        const std::string& Path,
        const std::string& ExecutablePath,
        f64 NowSec
    );
    // Fails when a window it started did not load its file, or when the file this window loaded is open in another.
    [[nodiscard]] core::Result<void> Update(runtime::Runtime& Engine, f64 NowSec);

private:
    // Names this window after the file it has loaded and marks a prefab or an effect as open, while it stays loaded.
    // One that another window has open is closed here, which the error says.
    [[nodiscard]] core::Result<void> ShowLoadedFile(runtime::Runtime& Engine);

    const EditorShell& Shell;
    std::string ShownPath;
    bool ShownUnsaved = false;
    std::optional<platform::ExclusiveFileLock> LoadedMark;
    // The windows this one started that have not loaded their file yet.
    std::map<std::string, f64, std::less<>> StartedAtSec;
    f64 NextLookSec = 0.0;
};

}  // namespace plana::editor

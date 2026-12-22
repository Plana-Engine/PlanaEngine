#pragma once

#include <map>
#include <optional>
#include <string>

#include "plana/core/AssetPath.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/Process.h"

namespace plana::runtime {
class Runtime;
struct RuntimeConfig;
}  // namespace plana::runtime

namespace plana::editor {

// A second Editor with only this prefab open: this Editor's content folders, but its own agent port and window.
[[nodiscard]] platform::ProcessLaunchRequest BuildPrefabWindowLaunch(
    const runtime::RuntimeConfig& Config,
    const core::PrefabPath& Prefab,
    std::string ExecutablePath
);

// Prefabs open by themselves, each in one Editor window at a time across every Editor on this computer.
class PrefabWindows {
public:
    [[nodiscard]] core::Result<void> Open(
        const runtime::Runtime& Engine,
        const core::PrefabPath& Prefab,
        const std::string& ExecutablePath,
        f64 NowSec
    );
    // Names this window after the file it has loaded and marks that prefab as open, while it stays loaded.
    void ShowLoadedFile(runtime::Runtime& Engine);

private:
    std::string ShownPath;
    std::optional<platform::ExclusiveFileLock> LoadedMark;
    std::map<std::string, f64, std::less<>> StartedAtSec;
};

}  // namespace plana::editor

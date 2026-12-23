#include "PrefabWindow.h"

#include <filesystem>
#include <format>
#include <string_view>
#include <utility>

#include "plana/core/Log.h"
#include "plana/core/Uuid.h"
#include "plana/editor/SceneHandoff.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/Platform.h"
#include "plana/runtime/Runtime.h"

namespace plana::editor {

namespace {

// Longer than a new Editor takes to load its prefab and mark it as open.
constexpr f64 StartingWindowSec = 15.0;

[[nodiscard]] core::Result<platform::ExclusiveFileLock> MarkAsOpen(
    const runtime::Runtime& Engine,
    std::string_view PrefabPath
) {
    std::error_code Error;
    const std::filesystem::path Folder = std::filesystem::temp_directory_path(Error) / "plana_open_prefabs";
    const std::string Physical = Engine.GetVfs().ResolveReadPath(PrefabPath);
    return platform::ExclusiveFileLock::TryAcquire(Folder / std::format("{:016x}.lock", core::HashString64(Physical)));
}

}  // namespace

platform::ProcessLaunchRequest BuildPrefabWindowLaunch(
    const runtime::RuntimeConfig& Config,
    const core::PrefabPath& Prefab,
    std::string ExecutablePath
) {
    runtime::RuntimeConfig WindowConfig = Config;
    WindowConfig.AgentIpcPort = 0;
    WindowConfig.InstanceName.clear();
    WindowConfig.Window.Maximized = false;
    platform::ProcessLaunchRequest Launch{
        .ExecutablePath = std::move(ExecutablePath),
        .Arguments = BuildSceneHandoffArguments(WindowConfig, Prefab.GetPath()),
    };
    if (!Config.GameContentRootDirectory.empty()) {
        Launch.Arguments.insert(Launch.Arguments.end(), {"--game-content-root", Config.GameContentRootDirectory});
    }
    Launch.Arguments.insert(Launch.Arguments.end(), {"--width", "1440", "--height", "900"});
    return Launch;
}

core::Result<void> PrefabWindows::Open(
    const runtime::Runtime& Engine,
    const core::PrefabPath& Prefab,
    const std::string& ExecutablePath,
    f64 NowSec
) {
    const std::string& Path = Prefab.GetPath();
    const auto Started = StartedAtSec.find(Path);
    if (Started != StartedAtSec.end() && NowSec - Started->second < StartingWindowSec) {
        return core::Fail(core::ErrorCode::Refused, std::format("'{}' is already opening in its own window", Path));
    }
    if (const auto Free = MarkAsOpen(Engine, Path); !Free && Free.error().Code == core::ErrorCode::Refused) {
        return core::Fail(core::ErrorCode::Refused, std::format("'{}' is already open in another window", Path));
    }
    if (core::Result<void> Launched =
            platform::LaunchDetachedProcess(BuildPrefabWindowLaunch(Engine.GetConfig(), Prefab, ExecutablePath));
        !Launched) {
        return Launched;
    }
    StartedAtSec.insert_or_assign(Path, NowSec);
    return {};
}

void PrefabWindows::ShowLoadedFile(runtime::Runtime& Engine) {
    const std::string& Path = Engine.GetLoadedScenePath();
    if (Path == ShownPath) {
        return;
    }
    ShownPath = Path;
    LoadedMark.reset();
    const std::string_view Name = std::string_view(Path).substr(Path.find_last_of('/') + 1u);
    Engine.GetPlatform().SetWindowTitle(
        Name.empty() ? std::string("Plana Editor") : std::format("{} - Plana Editor", Name)
    );
    if (!Engine.FindOpenPrefabRoot().IsValid()) {
        return;
    }
    core::Result<platform::ExclusiveFileLock> Mark = MarkAsOpen(Engine, Path);
    if (Mark) {
        LoadedMark.emplace(*std::move(Mark));
    } else {
        PLANA_LOG_WARN("Prefab '{}' is not marked as open here: {}", Path, Mark.error().Message);
    }
}

}  // namespace plana::editor

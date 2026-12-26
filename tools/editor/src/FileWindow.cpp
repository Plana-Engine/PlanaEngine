#include "FileWindow.h"

#include <filesystem>
#include <format>
#include <string_view>
#include <utility>

#include "EditorShell.h"
#include "EntityRows.h"
#include "plana/agent/UnsavedWork.h"
#include "plana/core/Log.h"
#include "plana/core/Uuid.h"
#include "plana/editor/SceneHandoff.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/Platform.h"
#include "plana/runtime/Runtime.h"

namespace plana::editor {

namespace {

// Longer than a new Editor takes to load its file and mark it as open.
constexpr f64 StartingWindowSec = 15.0;

[[nodiscard]] core::Result<platform::ExclusiveFileLock> MarkAsOpen(
    const runtime::Runtime& Engine,
    std::string_view FilePath
) {
    std::error_code Error;
    const std::filesystem::path Folder = std::filesystem::temp_directory_path(Error) / "plana_open_files";
    const std::string Physical = Engine.GetVfs().LooseFilePath(FilePath);
    return platform::ExclusiveFileLock::TryAcquire(Folder / std::format("{:016x}.lock", core::HashString64(Physical)));
}

}  // namespace

platform::ProcessLaunchRequest BuildFileWindowLaunch(
    const runtime::RuntimeConfig& Config,
    const std::string& Path,
    std::string ExecutablePath
) {
    runtime::RuntimeConfig WindowConfig = Config;
    WindowConfig.AgentIpcPort = 0;
    WindowConfig.InstanceName.clear();
    WindowConfig.Window.Maximized = false;
    platform::ProcessLaunchRequest Launch{
        .ExecutablePath = std::move(ExecutablePath),
        .Arguments = BuildSceneHandoffArguments(WindowConfig, Path),
    };
    if (!Config.GameContentRootDirectory.empty()) {
        Launch.Arguments.insert(Launch.Arguments.end(), {"--game-content-root", Config.GameContentRootDirectory});
    }
    Launch.Arguments.insert(Launch.Arguments.end(), {"--width", "1440", "--height", "900"});
    return Launch;
}

bool IsOpenInAWindow(const runtime::Runtime& Engine, std::string_view FilePath) {
    const core::Result<platform::ExclusiveFileLock> Free = MarkAsOpen(Engine, FilePath);
    return !Free && Free.error().Code == core::ErrorCode::Refused;
}

core::Result<void> FileWindows::Open(
    const runtime::Runtime& Engine,
    const std::string& Path,
    const std::string& ExecutablePath,
    f64 NowSec
) {
    const auto Started = StartedAtSec.find(Path);
    if (Started != StartedAtSec.end() && NowSec - Started->second < StartingWindowSec) {
        return core::Fail(
            core::ErrorCode::Refused,
            Shell.Translate("editor.content.opening_already", {{"path", Path}})
        );
    }
    if (IsOpenInAWindow(Engine, Path)) {
        return core::Fail(core::ErrorCode::Refused, Shell.Translate("editor.content.open_already", {{"path", Path}}));
    }
    if (core::Result<void> Launched =
            platform::LaunchProcess(BuildFileWindowLaunch(Engine.GetConfig(), Path, ExecutablePath));
        !Launched) {
        return Launched;
    }
    StartedAtSec.insert_or_assign(Path, NowSec);
    return {};
}

core::Result<void> FileWindows::ShowLoadedFile(runtime::Runtime& Engine) {
    const std::string& Path = Engine.GetLoadedScenePath();
    const bool Unsaved = !agent::FindUnsavedWork(Engine, agent::WorkLostBy::OpeningAnotherScene).IsEmpty();
    if (Path == ShownPath && Unsaved == ShownUnsaved) {
        return {};
    }
    const bool NewFile = Path != ShownPath;
    ShownPath = Path;
    ShownUnsaved = Unsaved;
    const std::string Name(std::string_view(Path).substr(Path.find_last_of('/') + 1u));
    const std::string Shown = Name.empty() ? Shell.Translate("editor.outliner.no_scene") : Name;
    Engine.GetPlatform().SetWindowTitle(std::format("{}{} - Plana Editor", Shown, Unsaved ? UnsavedMark : ""));
    if (!NewFile) {
        return {};
    }
    LoadedMark.reset();
    if (!Engine.IsPreviewStageShown()) {
        return {};
    }
    core::Result<platform::ExclusiveFileLock> Mark = MarkAsOpen(Engine, Path);
    if (Mark) {
        LoadedMark.emplace(*std::move(Mark));
    } else if (Mark.error().Code == core::ErrorCode::Refused) {
        core::Result<void> OpenElsewhere =
            core::Fail(core::ErrorCode::Refused, Shell.Translate("editor.content.open_already", {{"path", Path}}));
        Engine.ClearWorldScene({});
        return OpenElsewhere;
    } else {
        PLANA_LOG_WARN("'{}' is not marked as open here: {}", Path, Mark.error().Message);
    }
    return {};
}

}  // namespace plana::editor

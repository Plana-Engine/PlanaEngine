#include "FileWindow.h"

#include <filesystem>
#include <format>
#include <string_view>
#include <utility>

#include "EditorShell.h"
#include "EntityRows.h"
#include "ThumbnailCache.h"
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
constexpr f64 LookIntervalSec = 0.25;

// Files every Editor on this computer finds for the same content file.
struct WindowNotes {
    // Held by the window that has the file open.
    std::filesystem::path Lock;
    // Left by that window once it has loaded the file.
    std::filesystem::path Loaded;
    // Asks that window to come to the front.
    std::filesystem::path Raise;
};

[[nodiscard]] WindowNotes FindWindowNotes(const runtime::Runtime& Engine, std::string_view FilePath) {
    std::error_code Error;
    const std::filesystem::path Folder = std::filesystem::temp_directory_path(Error) / "plana_open_files";
    const std::string Name = std::format("{:016x}", core::HashString64(Engine.GetVfs().LooseFilePath(FilePath)));
    return {
        .Lock = Folder / (Name + ".lock"),
        .Loaded = Folder / (Name + ".loaded"),
        .Raise = Folder / (Name + ".raise"),
    };
}

[[nodiscard]] core::Result<platform::ExclusiveFileLock> MarkAsOpen(
    const runtime::Runtime& Engine,
    std::string_view FilePath
) {
    return platform::ExclusiveFileLock::TryAcquire(FindWindowNotes(Engine, FilePath).Lock);
}

void LeaveNote(const std::filesystem::path& Note) {
    if (const core::Result<void> Written = platform::WriteFileAtomic(Note, {}); !Written) {
        PLANA_LOG_WARN("{}", Written.error().Message);
    }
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
    const WindowNotes Notes = FindWindowNotes(Engine, Path);
    std::error_code Error;
    if (StartedAtSec.contains(Path) && !std::filesystem::exists(Notes.Loaded, Error)) {
        return core::Fail(
            core::ErrorCode::Refused,
            Shell.Translate("editor.content.opening_already", {{"path", Path}})
        );
    }
    if (IsOpenInAWindow(Engine, Path)) {
        LeaveNote(Notes.Raise);
        return core::Fail(
            core::ErrorCode::Refused,
            Shell.Translate("editor.content.shown_already", {{"name", DescribeFileName(Path)}})
        );
    }
    std::filesystem::remove(Notes.Loaded, Error);
    if (core::Result<void> Launched =
            platform::LaunchProcess(BuildFileWindowLaunch(Engine.GetConfig(), Path, ExecutablePath));
        !Launched) {
        return Launched;
    }
    StartedAtSec.insert_or_assign(Path, NowSec);
    return {};
}

core::Result<void> FileWindows::Update(runtime::Runtime& Engine, f64 NowSec) {
    core::Result<void> Shown = ShowLoadedFile(Engine);
    if (NowSec < NextLookSec) {
        return Shown;
    }
    NextLookSec = NowSec + LookIntervalSec;
    std::error_code Error;
    if (LoadedMark.has_value() && std::filesystem::remove(FindWindowNotes(Engine, ShownPath).Raise, Error)) {
        Engine.GetPlatform().RaiseWindow();
    }
    for (auto Started = StartedAtSec.begin(); Started != StartedAtSec.end();) {
        const auto& [Path, AtSec] = *Started;
        const bool Loaded = std::filesystem::exists(FindWindowNotes(Engine, Path).Loaded, Error);
        if (!Loaded && NowSec - AtSec < StartingWindowSec) {
            ++Started;
            continue;
        }
        if (!Loaded) {
            Shown = core::Fail(
                core::ErrorCode::IoFailed,
                Shell.Translate("editor.content.not_opened", {{"name", DescribeFileName(Path)}})
            );
        }
        Started = StartedAtSec.erase(Started);
    }
    return Shown;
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
        const WindowNotes Notes = FindWindowNotes(Engine, Path);
        std::error_code Error;
        std::filesystem::remove(Notes.Raise, Error);
        LeaveNote(Notes.Loaded);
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

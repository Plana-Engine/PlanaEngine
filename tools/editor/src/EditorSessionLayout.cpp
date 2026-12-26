#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "EditorLayout.h"
#include "EditorSessionState.h"
#include "plana/core/Log.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/Platform.h"

namespace plana::editor {

namespace {

// Below this the dialogs do not fit.
constexpr u32 SmallestWindowWidth = 800;
constexpr u32 SmallestWindowHeight = 600;

}  // namespace

std::filesystem::path EditorSession::ImplState::GetLayoutFile() const {
    return Config.PreferencesFile.empty()
        ? std::filesystem::path()
        : platform::Utf8ToPath(Config.PreferencesFile).replace_filename("editor_layout.json");
}

void EditorSession::ImplState::RestoreLayout() {
    if (const std::filesystem::path File = GetLayoutFile(); !File.empty()) {
        Layout = ReadEditorLayout(File);
    }
    Editor.Shell.RestoreLayout(Layout);
    Details.GetSections().Flipped = Layout.FlippedSections;

    platform::Platform& Window = Editor.RuntimePtr->GetPlatform();
    Window.SetSmallestWindowSize(SmallestWindowWidth, SmallestWindowHeight);
    // A prefab or particle window opens beside the main one, at its own size.
    const bool FileWindow = Editor.RuntimePtr->IsPreviewStageShown();
    if (const auto Placement = FileWindow || !Layout.Window.has_value() ? Window.GetWindowPlacement() : Layout.Window;
        Placement.has_value()) {
        Window.SetWindowPlacement(*Placement);
    }
}

void EditorSession::ImplState::RememberLayout() {
    const std::filesystem::path File = GetLayoutFile();
    if (File.empty()) {
        return;
    }
    EditorLayout Now = Layout;
    Editor.Shell.SaveLayout(Now);
    Now.EngineContentShown = ContentBrowser->IsEngineContentShown();
    Now.FlippedSections = Details.GetSections().Flipped;
    const std::string& Scene = Editor.RuntimePtr->GetLoadedScenePath();
    if (!Editor.RuntimePtr->IsPreviewStageShown()) {
        if (const auto Placement = Editor.RuntimePtr->GetPlatform().GetWindowPlacement(); Placement.has_value()) {
            Now.Window = Placement;
        }
    }
    const auto AddShownScene = [&] {
        if (!Editor.RuntimePtr->IsPreviewStageShown() && IsLoadableScenePath(Scene)) {
            Now.AddRecentScene(GetActiveGameName(), Scene);
        }
    };
    AddShownScene();
    if (Now == Layout) {
        return;
    }
    // Other Editors write the scenes of their games here too.
    Now.RecentScenes = ReadEditorLayout(File).RecentScenes;
    AddShownScene();
    if (const core::Result<void> Saved = WriteEditorLayout(File, Now); !Saved) {
        PLANA_LOG_WARN("Editor layout is not saved: {}", Saved.error().Message);
    }
    Layout = std::move(Now);
}

std::vector<std::string> EditorSession::ImplState::ListRecentScenes() const {
    const auto Opened = Layout.RecentScenes.find(GetActiveGameName());
    if (Opened == Layout.RecentScenes.end()) {
        return {};
    }
    std::vector<std::string> Scenes = Opened->second;
    std::erase(Scenes, Editor.RuntimePtr->GetLoadedScenePath());
    return Scenes;
}

}  // namespace plana::editor

#include <algorithm>
#include <format>
#include <optional>
#include <string_view>

#include "EditorSessionState.h"
#include "FocusSelection.h"
#include "ViewMenu.h"
#include "plana/world/SceneEditSet.h"

namespace plana::editor {

void EditorSession::ImplState::StopPlay() {
    ViewportFocused = false;
    if (CurrentPlayState() == EditorPlayState::Editing) {
        return;
    }
    if (!RuntimePtr->GetSceneEdits().IsEmpty()) {
        OpenDialog(EditorDialog::Stop);
        return;
    }
    ReopenSceneStopped();
}

void EditorSession::ImplState::ReopenSceneStopped() {
    const std::string Path = RuntimePtr->GetLoadedScenePath();
    if (!Path.empty()) {
        (void)LoadSceneAndResetSelection(Path);
    }
    RuntimePtr->SetSimulationPaused(true);
    PlayedSinceOpen = false;
    if (Path.empty()) {
        StatusBanner = "Stopped (this scene has no file to reopen)";
    }
}

void EditorSession::ImplState::ChangePlaySpeed(bool Faster) {
    const f64 Current = RuntimePtr->GetPlaySpeed();
    f64 Next = Current;
    if (Faster) {
        const auto Found = std::ranges::find_if(PlaySpeedSteps, [Current](f64 Step) {
            return Step > Current + 1.0e-6;
        });
        Next = (Found != PlaySpeedSteps.end()) ? *Found : PlaySpeedSteps.back();
    } else {
        const auto Found = std::ranges::find_if(PlaySpeedSteps.rbegin(), PlaySpeedSteps.rend(), [Current](f64 Step) {
            return Step < Current - 1.0e-6;
        });
        Next = (Found != PlaySpeedSteps.rend()) ? *Found : PlaySpeedSteps.front();
    }
    RuntimePtr->SetPlaySpeed(Next);
}

void EditorSession::ImplState::PauseIfEditorStart() {
    if (Config.StartPaused) {
        RuntimePtr->SetSimulationPaused(true);
        PlayedSinceOpen = false;
    }
}

EditorPlayState EditorSession::ImplState::CurrentPlayState() const {
    if (!RuntimePtr->IsSimulationPaused()) {
        return EditorPlayState::Playing;
    }
    return PlayedSinceOpen ? EditorPlayState::Paused : EditorPlayState::Editing;
}

void EditorSession::ImplState::StepOneTick() {
    if (!RuntimePtr->IsSimulationPaused()) {
        RuntimePtr->SetSimulationPaused(true);
        return;
    }
    RuntimePtr->RequestSimulationStep(1);
    PlayedSinceOpen = true;
}

void EditorSession::ImplState::RunCommand(ShortcutCommand Command) {
    switch (Command) {
        case ShortcutCommand::ShowShortcuts:
            ShowShortcuts = !ShowShortcuts;
            return;
        case ShortcutCommand::SaveScene:
            (void)SaveSceneAndModifiedTuning();
            return;
        case ShortcutCommand::TogglePause:
            RuntimePtr->SetSimulationPaused(!RuntimePtr->IsSimulationPaused());
            PlayedSinceOpen = true;
            return;
        case ShortcutCommand::StopPlay:
            StopPlay();
            return;
        case ShortcutCommand::ReloadAll:
            RuntimePtr->RequestFullReload();
            StatusBanner = "Reloading every watched file";
            return;
        case ShortcutCommand::StepOneTick:
            StepOneTick();
            return;
        case ShortcutCommand::CycleVisualization:
            CycleVisualizationMode(*RuntimePtr);
            return;
        case ShortcutCommand::ToggleDebugDraw:
            ToggleDebugDrawing(*RuntimePtr, HiddenDebugDraw);
            return;
        case ShortcutCommand::FocusSelection:
            FocusSelection();
            return;
        case ShortcutCommand::StepBackOneTick:
        case ShortcutCommand::RenameSelected:
        case ShortcutCommand::DuplicateSelected:
        case ShortcutCommand::DeleteSelected:
            return;
        case ShortcutCommand::Undo:
            TakeBackEdit("edit_undo", "Undo");
            return;
        case ShortcutCommand::Redo:
            TakeBackEdit("edit_redo", "Redo");
            return;
        case ShortcutCommand::PlaySlower:
            ChangePlaySpeed(false);
            return;
        case ShortcutCommand::PlayFaster:
            ChangePlaySpeed(true);
            return;
        case ShortcutCommand::NewAiChat:
            if (ChatPanel != nullptr) {
                SetImmersive(false);
                Shell.SelectPage("page_ai_chat");
                ViewportFocused = false;
                ChatPanel->StartNewChatAndFocus();
            }
            return;
        case ShortcutCommand::ReleaseViewportFocus:
            ViewportFocused = false;
            return;
        case ShortcutCommand::ToggleImmersive:
            SetImmersive(!Immersive);
            return;
    }
}

void EditorSession::ImplState::TakeBackEdit(std::string_view CommandName, std::string_view Label) {
    const core::Result<core::Json> Done =
        Commands->Invoke(CommandName, core::Json::MakeObject(), agent::EditSource::Human());
    if (!Done) {
        StatusBanner = std::format("{}: {}", Label, Done.error().Message);
        return;
    }
    StatusBanner = std::format("{}: {}", Label, Done->StringOr("summary"));
    for (const core::Json& Problem : (*Done)["problems"].Elements()) {
        StatusBanner += std::format("; {}", *Problem.AsString());
    }
}

void EditorSession::ImplState::FocusSelection() {
    // While playing, F belongs to the game (and the game camera draws the view).
    if (!RuntimePtr->GetViewerCameraInfo().Enabled) {
        return;
    }
    if (!RuntimePtr->GetWorld().IsAlive(SelectedEntity)) {
        StatusBanner = "Focus: select an entity in Scene Hierarchy first";
        return;
    }
    const std::optional<EntityBounds> Bounds = MeasureEntityBounds(*RuntimePtr, SelectedEntity);
    if (!Bounds.has_value()) {
        StatusBanner = "Focus: the selected entity has no position";
        return;
    }
    RuntimePtr->FocusViewerCamera(Bounds->Center, Bounds->RadiusM);
}

void EditorSession::ImplState::SetImmersive(bool On) {
    if (On == Immersive) {
        return;
    }
    platform::Platform& Window = RuntimePtr->GetPlatform();
    if (On) {
        WindowFullScreenBeforeImmersive = Window.IsWindowFullScreen();
        (void)Window.SetWindowFullScreen(true);
    } else {
        (void)Window.SetWindowFullScreen(WindowFullScreenBeforeImmersive);
    }
    Immersive = On;
}

}  // namespace plana::editor

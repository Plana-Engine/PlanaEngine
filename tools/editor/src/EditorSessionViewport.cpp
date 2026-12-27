#include <algorithm>
#include <optional>
#include <string_view>
#include <vector>

#include "EditorSessionState.h"
#include "plana/render/Renderer.h"
#include "plana/world/ActiveCamera.h"

namespace plana::editor {

namespace {

// The shell node of the window; empty for none.
std::string_view WindowNode(EditorWindow Window) {
    switch (Window) {
        case EditorWindow::None:
            return {};
        case EditorWindow::Preferences:
            return "preferences_window";
        case EditorWindow::ProjectSettings:
            return "project_settings_window";
        case EditorWindow::Help:
            return "help_window";
    }
    return {};
}

}  // namespace

void EditorSession::ImplState::DropFileOnViewport(const std::string& Path) {
    const std::optional<core::Vec2> Pointer = Editor.Shell.TryGetPointer();
    const bool IsFile = Path.contains("://");
    if (!IsFile || !Pointer.has_value() || !IsPointerOnViewport() || !ViewportRect.has_value() ||
        ViewportRect->SizePixels.x <= 0.0f || ViewportRect->SizePixels.y <= 0.0f) {
        return;
    }
    const core::Vec2 Uv = (*Pointer - ViewportRect->MinPixels) / ViewportRect->SizePixels;
    PlaceFile(Path, FindPlace((Uv.x * 2.0f) - 1.0f, 1.0f - (Uv.y * 2.0f)));
}

void EditorSession::ImplState::PlaceFile(const std::string& Path, const std::optional<core::WorldPosition64>& Place) {
    if (!Place.has_value()) {
        return;
    }
    if (const std::optional<core::Uuid> Spawned = ContentBrowser->SpawnAt(Path, *Place)) {
        Editor.Selection.Set(Editor.RuntimePtr->GetWorld().FindEntityByUuid(*Spawned));
        // The next key edits what was dropped, not the file it came from.
        ContentBrowser->ForgetPick();
    }
    Editor.ShowStatus(ContentBrowser->GetStatus());
}

void EditorSession::ImplState::PlaceViewport() {
    const std::optional<ui::UiNodeRect> Image = Editor.Shell.FindNode(Immersive ? "immersive_image" : "viewport_image");
    if (!Image.has_value()) {
        ViewportRect.reset();
        ViewportFocused = false;
        Editor.RuntimePtr->SetGameViewArea(std::nullopt);
    } else {
        ViewportRect = Image;
        const core::Vec2 TargetPixels = Editor.RuntimePtr->GetDisplaySizePixels();
        Editor.RuntimePtr->SetGameViewArea(
            runtime::GameViewArea{.Min = Image->MinPixels / TargetPixels, .Size = Image->SizePixels / TargetPixels}
        );
        if (render::Renderer* const Renderer = Editor.RuntimePtr->TryGetRenderer(); Renderer != nullptr) {
            const u32 Width = static_cast<u32>(std::max(64.0f, Image->SizePixels.x));
            const u32 Height = static_cast<u32>(std::max(64.0f, Image->SizePixels.y));
            Renderer->SetViewportSize(Width, Height);
            Editor.Shell.SetTexture(
                "viewport"_id,
                ui::UiImageInfo{
                    .BindlessTextureIndex = Renderer->GetViewportBindlessTextureIndex(),
                    .SizePixels = Image->SizePixels,
                }
            );
        }
    }
}

void EditorSession::ImplState::UpdateViewportHint() {
    EditorShellResource& State = Editor.Shell.GetResource();
    const EditorPlayState Play = CurrentPlayState();
    const bool PicksEntity = EntityLinks.IsWaitingForClick();
    if (PicksEntity) {
        State.ViewportHint = "editor.viewport.pick_entity";
    } else if (
        Play == EditorPlayState::Playing &&
        world::ChooseActiveCamera(Editor.RuntimePtr->GetWorld()).Entity == world::EntityId{}
    ) {
        State.ViewportHint = "editor.viewport.no_camera";
    } else if (!IsViewerCameraUsed() && Play == EditorPlayState::Playing) {
        State.ViewportHint = ViewportFocused ? "editor.viewport.game_focused" : "editor.viewport.game";
    } else if (IsSequenceCameraUsed()) {
        State.ViewportHint = "editor.viewport.sequence";
    } else if (!IsViewerCameraUsed()) {
        State.ViewportHint = "editor.viewport.paused";
    } else {
        State.ViewportHint = ViewportFocused ? "editor.viewport.viewer_focused" : "editor.viewport.viewer";
    }
    State.ViewportHintStyle = ViewportFocused || PicksEntity ? "editor_body" : "editor_muted";
    switch (Play) {
        case EditorPlayState::Playing:
            State.ViewportFrame = "editor_view_playing";
            break;
        case EditorPlayState::Paused:
            State.ViewportFrame = "editor_view_paused";
            break;
        case EditorPlayState::Editing:
            State.ViewportFrame = ViewportFocused ? "editor_view_focused" : "editor_view_editing";
            break;
    }
    State.HelpKeys = Editor.DescribeKey(ShortcutCommand::ShowHelp);
    State.PauseKeys = Editor.Preferences.Keys.DescribeInGame(
        ShortcutCommand::TogglePause,
        Editor.Translate("editor.shortcut.no_key")
    );
    State.ReleaseKeys = Editor.DescribeKey(ShortcutCommand::ReleaseViewportFocus);
    State.ImmersiveKeys = Editor.DescribeKey(ShortcutCommand::ToggleImmersive);
}

bool EditorSession::ImplState::IsPointerOnViewport() const {
    if (Immersive) {
        return true;
    }
    if (MenuOpen || Dialog.IsOpen()) {
        return false;
    }
    return Editor.Shell.IsPointerOn("viewport_image") && !IsPointerOnWindow();
}

bool EditorSession::ImplState::IsPointerOnWindow() const {
    return Editor.Shell.IsPointerOn(WindowNode(Editor.OpenWindow));
}

// The empty parts of a window move it, so that it need not cover what is worked on.
void EditorSession::ImplState::MoveOpenWindow() {
    EditorShellResource& State = Editor.Shell.GetResource();
    const std::optional<core::Vec2> Pointer = Editor.Shell.TryGetPointer();
    if (Editor.OpenWindow == EditorWindow::None || !Pointer.has_value() ||
        !Editor.Shell.IsHeld(WindowNode(Editor.OpenWindow))) {
        WindowGrab.reset();
    } else {
        const core::Vec2 Units = *Pointer / Editor.Shell.GetScale();
        WindowGrab = WindowGrab.value_or(Units - WindowOffset);
        WindowOffset = Units - *WindowGrab;
    }
    State.WindowLeft = std::format("{:.0f}px", WindowOffset.x);
    State.WindowTop = std::format("{:.0f}px", WindowOffset.y);
}

void EditorSession::ImplState::UpdateViewportFocus(const platform::InputFrame& Input) {
    const bool Clicked = Input.WasKeyPressed(platform::KeyCode::MouseLeft) ||
        Input.WasKeyPressed(platform::KeyCode::MouseRight) || Input.WasKeyPressed(platform::KeyCode::MouseMiddle);
    if (Clicked && IsPointerOnViewport()) {
        std::vector<ui::UiRequestedAction> Typed = Editor.Shell.FinishTyping();
        PendingShellActions.insert(PendingShellActions.end(), Typed.begin(), Typed.end());
        ViewportFocused = true;
        return;
    }
    if (Clicked && !Editor.RuntimePtr->GetPlatform().IsMouseLocked()) {
        ViewportFocused = false;
    }
    if (!Editor.RuntimePtr->GetPlatform().HasWindowFocus() || IsTyping()) {
        ViewportFocused = false;
    }
}

std::optional<core::WorldPosition64> EditorSession::ImplState::FindOrbitPivot() const {
    if (const std::optional<runtime::EntityBounds> Selected = MeasureSelectedBounds()) {
        return core::WorldPosition64(Selected->GetCenter());
    }
    return FindViewportPoint(*Editor.RuntimePtr, 0.0f, 0.0f);
}

// The mouse moves the viewer camera as in Unreal's viewport; the runtime flies it while the right button is held.
void EditorSession::ImplState::UpdateViewportCamera(const platform::InputFrame& Input) {
    using platform::KeyCode;
    const bool CanMove = IsViewerCameraUsed();
    if (!CanMove || !Input.IsKeyDown(KeyCode::MouseLeft)) {
        OrbitPivot.reset();
    }
    PanningCamera = PanningCamera && CanMove && Input.IsKeyDown(KeyCode::MouseMiddle);
    if (!CanMove) {
        return;
    }
    const bool RightDown = Input.IsKeyDown(KeyCode::MouseRight);
    if (RightDown && ViewportFocused) {
        Editor.RuntimePtr->ScaleViewerCameraSpeed(Input.ScrollDelta);
    }
    if (IsPointerOnViewport()) {
        const bool Alt = Input.IsKeyDown(KeyCode::LeftAlt) || Input.IsKeyDown(KeyCode::RightAlt);
        if (Alt && !RightDown && !HoveredHandle.has_value() && Input.WasKeyPressed(KeyCode::MouseLeft)) {
            OrbitPivot = FindOrbitPivot();
        }
        PanningCamera = PanningCamera || Input.WasKeyPressed(KeyCode::MouseMiddle);
        if (!RightDown) {
            Editor.RuntimePtr->ZoomViewerCamera(Input.ScrollDelta);
        }
    }
    if (OrbitPivot.has_value()) {
        Editor.RuntimePtr->OrbitViewerCamera(*OrbitPivot, Input.LookDelta);
    } else if (PanningCamera) {
        Editor.RuntimePtr->PanViewerCamera(Input.LookDelta);
    }
}

bool EditorSession::ImplState::IsTyping() const noexcept {
    return Editor.Shell.IsEditingText();
}

bool EditorSession::ImplState::GameHasInput() const {
    return ViewportFocused && !IsTyping() && CurrentPlayState() == EditorPlayState::Playing &&
        Editor.RuntimePtr->FindOpenParticleEffect().empty();
}

bool EditorSession::ImplState::IsViewerCameraUsed() const {
    return (CurrentPlayState() == EditorPlayState::Editing && !IsSequenceCameraUsed()) ||
        !Editor.RuntimePtr->FindOpenParticleEffect().empty();
}

}  // namespace plana::editor

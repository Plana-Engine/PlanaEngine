#include <algorithm>
#include <optional>

#include "EditorSessionState.h"
#include "plana/render/Renderer.h"

namespace plana::editor {

void EditorSession::ImplState::DropFileOnViewport(const std::string& Path) {
    const std::optional<core::Vec2> Pointer = Editor.Shell.GetPointer();
    if (!Pointer.has_value() || !ViewportRect.has_value() || ViewportRect->SizePixels.x <= 0.0f ||
        ViewportRect->SizePixels.y <= 0.0f) {
        return;
    }
    const core::Vec2 Uv = (*Pointer - ViewportRect->MinPixels) / ViewportRect->SizePixels;
    ContentBrowser->SpawnAtViewportPoint(Path, (Uv.x * 2.0f) - 1.0f, 1.0f - (Uv.y * 2.0f));
}

void EditorSession::ImplState::PlaceViewport() {
    const std::optional<ui::UiNodeRect> Image = Editor.Shell.FindNode(Immersive ? "immersive_image" : "viewport_image");
    render::Renderer* const TargetRenderer = Editor.RuntimePtr->TryGetRenderer();
    if (!Image.has_value() || TargetRenderer == nullptr) {
        ViewportRect.reset();
        ViewportFocused = false;
        Editor.RuntimePtr->SetGameViewArea(std::nullopt);
    } else {
        ViewportRect = Image;
        const u32 Width = static_cast<u32>(std::max(64.0f, Image->SizePixels.x));
        const u32 Height = static_cast<u32>(std::max(64.0f, Image->SizePixels.y));
        TargetRenderer->SetViewportSize(Width, Height);
        const core::Vec2 TargetPixels{
            static_cast<f32>(TargetRenderer->GetTargetWidth()),
            static_cast<f32>(TargetRenderer->GetTargetHeight())
        };
        Editor.RuntimePtr->SetGameViewArea(
            runtime::GameViewArea{.Min = Image->MinPixels / TargetPixels, .Size = Image->SizePixels / TargetPixels}
        );
        Editor.Shell.SetTexture(
            "viewport"_id,
            ui::UiImageInfo{
                .BindlessTextureIndex = TargetRenderer->GetViewportBindlessTextureIndex(),
                .SizePixels = Image->SizePixels,
            }
        );
    }
}

void EditorSession::ImplState::UpdateViewportHint() {
    EditorShellResource& State = Editor.Shell.GetResource();
    const EditorPlayState Play = CurrentPlayState();
    const bool PicksEntity = EntityLinks.IsWaitingForClick();
    if (PicksEntity) {
        State.ViewportHint = "editor.viewport.pick_entity";
    } else if (!IsViewerCameraUsed() && Play == EditorPlayState::Playing) {
        State.ViewportHint = ViewportFocused ? "editor.viewport.game_focused" : "editor.viewport.game";
    } else if (IsSequenceCameraUsed()) {
        State.ViewportHint = "editor.viewport.sequence";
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
    State.ReleaseKeys = Editor.DescribeKey(ShortcutCommand::ReleaseViewportFocus);
    State.ImmersiveKeys = Editor.DescribeKey(ShortcutCommand::ToggleImmersive);
}

bool EditorSession::ImplState::IsPointerOnViewport() const {
    if (Immersive) {
        return true;
    }
    const std::optional<core::Vec2> Pointer = Editor.Shell.GetPointer();
    if (MenuOpen || Dialog.IsOpen() || !Pointer.has_value() || !ViewportRect.has_value()) {
        return false;
    }
    const auto IsIn = [&Pointer](const ui::UiNodeRect& Rect) {
        const core::Vec2 Local = *Pointer - Rect.MinPixels;
        return Local.x >= 0.0f && Local.y >= 0.0f && Local.x < Rect.SizePixels.x && Local.y < Rect.SizePixels.y;
    };
    const auto IsOnWindow = [&](std::string_view Window) {
        const std::optional<ui::UiNodeRect> Rect = Editor.Shell.FindNode(Window);
        return Rect.has_value() && IsIn(*Rect);
    };
    return IsIn(*ViewportRect) && !IsOnWindow("preferences_window") && !IsOnWindow("help_window");
}

void EditorSession::ImplState::UpdateViewportFocus(const platform::InputFrame& Input) {
    if (Input.Injected) {
        return;
    }
    const bool Clicked = Input.WasKeyPressed(platform::KeyCode::MouseLeft) ||
        Input.WasKeyPressed(platform::KeyCode::MouseRight) || Input.WasKeyPressed(platform::KeyCode::MouseMiddle);
    if (Clicked && IsPointerOnViewport()) {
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
        if (Alt && !RightDown && Input.WasKeyPressed(KeyCode::MouseLeft)) {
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

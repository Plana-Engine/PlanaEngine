#include <algorithm>
#include <optional>

#include "EditorSessionState.h"
#include "FocusSelection.h"
#include "plana/render/Renderer.h"

namespace plana::editor {

void EditorSession::ImplState::DropFileOnViewport(const std::string& Path) {
    const std::optional<core::Vec2> Pointer = Shell.GetPointer();
    if (!Pointer.has_value() || !ViewportRect.has_value() || ViewportRect->SizePixels.x <= 0.0f ||
        ViewportRect->SizePixels.y <= 0.0f) {
        return;
    }
    const core::Vec2 Uv = (*Pointer - ViewportRect->MinPixels) / ViewportRect->SizePixels;
    ContentBrowser->SpawnAtViewportPoint(Path, (Uv.x * 2.0f) - 1.0f, 1.0f - (Uv.y * 2.0f));
}

void EditorSession::ImplState::PlaceViewport() {
    const std::optional<ui::UiNodeRect> Image = Shell.FindNode(Immersive ? "immersive_image" : "viewport_image");
    render::Renderer* const TargetRenderer = RuntimePtr->TryGetRenderer();
    if (!Image.has_value() || TargetRenderer == nullptr) {
        ViewportRect.reset();
        ViewportFocused = false;
    } else {
        ViewportRect = Image;
        const u32 Width = static_cast<u32>(std::max(64.0f, Image->SizePixels.x));
        const u32 Height = static_cast<u32>(std::max(64.0f, Image->SizePixels.y));
        TargetRenderer->SetViewportSize(Width, Height);
        Shell.SetTexture(
            "viewport"_id,
            ui::UiImageInfo{
                .BindlessTextureIndex = TargetRenderer->GetViewportBindlessTextureIndex(),
                .SizePixels = Image->SizePixels,
            }
        );
    }
}

void EditorSession::ImplState::UpdateViewportHint() {
    EditorShellResource& State = Shell.GetResource();
    const EditorPlayState Play = CurrentPlayState();
    if (!IsViewerCameraUsed() && Play == EditorPlayState::Playing) {
        State.ViewportHint = ViewportFocused ? "editor.viewport.game_focused" : "editor.viewport.game";
    } else {
        State.ViewportHint = ViewportFocused ? "editor.viewport.viewer_focused" : "editor.viewport.viewer";
    }
    State.ViewportHintStyle = ViewportFocused ? "editor_body" : "editor_muted";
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
    State.HelpKeys = Preferences.Keys.DescribeFor(ShortcutCommand::ShowHelp);
    State.ReleaseKeys = Preferences.Keys.DescribeFor(ShortcutCommand::ReleaseViewportFocus);
    State.ImmersiveKeys = Preferences.Keys.DescribeFor(ShortcutCommand::ToggleImmersive);
}

bool EditorSession::ImplState::IsPointerOnViewport() const {
    if (Immersive) {
        return true;
    }
    const std::optional<core::Vec2> Pointer = Shell.GetPointer();
    if (MenuOpen || Dialog != EditorDialog::None || !Pointer.has_value() || !ViewportRect.has_value()) {
        return false;
    }
    const auto IsIn = [&Pointer](const ui::UiNodeRect& Rect) {
        const core::Vec2 Local = *Pointer - Rect.MinPixels;
        return Local.x >= 0.0f && Local.y >= 0.0f && Local.x < Rect.SizePixels.x && Local.y < Rect.SizePixels.y;
    };
    const auto IsOnWindow = [&](std::string_view Window) {
        const std::optional<ui::UiNodeRect> Rect = Shell.FindNode(Window);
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
    if (Clicked && !RuntimePtr->GetPlatform().IsMouseLocked()) {
        ViewportFocused = false;
    }
    if (!RuntimePtr->GetPlatform().HasWindowFocus() || IsTyping()) {
        ViewportFocused = false;
    }
}

std::optional<core::WorldPosition64> EditorSession::ImplState::FindOrbitPivot() const {
    if (const std::optional<EntityBounds> Selected = MeasureEntityBounds(*RuntimePtr, Selection.GetAll())) {
        return Selected->Center;
    }
    return FindViewportPoint(*RuntimePtr, 0.0f, 0.0f);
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
        RuntimePtr->ScaleViewerCameraSpeed(Input.ScrollDelta);
    }
    if (IsPointerOnViewport()) {
        const bool Alt = Input.IsKeyDown(KeyCode::LeftAlt) || Input.IsKeyDown(KeyCode::RightAlt);
        if (Alt && !RightDown && Input.WasKeyPressed(KeyCode::MouseLeft)) {
            OrbitPivot = FindOrbitPivot();
        }
        PanningCamera = PanningCamera || Input.WasKeyPressed(KeyCode::MouseMiddle);
        if (!RightDown) {
            RuntimePtr->ZoomViewerCamera(Input.ScrollDelta);
        }
    }
    if (OrbitPivot.has_value()) {
        RuntimePtr->OrbitViewerCamera(*OrbitPivot, Input.LookDelta);
    } else if (PanningCamera) {
        RuntimePtr->PanViewerCamera(Input.LookDelta);
    }
}

bool EditorSession::ImplState::IsTyping() const noexcept {
    return Shell.IsEditingText();
}

bool EditorSession::ImplState::GameHasInput() const {
    return ViewportFocused && !IsTyping() && CurrentPlayState() == EditorPlayState::Playing &&
        RuntimePtr->FindOpenParticleEffect().empty();
}

bool EditorSession::ImplState::IsViewerCameraUsed() const {
    return CurrentPlayState() == EditorPlayState::Editing || !RuntimePtr->FindOpenParticleEffect().empty();
}

}  // namespace plana::editor

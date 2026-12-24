// The game UI each frame: text input and edit keys, pointer and button input, and its draw list.

#include <array>
#include <optional>
#include <utility>

#include "RuntimeImpl.h"
#include "plana/core/Log.h"
#include "plana/render/CameraData.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Sound.h"

namespace plana::runtime {

namespace {

struct EditKeyName {
    platform::KeyCode Key{};
    bool Control = false;
    ui::UiEditKey Edit{};
};

constexpr std::array<EditKeyName, 12> EditKeyNames = {{
    {.Key = platform::KeyCode::KeyA, .Control = true, .Edit = ui::UiEditKey::SelectAll},
    {.Key = platform::KeyCode::KeyC, .Control = true, .Edit = ui::UiEditKey::Copy},
    {.Key = platform::KeyCode::KeyX, .Control = true, .Edit = ui::UiEditKey::Cut},
    {.Key = platform::KeyCode::KeyV, .Control = true, .Edit = ui::UiEditKey::Paste},
    {.Key = platform::KeyCode::Backspace, .Edit = ui::UiEditKey::Backspace},
    {.Key = platform::KeyCode::Delete, .Edit = ui::UiEditKey::Delete},
    {.Key = platform::KeyCode::Left, .Edit = ui::UiEditKey::Left},
    {.Key = platform::KeyCode::Right, .Edit = ui::UiEditKey::Right},
    {.Key = platform::KeyCode::Home, .Edit = ui::UiEditKey::Home},
    {.Key = platform::KeyCode::End, .Edit = ui::UiEditKey::End},
    {.Key = platform::KeyCode::Enter, .Edit = ui::UiEditKey::Submit},
    {.Key = platform::KeyCode::Escape, .Edit = ui::UiEditKey::Cancel},
}};

std::optional<ui::UiEditPress> ToEditPress(const platform::TextEditKeyPress& Press) {
    for (const EditKeyName& Named : EditKeyNames) {
        if (Named.Key == Press.Key && (!Named.Control || Press.Control)) {
            return ui::UiEditPress{.Key = Named.Edit, .Extend = Press.Shift};
        }
    }
    return std::nullopt;
}

}  // namespace

void TakeUiTextInput(platform::Platform& Platform, ui::UiInput& Input) {
    platform::TextInputFrame Typed = Platform.TakeTextInput();
    Input.TypedText = std::move(Typed.Typed);
    Input.ComposingText = std::move(Typed.Composition);
    for (const platform::TextEditKeyPress& Press : Typed.Presses) {
        if (const std::optional<ui::UiEditPress> Edit = ToEditPress(Press); Edit.has_value()) {
            Input.EditPresses.push_back(*Edit);
            if (Edit->Key == ui::UiEditKey::Paste && Input.ClipboardText.empty()) {
                Input.ClipboardText = Platform.GetClipboardText();
            }
        }
    }
}

platform::TextInputRequest MakeTextInputRequest(const ui::UiInputUse& Used, core::Vec2 ToWindow) {
    return platform::TextInputRequest{
        .On = Used.TextEditing,
        .AreaMinPixels = Used.TextAreaMinPixels * ToWindow,
        .AreaSizePixels = Used.TextAreaSizePixels * ToWindow,
        .CaretOffsetPixels = Used.TextCaretOffsetPixels * ToWindow.x,
        .DropComposition = Used.CompositionKept,
    };
}

void Runtime::SetUiTextInput(const platform::TextInputRequest& Request) {
    if (Request.On || Self->UiTextEditing) {
        Self->PlatformLayer.SetTextInput(Request);
    }
    Self->UiTextEditing = Request.On;
}

void Runtime::SendUiAction(const gameplay::UiActionRequest& Request) {
    // A replay sends the recorded actions itself.
    if (Self->Replay.IsRunning()) {
        return;
    }
    const core::TypeDescriptor& Type = gameplay::UiActionRequest::DescribeType();
    if (const core::Result<void> Sent = SendRecordedRequest(Type.Name, Type.ToJson(&Request, core::FieldFilter::Saved));
        !Sent) {
        PLANA_LOG_ERROR("UI action '{}' was not sent: {}", Request.Action.GetText(), Sent.error().Message);
    }
}

void Runtime::HandleUiInput(platform::InputFrame& Input) {
    if (Self->ViewerCamera.Enabled || (Self->SimulationInputSuppressed && !Input.Injected)) {
        Self->Ui->HandleInput(ui::UiInput{});
        Self->UiTakesAllInput = false;
        SetUiTextInput({});
        return;
    }
    using platform::KeyCode;
    const auto& Bindings = Self->ActiveWorld.GetTuning<platform::InputBindingsParams>();
    const auto Pressed = [&](core::StringId Action) {
        return platform::InputActionMap::WasContextActionPressed(Bindings, platform::UiInputContext, Action, Input);
    };
    ui::UiInput UiFrameInput{
        .PointerPresent = !Self->PlatformLayer.IsMouseLocked() &&
            (Self->RendererLayer == nullptr || !Self->RendererLayer->IsViewportCompositionMode()),
        .PointerPixels = Input.PointerPosition,
        .PointerPressed = Input.WasKeyPressed(KeyCode::MouseLeft),
        .PointerDown = Input.IsKeyDown(KeyCode::MouseLeft),
        .PointerReleased = Input.WasKeyReleased(KeyCode::MouseLeft),
        .WheelSteps = Input.ScrollDelta,
        .UpPressed = Pressed(platform::UiUpAction),
        .DownPressed = Pressed(platform::UiDownAction),
        .LeftPressed = Pressed(platform::UiLeftAction),
        .RightPressed = Pressed(platform::UiRightAction),
        .ConfirmPressed = Pressed(platform::UiConfirmAction),
        .CancelPressed = Pressed(platform::UiCancelAction),
        .GamepadInUse = Self->LastInputDevice == platform::InputDeviceKind::Gamepad,
    };
    TakeUiTextInput(Self->PlatformLayer, UiFrameInput);
    const ui::UiInputUse Used = Self->Ui->HandleInput(UiFrameInput);
    SetUiTextInput(MakeTextInputRequest(Used, core::Vec2{1.0f, 1.0f}));
    if (Used.CopiedText.has_value()) {
        Self->PlatformLayer.SetClipboardText(*Used.CopiedText);
    }
    Self->UiTakesAllInput = Used.AllInputUsed;
    if (Used.PointerUsed) {
        Input.ConsumeKeyPress(KeyCode::MouseLeft);
    }
    if (Used.WheelUsed) {
        Input.ScrollDelta = 0.0f;
    }
    if (Used.NavigationUsed) {
        for (const core::StringId Action :
             {platform::UiUpAction,
              platform::UiDownAction,
              platform::UiLeftAction,
              platform::UiRightAction,
              platform::UiConfirmAction}) {
            platform::InputActionMap::ConsumeContextActionPress(Bindings, platform::UiInputContext, Action, Input);
        }
    }
    for (const ui::UiRequestedAction& Action : Used.Actions) {
        SendUiAction(
            gameplay::UiActionRequest{
                .Action = Action.Action,
                .Input = Action.Input,
                .Text = Action.Text,
                .Item = Action.Item,
                .List = Action.List,
            }
        );
    }
    for (const core::SoundCuePath& Sound : Used.Sounds) {
        Self->ActiveWorld.SendRequest(world::SoundPlayRequest{.Cue = Sound, .Spatial = false});
    }
    if (Used.AllInputUsed) {
        Input.ClearControls();
    }
}

void Runtime::RunUiFrame(f64 DeltaSec) {
    render::Renderer* const Target = Self->RendererLayer.get();
    if (Self->ViewerCamera.Enabled) {
        Self->UiVideos->EndFrame();
        if (Target != nullptr) {
            Target->SetUiDrawList(render::UiDrawLayer::Game, {});
        }
        return;
    }
    ui::UiFrameOptions Options{
        .DeltaSec = DeltaSec,
        .DisplayWidthPixels = Self->PlatformLayer.GetWindowWidth(),
        .DisplayHeightPixels = Self->PlatformLayer.GetWindowHeight(),
        .ImageRevision = Self->Assets.GetManifestRevision(),
    };
    if (Target != nullptr) {
        const bool OnViewport = Target->IsViewportCompositionMode();
        const platform::WindowSafeArea Safe =
            OnViewport ? platform::WindowSafeArea{} : Self->PlatformLayer.GetWindowSafeArea();
        const render::CameraData& Camera = Target->GetRenderCamera();
        Options.DisplayWidthPixels = OnViewport ? Target->GetViewportWidth() : Target->GetTargetWidth();
        Options.DisplayHeightPixels = OnViewport ? Target->GetViewportHeight() : Target->GetTargetHeight();
        Options.SafeArea = ui::UiSafeArea{
            .LeftPixels = static_cast<f32>(Safe.LeftPixels),
            .TopPixels = static_cast<f32>(Safe.TopPixels),
            .RightPixels = static_cast<f32>(Safe.RightPixels),
            .BottomPixels = static_cast<f32>(Safe.BottomPixels),
        };
        Options.WorldView = ui::UiWorldView{
            .Present = true,
            .CameraPosition = Camera.WorldOrigin,
            .CameraRelativeViewProjection = Camera.ComputeCameraRelativeViewProj(),
        };
    }
    if (!Self->Ui->Update(Options)) {
        return;
    }
    for (const core::StringId Action : Self->UiVideos->EndFrame()) {
        SendUiAction(gameplay::UiActionRequest{.Action = Action});
    }
    if (Target == nullptr) {
        return;
    }
    if (const ui::UiGlyphAtlasInfo Atlas = Self->Ui->GetGlyphAtlas();
        Atlas.Revision != Self->UploadedGlyphAtlasRevision) {
        if (!Target->UploadUiTexture(Self->GlyphAtlasTexture, Atlas.Pixels)) {
            PLANA_LOG_WARN("UI glyph atlas upload failed: new glyphs draw blank this frame");
        }
        Self->UploadedGlyphAtlasRevision = Atlas.Revision;
    }
    Target->SetUiDrawList(render::UiDrawLayer::Game, Self->Ui->GetDrawList());
}

}  // namespace plana::runtime

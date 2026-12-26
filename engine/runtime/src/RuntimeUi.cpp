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
    bool Shift = false;
    ui::UiEditKey Edit{};
};

constexpr std::array<EditKeyName, 22> EditKeyNames = {{
    {.Key = platform::KeyCode::Insert, .Control = true, .Edit = ui::UiEditKey::Copy},
    {.Key = platform::KeyCode::Insert, .Shift = true, .Edit = ui::UiEditKey::Paste},
    {.Key = platform::KeyCode::Delete, .Shift = true, .Edit = ui::UiEditKey::Cut},
    {.Key = platform::KeyCode::KeyA, .Control = true, .Edit = ui::UiEditKey::SelectAll},
    {.Key = platform::KeyCode::KeyC, .Control = true, .Edit = ui::UiEditKey::Copy},
    {.Key = platform::KeyCode::KeyX, .Control = true, .Edit = ui::UiEditKey::Cut},
    {.Key = platform::KeyCode::KeyV, .Control = true, .Edit = ui::UiEditKey::Paste},
    {.Key = platform::KeyCode::KeyZ, .Control = true, .Shift = true, .Edit = ui::UiEditKey::Redo},
    {.Key = platform::KeyCode::KeyZ, .Control = true, .Edit = ui::UiEditKey::Undo},
    {.Key = platform::KeyCode::KeyY, .Control = true, .Edit = ui::UiEditKey::Redo},
    {.Key = platform::KeyCode::Backspace, .Edit = ui::UiEditKey::Backspace},
    {.Key = platform::KeyCode::Delete, .Edit = ui::UiEditKey::Delete},
    {.Key = platform::KeyCode::Left, .Edit = ui::UiEditKey::Left},
    {.Key = platform::KeyCode::Right, .Edit = ui::UiEditKey::Right},
    {.Key = platform::KeyCode::Up, .Edit = ui::UiEditKey::Up},
    {.Key = platform::KeyCode::Down, .Edit = ui::UiEditKey::Down},
    {.Key = platform::KeyCode::Home, .Edit = ui::UiEditKey::Home},
    {.Key = platform::KeyCode::End, .Edit = ui::UiEditKey::End},
    {.Key = platform::KeyCode::Enter, .Shift = true, .Edit = ui::UiEditKey::NewLine},
    {.Key = platform::KeyCode::Enter, .Edit = ui::UiEditKey::Submit},
    {.Key = platform::KeyCode::Escape, .Edit = ui::UiEditKey::Cancel},
    {.Key = platform::KeyCode::Tab, .Edit = ui::UiEditKey::NextField},
}};

std::optional<ui::UiEdit> ToUiEdit(const platform::TextEdit& Press) {
    if (Press.Key == platform::KeyCode::Count) {
        return ui::UiEdit{.Text = Press.Typed};
    }
    for (const EditKeyName& Named : EditKeyNames) {
        // Enter with another key, such as Alt+Enter, is a shortcut and submits nothing; Ctrl+Tab and Alt+Tab are too.
        const bool Shortcut = Press.Control || Press.Alt;
        const bool Ignored = Shortcut &&
            (Named.Key == platform::KeyCode::Enter || Named.Key == platform::KeyCode::Tab ||
             Named.Key == platform::KeyCode::Up || Named.Key == platform::KeyCode::Down);
        if (Named.Key == Press.Key && (!Named.Control || Press.Control) && (!Named.Shift || Press.Shift) && !Ignored) {
            return ui::UiEdit{
                .Key = Named.Edit,
                .Extend = Press.Shift,
                .ByWord = Press.Control && !Named.Control,
            };
        }
    }
    return std::nullopt;
}

}  // namespace

void AddUiTextInput(const platform::Platform& Platform, const platform::TextInputFrame& Text, ui::UiInput& Input) {
    Input.ComposingText += Text.Composition;
    for (const platform::TextEdit& Press : Text.Edits) {
        if (std::optional<ui::UiEdit> Edit = ToUiEdit(Press); Edit.has_value()) {
            Input.Edits.push_back(*std::move(Edit));
            if (Input.Edits.back().Key == ui::UiEditKey::Paste && Input.ClipboardText.empty()) {
                Input.ClipboardText = Platform.GetClipboardText();
            }
        }
    }
}

void TakeUiTextInput(platform::Platform& Platform, ui::UiInput& Input) {
    AddUiTextInput(Platform, Platform.TakeTextInput(), Input);
}

ui::UiInput MakeUiPointerInput(const platform::InputFrame& Input, const std::optional<core::Vec2>& PointerPixels) {
    using platform::KeyCode;
    return ui::UiInput{
        .PointerPresent = PointerPixels.has_value(),
        .PointerPixels = PointerPixels.value_or(core::Vec2{0.0f, 0.0f}),
        .PointerPressed = Input.WasKeyPressed(KeyCode::MouseLeft),
        .PointerDown = Input.IsKeyDown(KeyCode::MouseLeft),
        .PointerReleased = Input.WasKeyReleased(KeyCode::MouseLeft) && !Input.FocusLost,
        .PointerExtends = Input.IsKeyDown(KeyCode::LeftShift) || Input.IsKeyDown(KeyCode::RightShift),
        .MenuPressed = Input.WasKeyPressed(KeyCode::MouseRight),
        .FocusLost = Input.FocusLost,
        .WheelSteps = PointerPixels.has_value() ? Input.ScrollDelta : 0.0f,
    };
}

platform::TextInputState MakeTextInputState(const ui::UiInputResult& Used, core::Vec2 ToWindow) {
    return platform::TextInputState{
        .On = Used.TextEditing,
        .AreaMinPixels = Used.TextAreaMinPixels * ToWindow,
        .AreaSizePixels = Used.TextAreaSizePixels * ToWindow,
        .CaretOffsetPixels = Used.TextCaretOffsetPixels * ToWindow.x,
        .DropComposition = Used.CompositionCommitted,
    };
}

void Runtime::Impl::SetUiTextInput(const platform::TextInputState& Request) {
    if (Request.On || UiTextEditing) {
        PlatformLayer.SetTextInput(Request);
    }
    UiTextEditing = Request.On;
}

void Runtime::Impl::SendUiAction(const gameplay::UiActionRequest& Request) {
    // A replay sends the recorded actions itself.
    if (Replay.IsRunning()) {
        return;
    }
    const core::TypeDescriptor& Type = gameplay::UiActionRequest::DescribeType();
    if (const core::Result<void> Sent =
            Owner.SendRecordedRequest(Type.Name, Type.ToJson(&Request, core::FieldFilter::Saved));
        !Sent) {
        PLANA_LOG_ERROR("UI action '{}' was not sent: {}", Request.Action.GetText(), Sent.error().Message);
    }
}

void Runtime::Impl::HandleUiInput(platform::InputFrame& Input) {
    PointerOverUi = false;
    // A paused play takes no clicks: they would wait and all act when it goes on.
    const bool PausedByEditor = SimulationPaused && !Input.Injected;
    const bool TakesNoInput = SimulationInputSuppressed || PausedByEditor || IsSceneLoading();
    if (ViewerCamera.Enabled || (TakesNoInput && !Input.ForGame)) {
        Ui->HandleInput(ui::UiInput{});
        UiTakesAllInput = false;
        SetUiTextInput({});
        return;
    }
    using platform::KeyCode;
    const auto& Bindings = ActiveWorld.GetTuning<platform::InputBindingsParams>();
    const auto Pressed = [&](core::StringId Action) {
        return platform::InputActionMap::WasContextActionPressed(Bindings, platform::UiInputContext, Action, Input);
    };
    const platform::KeySet OfferedPresses = Input.KeysPressed;
    ui::UiInput UiFrameInput = MakeUiPointerInput(Input, FindPointerInGameView(Input));
    UiFrameInput.UpPressed = Pressed(platform::UiUpAction);
    UiFrameInput.DownPressed = Pressed(platform::UiDownAction);
    UiFrameInput.LeftPressed = Pressed(platform::UiLeftAction);
    UiFrameInput.RightPressed = Pressed(platform::UiRightAction);
    UiFrameInput.ConfirmPressed = Pressed(platform::UiConfirmAction);
    UiFrameInput.CancelPressed = Pressed(platform::UiCancelAction);
    UiFrameInput.GamepadInUse = LastInputDevice == platform::InputDeviceKind::Gamepad;
    TakeUiTextInput(PlatformLayer, UiFrameInput);
    AddUiTextInput(PlatformLayer, Input.Text, UiFrameInput);
    const ui::UiInputResult Used = Ui->HandleInput(UiFrameInput);
    SetUiTextInput(MakeTextInputState(Used, core::Vec2{1.0f, 1.0f}));
    if (Used.CopiedText.has_value()) {
        PlatformLayer.SetClipboardText(*Used.CopiedText);
    }
    UiTakesAllInput = Used.AllInputUsed;
    PointerOverUi = Used.PointerOverUi;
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
    TakenKeys.AddAll(OfferedPresses.Without(Input.KeysPressed));
    for (const ui::UiRequestedAction& Action : Used.Actions) {
        SendUiAction(
            gameplay::UiActionRequest{
                .Action = Action.Action,
                .Value = Action.Value,
                .Text = Action.Text,
                .Item = Action.Item,
                .List = Action.List,
            }
        );
    }
    for (const core::SoundCuePath& Sound : Used.Sounds) {
        ActiveWorld.SendRequest(world::SoundPlayRequest{.Cue = Sound, .Spatial = false});
    }
    if (Used.AllInputUsed) {
        Input.ClearControls();
    }
}

void Runtime::Impl::RunUiFrame(f64 DeltaSec) {
    render::Renderer* const Target = RendererLayer.get();
    if (ViewerCamera.Enabled) {
        UiVideos->EndFrame();
        if (Target != nullptr) {
            Target->SetUiDrawList(render::UiDrawLayer::Game, {});
        }
        return;
    }
    const core::Vec2 ViewSize = GetGameViewSizePixels();
    ui::UiFrameOptions Options{
        .DeltaSec = DeltaSec,
        .DisplayWidthPixels = static_cast<u32>(ViewSize.x),
        .DisplayHeightPixels = static_cast<u32>(ViewSize.y),
        .ImageRevision = Assets.GetManifestRevision(),
    };
    if (Target != nullptr) {
        const platform::WindowSafeArea Safe =
            Target->IsViewportCompositionMode() ? platform::WindowSafeArea{} : PlatformLayer.GetWindowSafeArea();
        Options.SafeArea = ui::UiSafeArea{
            .LeftPixels = static_cast<f32>(Safe.LeftPixels),
            .TopPixels = static_cast<f32>(Safe.TopPixels),
            .RightPixels = static_cast<f32>(Safe.RightPixels),
            .BottomPixels = static_cast<f32>(Safe.BottomPixels),
        };
    }
    if (const std::optional<render::CameraData> Camera = FindDrawnCamera()) {
        Options.WorldView = ui::UiWorldView{
            .HasCamera = true,
            .CameraPosition = Camera->WorldOrigin,
            .CameraRelativeViewProjection = Camera->ComputeCameraRelativeViewProj(),
        };
    }
    if (const core::Result<void> Updated = Ui->Update(Options); !Updated) {
        PLANA_LOG_ERROR("UI: {}", Updated.error().Message);
        return;
    }
    for (const core::StringId Action : UiVideos->EndFrame()) {
        SendUiAction(gameplay::UiActionRequest{.Action = Action});
    }
    if (Target == nullptr) {
        return;
    }
    if (const ui::UiGlyphAtlasInfo Atlas = Ui->GetGlyphAtlas(); Atlas.Revision != UploadedGlyphAtlasRevision) {
        if (!Target->UploadUiTexture(GlyphAtlasTexture, Atlas.Pixels)) {
            PLANA_LOG_WARN("UI glyph atlas upload failed: new glyphs draw blank this frame");
        }
        UploadedGlyphAtlasRevision = Atlas.Revision;
    }
    Target->SetUiDrawList(render::UiDrawLayer::Game, Ui->GetDrawList());
}

}  // namespace plana::runtime

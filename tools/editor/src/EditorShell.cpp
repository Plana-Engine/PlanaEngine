#include "EditorShell.h"

#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "plana/asset/AssetManager.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/Platform.h"
#include "plana/render/Renderer.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiComponents.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::editor {

const core::TypeDescriptor& EditorMenuItem::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<EditorMenuItem>("One row of an Editor shell menu")
                                                       .Field("Label", &EditorMenuItem::Label)
                                                       .Field("Text", &EditorMenuItem::Text)
                                                       .Field("Keys", &EditorMenuItem::Keys)
                                                       .Field("Checked", &EditorMenuItem::Checked)
                                                       .Field("GroupStart", &EditorMenuItem::GroupStart)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& EditorEntityItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EditorEntityItem>("One row of the Editor's Outliner")
            .Field("Text", &EditorEntityItem::Text)
            .Field("Style", &EditorEntityItem::Style)
            .Field("Indent", &EditorEntityItem::Indent)
            .Field("HasChildren", &EditorEntityItem::HasChildren)
            .Field("Arrow", &EditorEntityItem::Arrow)
            .Field("KindIcon", &EditorEntityItem::KindIcon)
            .Field("VisibilityIcon", &EditorEntityItem::VisibilityIcon)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& EditorReportItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EditorReportItem>("One row of an Editor report page")
            .Field("Template", &EditorReportItem::Template)
            .Field("Label", &EditorReportItem::Label)
            .Field("Value", &EditorReportItem::Value)
            .Field("Third", &EditorReportItem::Third)
            .Field("Fourth", &EditorReportItem::Fourth)
            .Field("Fill", &EditorReportItem::Fill)
            .Field("Style", &EditorReportItem::Style)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& EditorKeyItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EditorKeyItem>("One line of the key list in Editor Preferences")
            .Field("Template", &EditorKeyItem::Template)
            .Field("Action", &EditorKeyItem::Action)
            .Field("Keys", &EditorKeyItem::Keys)
            .Field("KeysStyle", &EditorKeyItem::KeysStyle)
            .Field("Changed", &EditorKeyItem::Changed)
            .Field("CanClear", &EditorKeyItem::CanClear)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& EditorBarItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EditorBarItem>("One bar of the Editor's frame graph")
            .Field("Height", &EditorBarItem::Height)
            .Field("Style", &EditorBarItem::Style)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& EditorContentItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EditorContentItem>("One prefab tile of the Content Browser")
            .Field("Path", &EditorContentItem::Path)
            .Field("Label", &EditorContentItem::Label)
            .Field("Texture", &EditorContentItem::Texture)
            .Field("Mark", &EditorContentItem::Mark)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& EditorTimelineItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EditorTimelineItem>("One block of an Editor timeline track")
            .Field("Template", &EditorTimelineItem::Template)
            .Field("Left", &EditorTimelineItem::Left)
            .Field("Top", &EditorTimelineItem::Top)
            .Field("Width", &EditorTimelineItem::Width)
            .Field("Label", &EditorTimelineItem::Label)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& EditorChatItem::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<EditorChatItem>("One row of the Editor's AI Chat")
                                                       .Field("Template", &EditorChatItem::Template)
                                                       .Field("Title", &EditorChatItem::Title)
                                                       .Field("Text", &EditorChatItem::Text)
                                                       .Field("Style", &EditorChatItem::Style)
                                                       .Field("Choice0", &EditorChatItem::Choice0)
                                                       .Field("Choice1", &EditorChatItem::Choice1)
                                                       .Field("Choice2", &EditorChatItem::Choice2)
                                                       .Field("Choice3", &EditorChatItem::Choice3)
                                                       .Field("ShowChoice0", &EditorChatItem::ShowChoice0)
                                                       .Field("ShowChoice1", &EditorChatItem::ShowChoice1)
                                                       .Field("ShowChoice2", &EditorChatItem::ShowChoice2)
                                                       .Field("ShowChoice3", &EditorChatItem::ShowChoice3)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& EditorShellResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EditorShellResource>("What the Editor shell screen shows")
            .Field("FileMenu", &EditorShellResource::FileMenu)
            .Field("LoadSceneMenu", &EditorShellResource::LoadSceneMenu)
            .Field("EditMenu", &EditorShellResource::EditMenu)
            .Field("CreateMenu", &EditorShellResource::CreateMenu)
            .Field("ViewMenu", &EditorShellResource::ViewMenu)
            .Field("VisualizationMenu", &EditorShellResource::VisualizationMenu)
            .Field("ShowMenu", &EditorShellResource::ShowMenu)
            .Field("WindowMenu", &EditorShellResource::WindowMenu)
            .Field("HelpMenu", &EditorShellResource::HelpMenu)
            .Field("PlayOptionsMenu", &EditorShellResource::PlayOptionsMenu)
            .Field("SnapMenu", &EditorShellResource::SnapMenu)
            .Field("SaveKeys", &EditorShellResource::SaveKeys)
            .Field("UndoKeys", &EditorShellResource::UndoKeys)
            .Field("RedoKeys", &EditorShellResource::RedoKeys)
            .Field("CaptureKeys", &EditorShellResource::CaptureKeys)
            .Field("RecordKeys", &EditorShellResource::RecordKeys)
            .Field("RecordIcon", &EditorShellResource::RecordIcon)
            .Field("RecordIconStyle", &EditorShellResource::RecordIconStyle)
            .Field("RecordTip", &EditorShellResource::RecordTip)
            .Field("UndoDisabled", &EditorShellResource::UndoDisabled)
            .Field("RedoDisabled", &EditorShellResource::RedoDisabled)
            .Field("GizmoMoveOn", &EditorShellResource::GizmoMoveOn)
            .Field("GizmoRotateOn", &EditorShellResource::GizmoRotateOn)
            .Field("GizmoScaleOn", &EditorShellResource::GizmoScaleOn)
            .Field("GizmoMoveKeys", &EditorShellResource::GizmoMoveKeys)
            .Field("GizmoRotateKeys", &EditorShellResource::GizmoRotateKeys)
            .Field("GizmoScaleKeys", &EditorShellResource::GizmoScaleKeys)
            .Field("GizmoAxesIcon", &EditorShellResource::GizmoAxesIcon)
            .Field("GizmoAxesTip", &EditorShellResource::GizmoAxesTip)
            .Field("SnapOn", &EditorShellResource::SnapOn)
            .Field("PlayIcon", &EditorShellResource::PlayIcon)
            .Field("PlayTip", &EditorShellResource::PlayTip)
            .Field("PlayKeys", &EditorShellResource::PlayKeys)
            .Field("StopKeys", &EditorShellResource::StopKeys)
            .Field("StepKeys", &EditorShellResource::StepKeys)
            .Field("TimelineFraction", &EditorShellResource::TimelineFraction)
            .Field("TimelinePlayhead", &EditorShellResource::TimelinePlayhead)
            .Field("TimelineText", &EditorShellResource::TimelineText)
            .Field("TimelineNote", &EditorShellResource::TimelineNote)
            .Field("TimelinePlayIcon", &EditorShellResource::TimelinePlayIcon)
            .Field("TimelineMarks", &EditorShellResource::TimelineMarks)
            .Field("TimelineTracks", &EditorShellResource::TimelineTracks)
            .Field("TimelineItems", &EditorShellResource::TimelineItems)
            .Field("TimelineScrollShown", &EditorShellResource::TimelineScrollShown)
            .Field("TimelineScroll", &EditorShellResource::TimelineScroll)
            .Field("StepBackKeys", &EditorShellResource::StepBackKeys)
            .Field("PlayState", &EditorShellResource::PlayState)
            .Field("PlayStateStyle", &EditorShellResource::PlayStateStyle)
            .Field("Status", &EditorShellResource::Status)
            .Field("Entities", &EditorShellResource::Entities)
            .Field("OutlinerCount", &EditorShellResource::OutlinerCount)
            .Field("InspectorTitle", &EditorShellResource::InspectorTitle)
            .Field("InspectorNote", &EditorShellResource::InspectorNote)
            .Field("InspectorCanAdd", &EditorShellResource::InspectorCanAdd)
            .Field("InspectorCanOpenPrefab", &EditorShellResource::InspectorCanOpenPrefab)
            .Field("InspectorRows", &EditorShellResource::InspectorRows)
            .Field("WorldSettingsRows", &EditorShellResource::WorldSettingsRows)
            .Field("ValueShown", &EditorShellResource::ValueShown)
            .Field("ValueTitle", &EditorShellResource::ValueTitle)
            .Field("ValueHasKeys", &EditorShellResource::ValueHasKeys)
            .Field("ValueHasColor", &EditorShellResource::ValueHasColor)
            .Field("ValueHasNumber", &EditorShellResource::ValueHasNumber)
            .Field("ValueHasAlpha", &EditorShellResource::ValueHasAlpha)
            .Field("ValueCanRemoveKey", &EditorShellResource::ValueCanRemoveKey)
            .Field("ValueKeysHeight", &EditorShellResource::ValueKeysHeight)
            .Field("ValueTop", &EditorShellResource::ValueTop)
            .Field("ValueLife", &EditorShellResource::ValueLife)
            .Field("ValueNumber", &EditorShellResource::ValueNumber)
            .Field("ValueHex", &EditorShellResource::ValueHex)
            .Field("ValueBrightness", &EditorShellResource::ValueBrightness)
            .Field("FrameBars", &EditorShellResource::FrameBars)
            .Field("PerformanceRows", &EditorShellResource::PerformanceRows)
            .Field("OutputLogRows", &EditorShellResource::OutputLogRows)
            .Field("OutputLogNote", &EditorShellResource::OutputLogNote)
            .Field("ChangesTab", &EditorShellResource::ChangesTab)
            .Field("ChangesRows", &EditorShellResource::ChangesRows)
            .Field("ChangesNote", &EditorShellResource::ChangesNote)
            .Field("ChangesNone", &EditorShellResource::ChangesNone)
            .Field("ViewportHint", &EditorShellResource::ViewportHint)
            .Field("ViewportHintStyle", &EditorShellResource::ViewportHintStyle)
            .Field("ViewportFrame", &EditorShellResource::ViewportFrame)
            .Field("HelpKeys", &EditorShellResource::HelpKeys)
            .Field("ReleaseKeys", &EditorShellResource::ReleaseKeys)
            .Field("ImmersiveKeys", &EditorShellResource::ImmersiveKeys)
            .Field("Immersive", &EditorShellResource::Immersive)
            .Field("BottomPanelShown", &EditorShellResource::BottomPanelShown)
            .Field("StatusButtonsShown", &EditorShellResource::StatusButtonsShown)
            .Field("ContentTiles", &EditorShellResource::ContentTiles)
            .Field("ContentNote", &EditorShellResource::ContentNote)
            .Field("ContentStatus", &EditorShellResource::ContentStatus)
            .Field("ContentShowEngine", &EditorShellResource::ContentShowEngine)
            .Field("ChatAgent", &EditorShellResource::ChatAgent)
            .Field("ChatShowAgent", &EditorShellResource::ChatShowAgent)
            .Field("ChatMode", &EditorShellResource::ChatMode)
            .Field("ChatShowMode", &EditorShellResource::ChatShowMode)
            .Field("ChatStatus", &EditorShellResource::ChatStatus)
            .Field("ChatStatusStyle", &EditorShellResource::ChatStatusStyle)
            .Field("ChatButton", &EditorShellResource::ChatButton)
            .Field("ChatButtonTip", &EditorShellResource::ChatButtonTip)
            .Field("ChatShowButton", &EditorShellResource::ChatShowButton)
            .Field("ChatUndoDisabled", &EditorShellResource::ChatUndoDisabled)
            .Field("ChatUndoTip", &EditorShellResource::ChatUndoTip)
            .Field("ChatShowContext", &EditorShellResource::ChatShowContext)
            .Field("ChatContextPercent", &EditorShellResource::ChatContextPercent)
            .Field("ChatShowLog", &EditorShellResource::ChatShowLog)
            .Field("ChatLogErrors", &EditorShellResource::ChatLogErrors)
            .Field("ChatLogWarnings", &EditorShellResource::ChatLogWarnings)
            .Field("ChatLogStyle", &EditorShellResource::ChatLogStyle)
            .Field("ChatRows", &EditorShellResource::ChatRows)
            .Field("DialogShown", &EditorShellResource::DialogShown)
            .Field("DialogTitle", &EditorShellResource::DialogTitle)
            .Field("DialogLines", &EditorShellResource::DialogLines)
            .Field("DialogShowField", &EditorShellResource::DialogShowField)
            .Field("DialogHint", &EditorShellResource::DialogHint)
            .Field("DialogShowChoices", &EditorShellResource::DialogShowChoices)
            .Field("DialogChoices", &EditorShellResource::DialogChoices)
            .Field("DialogShowConfirm", &EditorShellResource::DialogShowConfirm)
            .Field("DialogConfirm", &EditorShellResource::DialogConfirm)
            .Field("DialogConfirmDisabled", &EditorShellResource::DialogConfirmDisabled)
            .Field("DialogShowDiscard", &EditorShellResource::DialogShowDiscard)
            .Field("DialogDiscard", &EditorShellResource::DialogDiscard)
            .Field("DialogShowCancel", &EditorShellResource::DialogShowCancel)
            .Field("PreferencesShown", &EditorShellResource::PreferencesShown)
            .Field("KeyRows", &EditorShellResource::KeyRows)
            .Field("PreferencesNote", &EditorShellResource::PreferencesNote)
            .Field("ProjectSettingsShown", &EditorShellResource::ProjectSettingsShown)
            .Field("ProjectCategories", &EditorShellResource::ProjectCategories)
            .Field("ProjectSettingsRows", &EditorShellResource::ProjectSettingsRows)
            .Field("HelpShown", &EditorShellResource::HelpShown)
            .Field("HelpTopics", &EditorShellResource::HelpTopics)
            .Field("HelpLines", &EditorShellResource::HelpLines)
            .Build();
    return Descriptor;
}

namespace {

// The tab region of the bottom panel under the 3D view.
constexpr std::string_view BottomPanelTabs = "tools";

// Every action the shell screen sends; EditorSession handles each one.
const std::vector<core::StringId>& ShellActions() {
    static const std::vector<core::StringId> Names = {
        "editor.file_menu"_id,
        "editor.load_scene"_id,
        "editor.edit_menu"_id,
        "editor.create_menu"_id,
        "editor.view_menu"_id,
        "editor.visualization"_id,
        "editor.show"_id,
        "editor.window_menu"_id,
        "editor.help_menu"_id,
        "editor.play_options_menu"_id,
        "editor.snap_menu"_id,
        "editor.gizmo_move"_id,
        "editor.gizmo_rotate"_id,
        "editor.gizmo_scale"_id,
        "editor.gizmo_axes"_id,
        "editor.gizmo_snap"_id,
        "editor.save"_id,
        "editor.undo"_id,
        "editor.redo"_id,
        "editor.play_pause"_id,
        "editor.stop"_id,
        "editor.step"_id,
        "editor.capture"_id,
        "editor.record"_id,
        "editor.timeline_scrub"_id,
        "editor.timeline_scroll"_id,
        "editor.timeline_to_start"_id,
        "editor.timeline_step_back"_id,
        "editor.timeline_play"_id,
        "editor.timeline_step_forward"_id,
        "editor.timeline_to_end"_id,
        "editor.deselect"_id,
        "editor.select_entity"_id,
        "editor.toggle_children"_id,
        "editor.field_header"_id,
        "editor.field_text"_id,
        "editor.field_bool"_id,
        "editor.field_slider"_id,
        "editor.field_x"_id,
        "editor.field_y"_id,
        "editor.field_z"_id,
        "editor.field_w"_id,
        "editor.field_enum"_id,
        "editor.field_button"_id,
        "editor.frame_bar"_id,
        "editor.report_button"_id,
        "editor.drop_prefab"_id,
        "editor.content_refresh"_id,
        "editor.content_engine"_id,
        "editor.content_tile"_id,
        "editor.open_prefab"_id,
        "editor.chat_agent"_id,
        "editor.chat_mode"_id,
        "editor.chat_button"_id,
        "editor.chat_new"_id,
        "editor.chat_undo"_id,
        "editor.chat_log"_id,
        "editor.chat_input"_id,
        "editor.chat_toggle"_id,
        "editor.chat_choice_0"_id,
        "editor.chat_choice_1"_id,
        "editor.chat_choice_2"_id,
        "editor.chat_choice_3"_id,
        "editor.dialog_confirm"_id,
        "editor.dialog_cancel"_id,
        "editor.dialog_discard"_id,
        "editor.dialog_field"_id,
        "editor.dialog_choice"_id,
        "editor.add_component"_id,
        "editor.field_remove"_id,
        "editor.field_open"_id,
        "editor.value_close"_id,
        "editor.value_remove_key"_id,
        "editor.value_restore"_id,
        "editor.value_life"_id,
        "editor.value_number"_id,
        "editor.value_hex"_id,
        "editor.value_brightness"_id,
        "editor.field_key_add"_id,
        "editor.window_close"_id,
        "editor.preferences_open"_id,
        "editor.preferences_search"_id,
        "editor.key_change"_id,
        "editor.key_clear"_id,
        "editor.key_reset"_id,
        "editor.key_reset_all"_id,
        "editor.help_topic"_id,
        "editor.project_category"_id,
        "editor.project_search"_id,
        "editor.bottom_panel_hide"_id,
        "editor.bottom_panel_ai_chat"_id,
        "editor.bottom_panel_content_browser"_id,
        "editor.bottom_panel_output_log"_id,
        "editor.bottom_panel_changes"_id,
        "editor.bottom_panel_timeline"_id,
        "editor.bottom_panel_profiler"_id,
        "editor.outliner_search"_id,
        "editor.details_search"_id,
        "editor.output_log_clear"_id,
        "editor.changes_pick"_id,
        "editor.changes_save"_id,
        "editor.changes_discard"_id,
        "editor.changes_discard_all"_id,
        "editor.toggle_visibility"_id,
    };
    return Names;
}

}  // namespace

struct EditorShell::Impl {
    runtime::Runtime* Engine = nullptr;
    world::World State;
    std::unique_ptr<ui::UiWorld> Ui;
    u32 GlyphAtlasTexture = core::UiNoTexture;
    u64 UploadedGlyphAtlasRevision = 0;
    core::Vec2 PointerPixels{0.0f, 0.0f};
    bool PointerPresent = false;
    bool TextEditing = false;
    core::UiDrawList Empty;
};

EditorShell::EditorShell()
    : Self(std::make_unique<Impl>()) {}

EditorShell::~EditorShell() {
    Shutdown();
}

core::Result<void> EditorShell::Initialize(runtime::Runtime& Engine) {
    render::Renderer* Renderer = Engine.TryGetRenderer();
    if (Renderer == nullptr) {
        return core::Fail(core::ErrorCode::Refused, "the Editor shell needs the renderer");
    }
    Self->Engine = &Engine;
    Self->State.RegisterGameResource<EditorShellResource>();
    Self->Ui = std::make_unique<ui::UiWorld>(ui::UiWorldConfig{
        .Purpose = ui::UiPurpose::Editor,
        .ReadFile = [&Engine](std::string_view Path) -> core::Result<std::vector<u8>> {
            return Engine.GetVfs().ReadBytes(Path);
        },
        .ResolveImage = [Renderer](std::string_view Path) -> std::optional<ui::UiImageInfo> {
            const std::optional<render::UiImageTextureInfo> Image = Renderer->ResolveUiImage(Path);
            if (!Image) {
                return std::nullopt;
            }
            return ui::UiImageInfo{
                .BindlessTextureIndex = Image->BindlessTextureIndex,
                .SizePixels = core::Vec2{static_cast<f32>(Image->WidthPixels), static_cast<f32>(Image->HeightPixels)},
            };
        },
        .DefaultLanguage = std::string(ui::EngineContentLanguage),
    });
    ui::UiWorld& Ui = *Self->Ui;
    if (core::Result<void> Registered = ui::RegisterUi(Ui); !Registered) {
        return core::Fail(std::move(Registered).error().WithContext("Editor shell UI"));
    }
    Ui.SetGameWorld(&Self->State);
    Ui.SetActionNames(ShellActions());
    if (core::Result<void> Styles = Ui.LoadStyles(); !Styles) {
        return core::Fail(std::move(Styles).error().WithContext("Editor shell styles"));
    }
    if (core::Result<void> Language = Ui.SetLanguage(ui::EngineContentLanguage); !Language) {
        return core::Fail(std::move(Language).error().WithContext("Editor shell strings"));
    }
    core::Result<std::string> Screen = Engine.GetVfs().ReadText(EditorShellScreen);
    if (!Screen) {
        return core::Fail(std::move(Screen).error().WithContext(EditorShellScreen));
    }
    std::optional<core::Json> Parsed = core::Json::Parse(*Screen);
    if (!Parsed.has_value()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("'{}' is not JSON", EditorShellScreen));
    }
    if (core::Result<void> Opened = Ui.OpenScreen(EditorShellScreen, *Parsed); !Opened) {
        return core::Fail(std::move(Opened).error().WithContext(EditorShellScreen));
    }
    const ui::UiGlyphAtlasInfo Atlas = Ui.GetGlyphAtlas();
    Self->GlyphAtlasTexture = Renderer->CreateUiTexture(Atlas.WidthPixels, Atlas.HeightPixels);
    Ui.SetGlyphAtlasTexture(Self->GlyphAtlasTexture);
    Self->UploadedGlyphAtlasRevision = 0;
    return {};
}

void EditorShell::Shutdown() {
    if (Self->Engine != nullptr && Self->GlyphAtlasTexture != core::UiNoTexture) {
        if (render::Renderer* Renderer = Self->Engine->TryGetRenderer(); Renderer != nullptr) {
            Renderer->DestroyUiTexture(Self->GlyphAtlasTexture);
        }
    }
    Self->GlyphAtlasTexture = core::UiNoTexture;
    Self->Ui.reset();
    Self->Engine = nullptr;
}

EditorShellResource& EditorShell::GetResource() noexcept {
    return *Self->State.TryGetResource<EditorShellResource>();
}

std::vector<ui::UiRequestedAction> EditorShell::HandleInput(const platform::InputFrame& Input) {
    if (Self->Ui == nullptr) {
        return {};
    }
    platform::Platform& Window = Self->Engine->GetPlatform();
    const render::Renderer& Renderer = *Self->Engine->TryGetRenderer();
    // The pointer comes in window points; the shell lays out in the render target's pixels.
    const f32 ScaleX = Window.GetWindowWidth() > 0
        ? static_cast<f32>(Renderer.GetTargetWidth()) / static_cast<f32>(Window.GetWindowWidth())
        : 1.0f;
    const f32 ScaleY = Window.GetWindowHeight() > 0
        ? static_cast<f32>(Renderer.GetTargetHeight()) / static_cast<f32>(Window.GetWindowHeight())
        : 1.0f;
    using platform::KeyCode;
    Self->PointerPresent = !Window.IsMouseLocked();
    Self->PointerPixels = core::Vec2{Input.PointerPosition.x * ScaleX, Input.PointerPosition.y * ScaleY};
    const bool Pressed = Input.WasKeyPressed(KeyCode::MouseLeft);
    ui::UiInput Frame{
        .PointerPresent = Self->PointerPresent,
        .PointerPixels = Self->PointerPixels,
        .PointerPressed = Pressed,
        .PointerDown = Input.IsKeyDown(KeyCode::MouseLeft),
        .PointerReleased = Input.WasKeyReleased(KeyCode::MouseLeft),
        .WheelSteps = Self->PointerPresent ? Input.ScrollDelta : 0.0f,
    };
    if (Self->TextEditing) {
        runtime::TakeUiTextInput(Window, Frame);
    }
    const ui::UiInputUse Used = Self->Ui->HandleInput(Frame);
    if (Used.TextEditing || Self->TextEditing) {
        const core::Vec2 ToWindow{1.0f / std::max(ScaleX, 0.001f), 1.0f / std::max(ScaleY, 0.001f)};
        Window.SetTextInput(runtime::MakeTextInputRequest(Used, ToWindow));
    }
    Self->TextEditing = Used.TextEditing;
    if (Used.CopiedText.has_value()) {
        Window.SetClipboardText(*Used.CopiedText);
    }
    return Used.Actions;
}

bool EditorShell::IsEditingText() const noexcept {
    return Self->TextEditing;
}

void EditorShell::Update(f64 DeltaSec, u32 Width, u32 Height) {
    if (Self->Ui == nullptr) {
        return;
    }
    ui::UiWorld& Ui = *Self->Ui;
    // One shell pixel is one display pixel at every window size.
    if (auto* Scale = Ui.GetWorld().TryGetResource<ui::UiScale>(); Scale != nullptr) {
        Scale->ReferenceWidthPixels = static_cast<f32>(std::max(Width, 1u));
        Scale->ReferenceHeightPixels = static_cast<f32>(std::max(Height, 1u));
    }
    if (!Ui.Update(
            ui::UiFrameOptions{
                .DeltaSec = DeltaSec,
                .DisplayWidthPixels = Width,
                .DisplayHeightPixels = Height,
                .ImageRevision = Self->Engine->GetAssetManager().GetManifestRevision()
            }
        )) {
        return;
    }
    if (const ui::UiGlyphAtlasInfo Atlas = Ui.GetGlyphAtlas(); Atlas.Revision != Self->UploadedGlyphAtlasRevision) {
        if (Self->Engine->TryGetRenderer()->UploadUiTexture(Self->GlyphAtlasTexture, Atlas.Pixels)) {
            Self->UploadedGlyphAtlasRevision = Atlas.Revision;
        } else {
            PLANA_LOG_WARN("Editor shell glyph atlas upload failed: new glyphs draw blank until the next frame");
        }
    }
}

const core::UiDrawList& EditorShell::GetDrawList() const noexcept {
    return Self->Ui != nullptr ? Self->Ui->GetDrawList() : Self->Empty;
}

void EditorShell::SetTexture(core::StringId Name, ui::UiImageInfo Texture) {
    if (Self->Ui != nullptr) {
        Self->Ui->SetTexture(Name, Texture);
    }
}

void EditorShell::SetDrawing(core::StringId Name, ui::UiDrawing Drawing) {
    if (Self->Ui != nullptr) {
        Self->Ui->SetDrawing(Name, std::move(Drawing));
    }
}

void EditorShell::EditText(std::string_view Name, std::string Text) {
    if (Self->Ui != nullptr && !Self->Ui->EditText(Name, std::move(Text))) {
        PLANA_LOG_WARN("The Editor has no text field named '{}'", Name);
    }
}

namespace {

// How far, in display pixels, the node named Name can scroll down and how far it is scrolled.
std::optional<std::pair<f32, f32>> FindScroll(const world::World& Shell, std::string_view Name) {
    const world::EntityId Node = Shell.FindEntityByName(Name);
    const auto* Placed = Node.IsValid() ? Shell.TryGet<ui::NodeRuntimeComponent>(Node) : nullptr;
    const auto* Scroll = Node.IsValid() ? Shell.TryGet<ui::ScrollPositionComponent>(Node) : nullptr;
    if (Placed == nullptr || Scroll == nullptr) {
        return std::nullopt;
    }
    const f32 Visible = Placed->SizePixels.y - Placed->BorderPixels.y - Placed->BorderPixels.w;
    return std::pair{std::max(Placed->ContentSizePixels.y - Visible, 0.0f), Scroll->OffsetPixels.y};
}

}  // namespace

bool EditorShell::IsScrolledToEnd(std::string_view Name) const {
    if (Self->Ui == nullptr) {
        return false;
    }
    // A few pixels short of the end still counts, so one new line keeps following.
    constexpr f32 NearEndPixels = 40.0f;
    const auto Found = FindScroll(Self->Ui->GetWorld(), Name);
    return Found.has_value() && Found->second >= Found->first - NearEndPixels;
}

void EditorShell::ScrollToEnd(std::string_view Name) {
    if (Self->Ui == nullptr) {
        return;
    }
    world::World& Shell = Self->Ui->GetWorld();
    if (const auto Found = FindScroll(Shell, Name); Found.has_value()) {
        Shell.Get<ui::ScrollPositionComponent>(Shell.FindEntityByName(Name)).OffsetPixels.y = Found->first;
    }
}

void EditorShell::ScrollIntoView(std::string_view Name, f32 TopPixels, f32 BottomPixels) {
    const std::optional<ui::UiNodeRect> Node = FindNode(Name);
    if (!Node.has_value()) {
        return;
    }
    world::World& Shell = Self->Ui->GetWorld();
    if (auto* const Scroll = Shell.TryGet<ui::ScrollPositionComponent>(Shell.FindEntityByName(Name))) {
        Scroll->OffsetPixels.y =
            std::min(std::max(Scroll->OffsetPixels.y, BottomPixels - Node->SizePixels.y), TopPixels);
    }
}

void EditorShell::MoveNode(std::string_view Name, std::string_view Parent) {
    if (Self->Ui == nullptr) {
        return;
    }
    world::World& Shell = Self->Ui->GetWorld();
    const world::EntityId Node = Shell.FindEntityByName(Name);
    const world::EntityId NewParent = Shell.FindEntityByName(Parent);
    if (const auto* const Now = std::as_const(Shell).TryGet<world::ChildOfComponent>(Node);
        Now != nullptr && NewParent.IsValid() && Shell.Resolve(Now->Parent) != NewParent) {
        Shell.AddOrReplace<world::ChildOfComponent>(Node, world::ChildOfComponent{.Parent = Shell.MakeRef(NewParent)});
    }
}

void EditorShell::ScrollToStart(std::string_view Name) {
    ScrollIntoView(Name, 0.0f, 0.0f);
}

std::string EditorShell::DescribeMenuItem(const EditorMenuItem& Item) const {
    const auto* const Table = Self->Ui != nullptr ? Self->Ui->GetWorld().TryGetResource<ui::UiStringTable>() : nullptr;
    if (Table == nullptr) {
        return Item.Text;
    }
    const auto Found = Table->Strings.find(core::StringId::FromText(Item.Label));
    std::string Label = Found != Table->Strings.end() ? Found->second : Item.Label;
    constexpr std::string_view TextArgument = "{text}";
    if (const usize At = Label.find(TextArgument); At != std::string::npos) {
        Label.replace(At, TextArgument.size(), Item.Text);
    }
    return Label;
}

std::optional<core::Vec2> EditorShell::GetPointer() const noexcept {
    return Self->PointerPresent ? std::optional<core::Vec2>(Self->PointerPixels) : std::nullopt;
}

std::optional<ui::UiNodeRect> EditorShell::FindNode(std::string_view Name) const {
    return Self->Ui != nullptr ? Self->Ui->FindNodeRect(Name) : std::nullopt;
}

core::StringId EditorShell::GetSelectedTab(std::string_view Name) const {
    if (Self->Ui == nullptr) {
        return {};
    }
    const world::World& Shell = Self->Ui->GetWorld();
    const auto* Tabs = Shell.TryGet<ui::TabsComponent>(Shell.FindEntityByName(Name));
    return Tabs != nullptr ? Tabs->Selected : core::StringId{};
}

void EditorShell::SelectPage(std::string_view Page) {
    if (Self->Ui == nullptr) {
        return;
    }
    world::World& Shell = Self->Ui->GetWorld();
    const world::EntityId PageEntity = Shell.FindEntityByName(Page);
    const auto* Tab = PageEntity.IsValid() ? Shell.TryGet<ui::TabPageComponent>(PageEntity) : nullptr;
    const auto* Parent = PageEntity.IsValid() ? Shell.TryGet<world::ChildOfComponent>(PageEntity) : nullptr;
    if (Tab == nullptr || Parent == nullptr) {
        return;
    }
    const world::EntityId Region = Shell.Resolve(Parent->Parent);
    if (auto* Tabs = Shell.TryGet<ui::TabsComponent>(Region); Tabs != nullptr) {
        Tabs->Selected = Tab->Name;
    }
    if (Region == Shell.FindEntityByName(BottomPanelTabs)) {
        GetResource().BottomPanelShown = true;
    }
}

bool EditorShell::RunLayoutAction(const ui::UiRequestedAction& Action) {
    static constexpr std::array<std::pair<core::StringId, std::string_view>, 6> PanelButtons = {{
        {"editor.bottom_panel_ai_chat"_id, "page_ai_chat"},
        {"editor.bottom_panel_content_browser"_id, "page_content_browser"},
        {"editor.bottom_panel_output_log"_id, "page_output_log"},
        {"editor.bottom_panel_changes"_id, "page_changes"},
        {"editor.bottom_panel_timeline"_id, "page_timeline"},
        {"editor.bottom_panel_profiler"_id, "page_profiler"},
    }};
    EditorShellResource& State = GetResource();
    if (Action.Action == "editor.bottom_panel_hide"_id) {
        State.BottomPanelShown = false;
        return true;
    }
    for (const auto& [Name, Page] : PanelButtons) {
        if (Action.Action != Name) {
            continue;
        }
        SelectPage(Page);
        return true;
    }
    return false;
}

bool EditorShell::IsMenuOpen() const noexcept {
    if (Self->Ui == nullptr) {
        return false;
    }
    bool Open = false;
    Self->Ui->GetWorld().Each<ui::MenuRuntimeComponent>([&Open](world::EntityId, const ui::MenuRuntimeComponent& Menu) {
        Open = Open || Menu.Open;
    });
    return Open;
}

}  // namespace plana::editor

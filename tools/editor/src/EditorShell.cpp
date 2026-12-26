#include "EditorShell.h"

#include <algorithm>
#include <array>
#include <format>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "AiChatPanel.h"
#include "ChangesPanel.h"
#include "ContentBrowser.h"
#include "DetailsPanel.h"
#include "DialogPanel.h"
#include "EnvironmentMixerPanel.h"
#include "FieldRows.h"
#include "HelpPanel.h"
#include "OutlinerPanel.h"
#include "OutputLogPanel.h"
#include "PerformancePanel.h"
#include "PreferencesPanel.h"
#include "ProjectSettingsPanel.h"
#include "ShellPanel.h"
#include "TimelinePanel.h"
#include "ValueEditor.h"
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
                                                       .Field("Icon", &EditorMenuItem::Icon)
                                                       .Field("Label", &EditorMenuItem::Label)
                                                       .Field("Text", &EditorMenuItem::Text)
                                                       .Field("Keys", &EditorMenuItem::Keys)
                                                       .Field("Checked", &EditorMenuItem::Checked)
                                                       .Field("GroupStart", &EditorMenuItem::GroupStart)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& EditorShellResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EditorShellResource>("What the Editor shell screen shows")
            .Field("FileMenu", &EditorShellResource::FileMenu)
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
            .Field("StopDisabled", &EditorShellResource::StopDisabled)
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
            .Field("StepBackKeys", &EditorShellResource::StepBackKeys)
            .Field("PlayState", &EditorShellResource::PlayState)
            .Field("PlayStateStyle", &EditorShellResource::PlayStateStyle)
            .Field("Status", &EditorShellResource::Status)
            .Field("GitStatus", &EditorShellResource::GitStatus)
            .Field("GitCheckout", &EditorShellResource::GitCheckout)
            .Field("GitStatusStyle", &EditorShellResource::GitStatusStyle)
            .Field("GitIconStyle", &EditorShellResource::GitIconStyle)
            .Field("ViewportHint", &EditorShellResource::ViewportHint)
            .Field("ViewportHintStyle", &EditorShellResource::ViewportHintStyle)
            .Field("ViewportFrame", &EditorShellResource::ViewportFrame)
            .Field("HelpKeys", &EditorShellResource::HelpKeys)
            .Field("ReleaseKeys", &EditorShellResource::ReleaseKeys)
            .Field("ImmersiveKeys", &EditorShellResource::ImmersiveKeys)
            .Field("Immersive", &EditorShellResource::Immersive)
            .Field("BottomPanelShown", &EditorShellResource::BottomPanelShown)
            .Field("StatusButtonsShown", &EditorShellResource::StatusButtonsShown)
            .Field("FileProblems", &EditorShellResource::FileProblems)
            .Field("FileProblemsShown", &EditorShellResource::FileProblemsShown)
            .Build();
    return Descriptor;
}

namespace {

// The tab region of the bottom panel under the 3D view.
constexpr std::string_view BottomPanelTabs = "tools";

// Every panel, drawn in this order over the shell.
std::span<const ShellPanel> GetPanels() {
    static const std::array Panels = {
        AiChatPanel::DescribePanel(),
        PerformancePanel::DescribePanel(),
        ContentBrowserPanel::DescribePanel(),
        OutputLogPanel::DescribePanel(),
        ChangesPanel::DescribePanel(),
        TimelinePanel::DescribePanel(),
        OutlinerPanel::DescribePanel(),
        DetailsPanel::DescribePanel(),
        EnvironmentMixerPanel::DescribePanel(),
        PreferencesPanel::DescribePanel(),
        ProjectSettingsPanel::DescribePanel(),
        ValueEditor::DescribePanel(),
        HelpPanel::DescribePanel(),
        // Last, so a question is over every window.
        DialogPanel::DescribePanel(),
    };
    return Panels;
}

// Every action the shell, its panels and their field rows send; EditorSession handles each one.
std::vector<core::StringId> ListActions() {
    std::vector<core::StringId> Names = {
        "editor.file_menu"_id,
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
        "editor.drop_prefab"_id,
        "editor.bottom_panel_hide"_id,
        "editor.bottom_panel_ai_chat"_id,
        "editor.bottom_panel_content_browser"_id,
        "editor.bottom_panel_output_log"_id,
        "editor.bottom_panel_changes"_id,
        "editor.bottom_panel_timeline"_id,
        "editor.bottom_panel_profiler"_id,
        "editor.details_search"_id,
    };
    std::ranges::copy(FieldRowActions, std::back_inserter(Names));
    for (const ShellPanel& Panel : GetPanels()) {
        std::ranges::copy(Panel.Actions, std::back_inserter(Names));
    }
    return Names;
}

// shell.ui.json with the entities of every panel's screen after its own.
core::Result<core::Json> ReadShellScreen(const platform::VirtualFileSystem& Vfs) {
    core::Result<core::Json> Shell = Vfs.ReadJson(EditorShellScreen);
    if (!Shell) {
        return Shell;
    }
    const std::string_view ChildOf = world::ChildOfComponent::DescribeType().Name;
    core::Json& Entities = (*Shell)["entities"];
    for (const ShellPanel& Panel : GetPanels()) {
        const core::Result<core::Json> Screen = Vfs.ReadJson(Panel.Screen);
        if (!Screen) {
            return Screen;
        }
        for (core::Json Entity : (*Screen)["entities"].Elements()) {
            if (core::Json& Components = Entity["components"]; !Components.Contains(ChildOf)) {
                Components[ChildOf] = core::Json{{"parent", std::string(Panel.Parent)}};
            }
            Entities.PushBack(std::move(Entity));
        }
    }
    return Shell;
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
    core::Vec2 PixelsPerPoint{1.0f, 1.0f};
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
    for (const ShellPanel& Panel : GetPanels()) {
        Panel.RegisterResource(Self->State);
    }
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
        .DefaultLanguage = std::string(Languages.front().first),
    });
    ui::UiWorld& Ui = *Self->Ui;
    if (core::Result<void> Registered = ui::RegisterUi(Ui); !Registered) {
        return core::Fail(std::move(Registered).error().WithContext("Editor shell UI"));
    }
    Ui.SetGameWorld(&Self->State);
    Ui.SetActionNames(ListActions());
    if (core::Result<void> Styles = Ui.LoadStyles(); !Styles) {
        return core::Fail(std::move(Styles).error().WithContext("Editor shell styles"));
    }
    if (core::Result<void> Language = Ui.SetLanguage(Languages.front().first); !Language) {
        return core::Fail(std::move(Language).error().WithContext("Editor shell strings"));
    }
    const core::Result<core::Json> Screen = ReadShellScreen(Engine.GetVfs());
    if (!Screen) {
        return core::Fail(Screen.error().WithContext("Editor shell"));
    }
    if (core::Result<void> Opened = Ui.OpenScreen(EditorShellScreen, *Screen); !Opened) {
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

world::World& EditorShell::GetState() noexcept {
    return Self->State;
}

void EditorShell::ReadPointer(const platform::InputFrame& Input) {
    const platform::Platform& Window = Self->Engine->GetPlatform();
    const render::Renderer& Renderer = *Self->Engine->TryGetRenderer();
    // The pointer comes in window points; the shell lays out in the render target's pixels.
    Self->PixelsPerPoint = {
        Window.GetWindowWidth() > 0
            ? static_cast<f32>(Renderer.GetTargetWidth()) / static_cast<f32>(Window.GetWindowWidth())
            : 1.0f,
        Window.GetWindowHeight() > 0
            ? static_cast<f32>(Renderer.GetTargetHeight()) / static_cast<f32>(Window.GetWindowHeight())
            : 1.0f,
    };
    Self->PointerPresent = !Window.IsMouseLocked() && Input.PointerPosition.has_value();
    Self->PointerPixels = Input.PointerPosition.value_or(core::Vec2{0.0f, 0.0f}) * Self->PixelsPerPoint;
}

std::vector<ui::UiRequestedAction> EditorShell::HandleInput(const platform::InputFrame& Input) {
    if (Self->Ui == nullptr) {
        return {};
    }
    platform::Platform& Window = Self->Engine->GetPlatform();
    using platform::KeyCode;
    ui::UiInput Frame = runtime::MakeUiPointerInput(Input, GetPointer());
    Frame.UpPressed = Input.WasKeyPressed(KeyCode::Up);
    Frame.DownPressed = Input.WasKeyPressed(KeyCode::Down);
    Frame.LeftPressed = Input.WasKeyPressed(KeyCode::Left);
    Frame.RightPressed = Input.WasKeyPressed(KeyCode::Right);
    Frame.ConfirmPressed = Input.WasKeyPressed(KeyCode::Enter);
    Frame.CancelPressed = Input.WasKeyPressed(KeyCode::Escape);
    if (Self->TextEditing) {
        runtime::TakeUiTextInput(Window, Frame);
    }
    const ui::UiInputUse Used = Self->Ui->HandleInput(Frame);
    if (Used.TextEditing || Self->TextEditing) {
        const core::Vec2 ToWindow = 1.0f / glm::max(Self->PixelsPerPoint, 0.001f);
        Window.SetTextInput(runtime::MakeTextInputRequest(Used, ToWindow));
    }
    Self->TextEditing = Used.TextEditing;
    if (Used.CopiedText.has_value()) {
        Window.SetClipboardText(*Used.CopiedText);
    }
    return Used.Actions;
}

bool EditorShell::IsHeld(std::string_view Name) const {
    if (Self->Ui == nullptr) {
        return false;
    }
    const world::World& Shell = Self->Ui->GetWorld();
    const auto* const Pointer = Shell.TryGet<ui::InteractionRuntimeComponent>(Shell.FindEntityByName(Name));
    return Pointer != nullptr && Pointer->Value == ui::UiInteraction::Pressed;
}

bool EditorShell::IsEditingText() const noexcept {
    return Self->TextEditing;
}

bool EditorShell::HoldsText() const {
    if (Self->Ui == nullptr || !Self->TextEditing) {
        return false;
    }
    const world::World& Shell = Self->Ui->GetWorld();
    const auto* const Focus = Shell.TryGetResource<ui::InputFocus>();
    const auto* const Field =
        Focus != nullptr ? Shell.TryGet<ui::TextInputComponent>(Shell.Resolve(Focus->Focused)) : nullptr;
    return Field != nullptr && !Field->Text.empty();
}

bool EditorShell::IsPointerOn(std::string_view Name) const {
    const std::optional<ui::UiNodeRect> Node = FindNode(Name);
    const std::optional<core::Vec2> Pointer = GetPointer();
    if (!Node.has_value() || !Pointer.has_value()) {
        return false;
    }
    const core::Vec2 Local = *Pointer - Node->MinPixels;
    return Local.x >= 0.0f && Local.y >= 0.0f && Local.x < Node->SizePixels.x && Local.y < Node->SizePixels.y;
}

std::vector<ui::UiRequestedAction> EditorShell::FinishTyping() {
    if (Self->Ui == nullptr || !Self->TextEditing) {
        return {};
    }
    Self->Ui->GetWorld().TryGetResource<ui::InputFocus>()->Focused = {};
    const ui::UiInputUse Used =
        Self->Ui->HandleInput({.PointerPresent = Self->PointerPresent, .PointerPixels = Self->PointerPixels});
    Self->TextEditing = Used.TextEditing;
    Self->Engine->GetPlatform().SetTextInput(runtime::MakeTextInputRequest(Used, core::Vec2{1.0f}));
    return Used.Actions;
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

void EditorShell::EditText(std::string_view Name, std::optional<std::string> Text) {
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
    return std::pair{Placed->ScrollReachPixels().y, Scroll->OffsetPixels.y};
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

f32 EditorShell::GetScrollPixels(std::string_view Name) const {
    const auto Found = Self->Ui != nullptr ? FindScroll(Self->Ui->GetWorld(), Name) : std::nullopt;
    return Found.has_value() ? Found->second : 0.0f;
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

core::Result<void> EditorShell::SetLanguage(std::string_view Language) {
    return Self->Ui != nullptr ? Self->Ui->SetLanguage(Language) : core::Result<void>{};
}

std::string_view EditorShell::GetLanguage() const {
    const auto* const Locale = Self->Ui != nullptr ? Self->Ui->GetWorld().TryGetResource<ui::UiLocale>() : nullptr;
    return Locale != nullptr ? std::string_view(Locale->Language) : Languages.front().first;
}

std::string EditorShell::Translate(
    std::string_view Key,
    std::initializer_list<std::pair<std::string_view, core::Json>> Args
) const {
    if (Self->Ui == nullptr) {
        return std::string(Key);
    }
    ui::UiTextArgs Named;
    for (const auto& [Name, Value] : Args) {
        Named.Set(Name, Value);
    }
    return Self->Ui->GetText(core::StringId::FromText(Key), Named);
}

std::string EditorShell::DescribeMenuItem(const EditorMenuItem& Item) const {
    return Translate(Item.Label, {{"text", Item.Text}});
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
    Self->Ui->GetWorld().Each<ui::DropdownRuntimeComponent>(
        [&Open](world::EntityId, const ui::DropdownRuntimeComponent& Dropdown) {
            Open = Open || Dropdown.Open;
        }
    );
    return Open;
}

}  // namespace plana::editor

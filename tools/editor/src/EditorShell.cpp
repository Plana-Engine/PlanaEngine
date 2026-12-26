#include "EditorShell.h"

#include <algorithm>
#include <array>
#include <format>
#include <functional>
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
#include "EditorLayout.h"
#include "EnvironmentMixerPanel.h"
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
                                                       .Field("Disabled", &EditorMenuItem::Disabled)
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
            .Field("SelectedMenu", &EditorShellResource::SelectedMenu)
            .Field("ContentMenu", &EditorShellResource::ContentMenu)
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
            .Field("StatusStyle", &EditorShellResource::StatusStyle)
            .Field("GitStatus", &EditorShellResource::GitStatus)
            .Field("GitCheckout", &EditorShellResource::GitCheckout)
            .Field("GitStatusStyle", &EditorShellResource::GitStatusStyle)
            .Field("GitIconStyle", &EditorShellResource::GitIconStyle)
            .Field("ViewportHint", &EditorShellResource::ViewportHint)
            .Field("ViewportHintStyle", &EditorShellResource::ViewportHintStyle)
            .Field("ViewportFrame", &EditorShellResource::ViewportFrame)
            .Field("HelpKeys", &EditorShellResource::HelpKeys)
            .Field("ReleaseKeys", &EditorShellResource::ReleaseKeys)
            .Field("PauseKeys", &EditorShellResource::PauseKeys)
            .Field("WindowLeft", &EditorShellResource::WindowLeft)
            .Field("WindowTop", &EditorShellResource::WindowTop)
            .Field("ImmersiveKeys", &EditorShellResource::ImmersiveKeys)
            .Field("Immersive", &EditorShellResource::Immersive)
            .Field("BottomPanelShown", &EditorShellResource::BottomPanelShown)
            .Field("StatusButtonsShown", &EditorShellResource::StatusButtonsShown)
            .Field("Dragged", &EditorShellResource::Dragged)
            .Field("DraggedLeft", &EditorShellResource::DraggedLeft)
            .Field("DraggedTop", &EditorShellResource::DraggedTop)
            .Field("DraggedShown", &EditorShellResource::DraggedShown)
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

// Each panel a splitter resizes: its name and the length it changes.
void EachSplitPanel(world::World& Shell, const std::function<void(const std::string&, ui::UiLength&)>& Visit) {
    Shell.Each<ui::SplitterComponent, world::ChildOfComponent>(
        [&](world::EntityId, const ui::SplitterComponent& Splitter, const world::ChildOfComponent& Child) {
            const world::EntityId Panel = Shell.Resolve(Splitter.Target);
            const auto* const Name = Shell.TryGet<world::NameComponent>(Panel);
            const auto* const Row = Shell.TryGet<ui::NodeComponent>(Shell.Resolve(Child.Parent));
            auto* const Node = Shell.TryGet<ui::NodeComponent>(Panel);
            if (Name != nullptr && Row != nullptr && Node != nullptr) {
                Visit(Name->Name, Row->FlexDirection == ui::UiFlexDirection::Row ? Node->Width : Node->Height);
            }
        }
    );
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
    std::optional<std::string> Dragged;
    core::UiDrawList Empty;

    // The component of the field being typed in.
    template <typename ComponentType>
    [[nodiscard]] const ComponentType* FindTyped() const {
        if (Ui == nullptr || !TextEditing) {
            return nullptr;
        }
        const world::World& Shell = Ui->GetWorld();
        const world::EntityId Focused = Shell.Resolve(Shell.TryGetResource<ui::InputFocus>()->Focused);
        return Focused.IsValid() ? Shell.TryGet<ComponentType>(Focused) : nullptr;
    }
};

EditorShell::EditorShell()
    : Self(std::make_unique<Impl>()) {}

EditorShell::~EditorShell() {
    Shutdown();
}

core::Result<void> EditorShell::Initialize(runtime::Runtime& Engine, std::vector<core::StringId> ActionNames) {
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
        .ResolveImage =
            [&Engine](std::string_view Path) {
                return Engine.ResolveUiImage(Path);
            },
        .DefaultLanguage = std::string(Languages.front().first),
    });
    ui::UiWorld& Ui = *Self->Ui;
    if (core::Result<void> Registered = ui::RegisterUi(Ui); !Registered) {
        return core::Fail(std::move(Registered).error().WithContext("Editor shell UI"));
    }
    Ui.SetGameWorld(&Self->State);
    Ui.SetActionNames(std::move(ActionNames));
    const core::Result<std::string> WrongStyles = Ui.LoadStyles();
    if (!WrongStyles) {
        return core::Fail(WrongStyles.error().WithContext("Editor shell styles"));
    }
    if (!WrongStyles->empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "Editor shell styles: " + *WrongStyles);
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
    if (render::Renderer* const Renderer = Engine.TryGetRenderer(); Renderer != nullptr) {
        const ui::UiGlyphAtlasInfo Atlas = Ui.GetGlyphAtlas();
        Self->GlyphAtlasTexture = Renderer->CreateUiTexture(Atlas.WidthPixels, Atlas.HeightPixels);
    }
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
    const core::Vec2 DisplayPixels = Self->Engine->GetDisplaySizePixels();
    // The pointer comes in window points; the shell lays out in the render target's pixels.
    Self->PixelsPerPoint = {
        Window.GetWindowWidth() > 0 ? DisplayPixels.x / static_cast<f32>(Window.GetWindowWidth()) : 1.0f,
        Window.GetWindowHeight() > 0 ? DisplayPixels.y / static_cast<f32>(Window.GetWindowHeight()) : 1.0f,
    };
    Self->PointerPresent = !Window.IsMouseLocked() && Input.PointerPosition.has_value();
    Self->PointerPixels = Input.PointerPosition.value_or(core::Vec2{0.0f, 0.0f}) * Self->PixelsPerPoint;
}

void EditorShell::LeavePointer() {
    if (Self->Ui != nullptr) {
        Self->Ui->HandleInput({});
    }
}

std::vector<ui::UiRequestedAction> EditorShell::HandleInput(const platform::InputFrame& Input) {
    if (Self->Ui == nullptr) {
        return {};
    }
    platform::Platform& Window = Self->Engine->GetPlatform();
    using platform::KeyCode;
    ui::UiInput Frame = runtime::MakeUiPointerInput(Input, TryGetPointer());
    Frame.UpPressed = Input.WasKeyPressed(KeyCode::Up);
    Frame.DownPressed = Input.WasKeyPressed(KeyCode::Down);
    Frame.LeftPressed = Input.WasKeyPressed(KeyCode::Left);
    Frame.RightPressed = Input.WasKeyPressed(KeyCode::Right);
    Frame.ConfirmPressed = Input.WasKeyPressed(KeyCode::Enter);
    Frame.CancelPressed = Input.WasKeyPressed(KeyCode::Escape);
    if (Self->TextEditing) {
        runtime::TakeUiTextInput(Window, Frame);
    }
    const ui::UiInputResult Used = Self->Ui->HandleInput(Frame);
    if (Used.TextEditing || Self->TextEditing) {
        const core::Vec2 ToWindow = 1.0f / glm::max(Self->PixelsPerPoint, 0.001f);
        Window.SetTextInput(runtime::MakeTextInputState(Used, ToWindow));
    }
    Self->TextEditing = Used.TextEditing;
    Self->Dragged = Used.Dragged;
    if (Used.CopiedText.has_value()) {
        Window.SetClipboardText(*Used.CopiedText);
    }
    return Used.Actions;
}

const std::optional<std::string>& EditorShell::GetDragged() const noexcept {
    return Self->Dragged;
}

f32 EditorShell::GetScale() const {
    const auto* const Scale =
        Self->Ui != nullptr ? std::as_const(Self->Ui->GetWorld()).TryGetResource<ui::UiScale>() : nullptr;
    return Scale != nullptr ? Scale->Factor : 1.0f;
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
    const auto* const Field = Self->FindTyped<ui::TextInputComponent>();
    return Field != nullptr && !Field->Text.empty();
}

bool EditorShell::HasUndoneTyping() const {
    const auto* const State = Self->FindTyped<ui::TextInputRuntimeComponent>();
    return State != nullptr && !State->RedoStates.empty();
}

bool EditorShell::IsPointerOn(std::string_view Name) const {
    const std::optional<ui::UiNodeRect> Node = FindNode(Name);
    const std::optional<core::Vec2> Pointer = TryGetPointer();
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
    const ui::UiInputResult Used =
        Self->Ui->HandleInput({.PointerPresent = Self->PointerPresent, .PointerPixels = Self->PointerPixels});
    Self->TextEditing = Used.TextEditing;
    Self->Engine->GetPlatform().SetTextInput(runtime::MakeTextInputState(Used, core::Vec2{1.0f}));
    return Used.Actions;
}

void EditorShell::Update(f64 DeltaSec) {
    if (Self->Ui == nullptr) {
        return;
    }
    ui::UiWorld& Ui = *Self->Ui;
    const core::Vec2 DisplayPixels = Self->Engine->GetDisplaySizePixels();
    // The shell is as large as the desktop's other programs at every window size.
    if (auto* Scale = Ui.GetWorld().TryGetResource<ui::UiScale>(); Scale != nullptr) {
        Scale->ReferenceWidthPixels = std::max(DisplayPixels.x, 1.0f);
        Scale->ReferenceHeightPixels = std::max(DisplayPixels.y, 1.0f);
        Scale->UserScale = Self->Engine->GetPlatform().GetDisplayScale();
    }
    const core::Result<void> Updated = Ui.Update(
        ui::UiFrameOptions{
            .DeltaSec = DeltaSec,
            .DisplayWidthPixels = static_cast<u32>(DisplayPixels.x),
            .DisplayHeightPixels = static_cast<u32>(DisplayPixels.y),
            .ImageRevision = Self->Engine->GetAssetManager().GetManifestRevision()
        }
    );
    if (!Updated) {
        PLANA_LOG_ERROR("Editor UI: {}", Updated.error().Message);
        return;
    }
    render::Renderer* const Renderer = Self->Engine->TryGetRenderer();
    if (const ui::UiGlyphAtlasInfo Atlas = Ui.GetGlyphAtlas();
        Renderer != nullptr && Atlas.Revision != Self->UploadedGlyphAtlasRevision) {
        if (Renderer->UploadUiTexture(Self->GlyphAtlasTexture, Atlas.Pixels)) {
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

[[nodiscard]] ui::TextInputComponent* FindField(ui::UiWorld* Ui, std::string_view Name) {
    world::World* const Shell = Ui != nullptr ? &Ui->GetWorld() : nullptr;
    const world::EntityId Field = Shell != nullptr ? Shell->FindEntityByName(Name) : world::EntityId{};
    return Field.IsValid() ? Shell->TryGet<ui::TextInputComponent>(Field) : nullptr;
}

}  // namespace

void EditorShell::AddFieldLine(std::string_view Name, std::string_view Line) {
    if (ui::TextInputComponent* const Input = FindField(Self->Ui.get(), Name)) {
        Input->Text += (Input->Text.empty() ? "" : "\n") + std::string(Line);
    }
}

std::string EditorShell::GetFieldText(std::string_view Name) const {
    const ui::TextInputComponent* const Input = FindField(Self->Ui.get(), Name);
    return Input != nullptr ? Input->Text : std::string();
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

std::optional<core::Vec2> EditorShell::TryGetPointer() const noexcept {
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

void EditorShell::SaveLayout(EditorLayout& Layout) const {
    if (Self->Ui == nullptr) {
        return;
    }
    world::World& Shell = Self->Ui->GetWorld();
    Layout.PanelSizes.clear();
    EachSplitPanel(Shell, [&Layout](const std::string& Name, const ui::UiLength& Size) {
        if (Size.Kind == ui::UiLength::Unit::Px) {
            Layout.PanelSizes.emplace(Name, Size.Value);
        }
    });
    Layout.SelectedTabs.clear();
    Shell.Each<ui::TabsComponent, world::NameComponent>(
        [&Layout](world::EntityId, const ui::TabsComponent& Tabs, const world::NameComponent& Name) {
            Layout.SelectedTabs.emplace(Name.Name, Tabs.Selected.GetText());
        }
    );
    Layout.BottomPanelShown = Self->State.TryGetResource<EditorShellResource>()->BottomPanelShown;
}

void EditorShell::RestoreLayout(const EditorLayout& Layout) {
    if (Self->Ui == nullptr) {
        return;
    }
    world::World& Shell = Self->Ui->GetWorld();
    EachSplitPanel(Shell, [&Layout](const std::string& Name, ui::UiLength& Size) {
        if (const auto Kept = Layout.PanelSizes.find(Name); Kept != Layout.PanelSizes.end()) {
            Size = ui::UiLength::Px(Kept->second);
        }
    });
    // By the pages there are, so a tab that is gone leaves the starting one selected.
    Shell.Each<ui::TabPageComponent, world::ChildOfComponent>(
        [&](world::EntityId, const ui::TabPageComponent& Page, const world::ChildOfComponent& Child) {
            const world::EntityId Region = Shell.Resolve(Child.Parent);
            const auto* const Name = Shell.TryGet<world::NameComponent>(Region);
            auto* const Tabs = Shell.TryGet<ui::TabsComponent>(Region);
            if (Name == nullptr || Tabs == nullptr) {
                return;
            }
            const auto Kept = Layout.SelectedTabs.find(Name->Name);
            if (Kept != Layout.SelectedTabs.end() && Kept->second == Page.Name.GetText()) {
                Tabs->Selected = Page.Name;
            }
        }
    );
    GetResource().BottomPanelShown = Layout.BottomPanelShown;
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

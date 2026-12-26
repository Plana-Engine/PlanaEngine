#include "UiScreenFile.h"

#include <algorithm>
#include <array>
#include <format>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "UiText.h"
#include "plana/core/AssetPath.h"
#include "plana/core/ByteIo.h"
#include "plana/core/UnknownName.h"
#include "plana/core/Uuid.h"
#include "plana/ui/UiComponents.h"
#include "plana/world/Components.h"
#include "plana/world/SceneSerializer.h"

namespace plana::ui {

namespace {

constexpr std::string_view UiPreviewItemKey = "preview_item";
constexpr std::string_view UiInputModeKey = "input_mode";
constexpr std::string_view UiCancelActionKey = "cancel_action";

core::Result<void> Refuse(std::string Problem) {
    return core::Fail(core::ErrorCode::InvalidData, std::move(Problem));
}

template <typename ComponentType>
const core::Json& FieldsOf(const core::Json& Entity) {
    return Entity["components"][ComponentType::DescribeType().Name];
}

template <typename ComponentType>
bool Has(const core::Json& Entity) {
    return Entity["components"].Contains(ComponentType::DescribeType().Name);
}

std::string TextOf(const core::Json& Value) {
    const std::string* Text = Value.AsString();
    return Text != nullptr ? *Text : std::string();
}

std::string NameOf(const core::Json& Entity) {
    const std::string Name = TextOf(Entity["name"]);
    return Name.empty() ? TextOf(Entity["uuid"]) : Name;
}

struct StyledComponent {
    std::string_view Component;
    std::string_view Kind;
    bool (*HasStyle)(const UiStyles& Styles, core::StringId Name) = nullptr;
};

template <typename ComponentType, auto Find>
StyledComponent Styled(std::string_view Kind) {
    return StyledComponent{
        .Component = ComponentType::DescribeType().Name,
        .Kind = Kind,
        .HasStyle = [](const UiStyles& Styles, core::StringId Name) {
            return (Styles.*Find)(Name) != nullptr;
        },
    };
}

core::Result<void> CheckStyleName(const core::Json& Fields, const StyledComponent& Rule, const UiStyles& Styles) {
    const std::string Name = TextOf(Fields["style"]);
    if (Name.empty()) {
        return Refuse(
            std::format(R"('{}' names a {} style: "style": "<name>" (ui style files))", Rule.Component, Rule.Kind)
        );
    }
    if (!Rule.HasStyle(Styles, core::StringId::FromText(Name))) {
        return Refuse(
            std::format(
                "'{}' names {} style '{}', which the ui style files do not have",
                Rule.Component,
                Rule.Kind,
                Name
            )
        );
    }
    return {};
}

core::Result<void> CheckSliderRange(const core::Json& Slider) {
    const f64 Min = Slider["min"].AsF64().value_or(0.0);
    const f64 Max = Slider["max"].AsF64().value_or(1.0);
    if (!(Max > Min)) {
        return Refuse(std::format("'Slider' max ({}) must be above its min ({})", Max, Min));
    }
    return {};
}

// The entities of one screen or template file, looked up by uuid and by parent.
struct EntityTree {
    explicit EntityTree(const core::Json& Screen) {
        for (const core::Json& Entity : Screen["entities"].Elements()) {
            ByUuid.insert_or_assign(TextOf(Entity["uuid"]), &Entity);
            if (Has<world::ChildOfComponent>(Entity)) {
                ChildrenOf[ParentUuid(Entity)].push_back(&Entity);
            }
        }
    }

    static std::string ParentUuid(const core::Json& Entity) {
        return TextOf(FieldsOf<world::ChildOfComponent>(Entity)["parent"]);
    }

    [[nodiscard]] const core::Json* Find(const std::string& Uuid) const {
        const auto Found = ByUuid.find(Uuid);
        return Found != ByUuid.end() ? Found->second : nullptr;
    }

    [[nodiscard]] const core::Json* FindParent(const core::Json& Entity) const {
        return Find(ParentUuid(Entity));
    }

    template <typename ComponentType>
    [[nodiscard]] bool ParentHas(const core::Json& Entity) const {
        const core::Json* Parent = FindParent(Entity);
        return Parent != nullptr && Has<ComponentType>(*Parent);
    }

    template <typename ComponentType>
    [[nodiscard]] std::vector<const core::Json*> ChildrenWith(const core::Json& Entity) const {
        const auto Children = ChildrenOf.find(TextOf(Entity["uuid"]));
        std::vector<const core::Json*> Found;
        if (Children != ChildrenOf.end()) {
            std::ranges::copy_if(Children->second, std::back_inserter(Found), [](const core::Json* Child) {
                return Has<ComponentType>(*Child);
            });
        }
        return Found;
    }

    std::map<std::string, const core::Json*, std::less<>> ByUuid;
    std::map<std::string, std::vector<const core::Json*>, std::less<>> ChildrenOf;
};

core::Result<void> CheckParentChain(const core::Json& Entity, const EntityTree& Tree) {
    const core::Json* Current = &Entity;
    for (u32 Depth = 0; Has<world::ChildOfComponent>(*Current); ++Depth) {
        Current = Tree.FindParent(*Current);
        if (Current == nullptr || Depth >= world::World::MaxTransformParentDepth) {
            return Refuse("a 'ChildOf' parent is another entity of the same screen, with no cycle");
        }
    }
    return {};
}

core::Result<void> CheckPopupOwner(const core::Json& Entity, const EntityTree& Tree) {
    if (!Has<DropdownComponent>(Entity) && !Has<MenuComponent>(Entity)) {
        return {};
    }
    if (const usize Count = Tree.ChildrenWith<PopupComponent>(Entity).size(); Count != 1) {
        return Refuse(
            std::format("'Dropdown' or 'Menu' {} has {} 'Popup' children; it needs one", NameOf(Entity), Count)
        );
    }
    return {};
}

core::Result<void> CheckSplitter(const core::Json& Entity, const EntityTree& Tree) {
    if (!Has<SplitterComponent>(Entity)) {
        return {};
    }
    const core::Json* Target = Tree.Find(TextOf(FieldsOf<SplitterComponent>(Entity)["target"]));
    if (Target == nullptr || Target == &Entity || EntityTree::ParentUuid(*Target) != EntityTree::ParentUuid(Entity)) {
        return Refuse(
            std::format(
                "'Splitter' '{}' resizes a sibling Node: its target names another Node with the same parent",
                NameOf(Entity)
            )
        );
    }
    return {};
}

core::Result<void> CheckTextInput(const core::Json& Entity, const EntityTree& Tree) {
    if (!Has<TextInputComponent>(Entity)) {
        return {};
    }
    const bool OneLine = FieldsOf<TextInputComponent>(Entity)["multi_line"] != true;
    if (OneLine && TextOf(FieldsOf<NodeComponent>(Entity)["overflow_x"]) != "Scroll") {
        return Refuse(R"(a one-line 'TextInput' scrolls sideways to its caret: its Node has "overflow_x": "Scroll")");
    }
    const std::vector<const core::Json*> Texts = Tree.ChildrenWith<TextComponent>(Entity);
    if (Texts.size() != 1) {
        return Refuse(
            std::format(
                "'TextInput' {} has {} Text children; it needs one (its key is the placeholder)",
                NameOf(Entity),
                Texts.size()
            )
        );
    }
    if (!OneLine) {
        return {};
    }
    if (TextOf(FieldsOf<TextLayoutComponent>(*Texts.front())["line_break"]) != "NoWrap") {
        return Refuse(R"(a one-line 'TextInput''s Text is one line: "TextLayout": {"line_break": "NoWrap"})");
    }
    if (FieldsOf<NodeComponent>(*Texts.front())["flex_shrink_factor"].AsF64() != 0.0) {
        return Refuse(
            R"(a one-line 'TextInput''s Text keeps its whole line wide so the field can scroll: its Node has "flex_shrink_factor": 0)"
        );
    }
    return {};
}

core::Result<void> CheckWidgetTree(const core::Json& Screen) {
    const EntityTree Tree(Screen);
    for (const core::Json& Entity : Screen["entities"].Elements()) {
        if (core::Result<void> Checked = CheckParentChain(Entity, Tree); !Checked) {
            return Checked;
        }
        if (Has<PopupComponent>(Entity) && !Tree.ParentHas<DropdownComponent>(Entity) &&
            !Tree.ParentHas<MenuComponent>(Entity)) {
            return Refuse("a 'Popup' is the child of a 'Dropdown' or 'Menu'");
        }
        if (Has<TooltipComponent>(Entity) && !Tree.ParentHas<ButtonComponent>(Entity)) {
            return Refuse("a 'Tooltip' is the child of a 'Button'");
        }
        if (Has<TabPageComponent>(Entity) && !Tree.ParentHas<TabsComponent>(Entity)) {
            return Refuse("a 'TabPage' is the child of a 'Tabs'");
        }
        for (const auto& Check : {&CheckPopupOwner, &CheckSplitter, &CheckTextInput}) {
            if (core::Result<void> Checked = Check(Entity, Tree); !Checked) {
                return Checked;
            }
        }
    }
    return {};
}

core::Result<void> CheckEntityIds(const core::Json& Screen) {
    std::set<core::Uuid> Seen;
    for (const core::Json& Entity : Screen["entities"].Elements()) {
        if (!Entity.IsObject()) {
            return Refuse("entity entry must be a JSON object");
        }
        if (!Entity.Contains("uuid")) {
            return Refuse(
                std::format(
                    "entity '{}' has no uuid: an entity without \"uuid\" needs a name no other entity of the file has",
                    Entity.StringOr("name")
                )
            );
        }
        const std::optional<core::Uuid> Id = core::Uuid::Parse(TextOf(Entity["uuid"]));
        if (!Id.has_value() || !Id->IsValid()) {
            return Refuse("entity 'uuid' is invalid");
        }
        if (!Seen.insert(*Id).second) {
            return Refuse(std::format("duplicate entity uuid '{}'", Id->ToString()));
        }
    }
    return {};
}

core::Result<void> ResolveEntities(const ScreenRules& Rules, core::Json& Screen, std::string_view Path) {
    if (!Screen["entities"].IsArray()) {
        return Refuse("a screen file needs an 'entities' array");
    }
    if (core::Result<void> Resolved =
            world::SceneSerializer::ResolveFileNames(Rules.UiEntities, Screen, std::format("{}#", Path));
        !Resolved) {
        return Resolved;
    }
    if (core::Result<void> Checked = CheckEntityIds(Screen); !Checked) {
        return Checked;
    }
    return CheckWidgetTree(Screen);
}

core::Result<void> CheckContent(const ScreenRules& Rules, const core::Json& Screen) {
    if (!Screen.IsObject()) {
        return Refuse("a screen file is one JSON object");
    }
    if (TextOf(Screen["screen"]).empty()) {
        return Refuse(R"(a screen file names its screen: "screen": "pause_menu")");
    }
    for (const std::string_view SceneOnly : {"scene_name", "required_game_module"}) {
        if (Screen.Contains(SceneOnly)) {
            return Refuse(std::format("'{}' belongs to scenes, not screens", SceneOnly));
        }
    }
    for (const core::Json& Entity : Screen["entities"].Elements()) {
        for (const auto& [Component, Fields] : Entity["components"].Members()) {
            if (!Rules.Components.contains(Component)) {
                return Refuse(std::format("'{}' is not a UI component: a screen holds only UI components", Component));
            }
        }
    }
    return CheckScreenStyles(Screen, Rules.Styles);
}

core::Result<void> CheckActionName(const std::string& Name, std::span<const core::StringId> ActionNames) {
    if (!std::ranges::binary_search(ActionNames, core::StringId::FromText(Name))) {
        return Refuse(
            std::format(
                "UI action '{}' is not an action the game handles (GameComponentRegistrar::RegisterUiAction)",
                Name
            )
        );
    }
    return {};
}

core::Result<void> CheckActions(const core::Json& Screen, std::span<const core::StringId> ActionNames) {
    for (const core::Json& Entity : Screen["entities"].Elements()) {
        const std::string Pressed = TextOf(FieldsOf<UiActionComponent>(Entity)["name"]);
        const std::string Dropped = TextOf(FieldsOf<DropTargetComponent>(Entity)["action"]);
        const std::string Finished = TextOf(FieldsOf<VideoNodeComponent>(Entity)["finished_action"]);
        if (Has<UiActionComponent>(Entity) && Pressed.empty()) {
            return Refuse(R"('UiAction' names its action: "name": "memo.close")");
        }
        if (Has<DropTargetComponent>(Entity) && Dropped.empty()) {
            return Refuse(R"('DropTarget' names its action: "action": "editor.drop")");
        }
        for (const std::string& Name : {Pressed, Dropped, Finished}) {
            if (Name.empty()) {
                continue;
            }
            if (core::Result<void> Checked = CheckActionName(Name, ActionNames); !Checked) {
                return Checked;
            }
        }
    }
    return {};
}

core::Result<core::Json> ReadTemplate(const UiFileReader& ReadFile, std::string_view Path) {
    if (!ReadFile) {
        return core::Fail(core::ErrorCode::Refused, "the UI has no file reader (UiWorldConfig::ReadFile)");
    }
    const core::Result<std::vector<u8>> Bytes = ReadFile(Path);
    if (!Bytes) {
        return core::Fail(Bytes.error());
    }
    core::Result<core::Json> Parsed = core::Json::Parse(core::AsText(*Bytes));
    if (!Parsed) {
        return core::Fail(std::move(Parsed).error().WithContext("is not valid JSON"));
    }
    return Parsed;
}

core::Result<UiListItemKind> ReadPreviewItemKind(const core::Json& Value) {
    if (Value.IsObject()) {
        return UiListItemKind{.ElementKind = core::FieldKind::Object};
    }
    if (Value.IsBool()) {
        return UiListItemKind{.ElementKind = core::FieldKind::Bool};
    }
    if (Value.IsString()) {
        return UiListItemKind{.ElementKind = core::FieldKind::String};
    }
    if (Value.IsNumber()) {
        return UiListItemKind{.ElementKind = core::FieldKind::Float64};
    }
    return core::Fail(
        core::ErrorCode::InvalidData,
        "preview_item is an object, string, number or boolean, like one item of the list"
    );
}

core::Result<UiInputMode> ReadInputMode(const core::Json& Screen) {
    const core::Json& Mode = Screen[UiInputModeKey];
    if (Mode.IsNull() || TextOf(Mode) == "game") {
        return UiInputMode::Game;
    }
    if (TextOf(Mode) == "menu") {
        return UiInputMode::Menu;
    }
    return core::Fail(core::ErrorCode::InvalidData, R"(input_mode is "game" (the default) or "menu")");
}

core::Result<core::StringId> ReadCancelAction(
    const core::Json& Screen,
    UiInputMode InputMode,
    std::span<const core::StringId> ActionNames
) {
    const core::Json& Cancel = Screen[UiCancelActionKey];
    if (Cancel.IsNull()) {
        return core::StringId{};
    }
    const core::StringId Action = core::StringId::FromText(TextOf(Cancel));
    if (InputMode != UiInputMode::Menu || !std::ranges::binary_search(ActionNames, Action)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "cancel_action is a menu's (\"input_mode\": \"menu\") UI action the game handles "
            "(GameComponentRegistrar::RegisterUiAction)"
        );
    }
    return Action;
}

core::Result<UiListItemKind> FindRowListItemKind(const UiBindSource& Source, const UiListItemKind& Row) {
    if (Source.Resource != UiListItemSource || Source.Field.empty() || Row.ElementKind != core::FieldKind::Object) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            R"(a list in a list template lists a field of its row's item, such as "item.options")"
        );
    }
    if (Row.Type == nullptr) {
        return UiListItemKind{};
    }
    const core::FieldDescriptor* Field = Row.Type->FindField(Source.Field);
    if (Field == nullptr || Field->Kind != core::FieldKind::Array) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("list source '{}' is not an array field of a {}", SourceText(Source), Row.Type->Name)
        );
    }
    return UiListItemKind::OfList(*Field);
}

core::Result<void> CheckScreenPurpose(UiPurpose Purpose, std::string_view Path, std::string_view Kind) {
    switch (Purpose) {
        case UiPurpose::Runtime:
            if (core::IsEditorUiPath(Path)) {
                return core::Fail(
                    core::ErrorCode::Refused,
                    std::format("{} '{}' is for Editor UI (engine://editor/ui/...), not runtime UI", Kind, Path)
                );
            }
            return {};
        case UiPurpose::Editor:
            if (!Path.starts_with(core::EditorUiPathPrefix)) {
                return core::Fail(
                    core::ErrorCode::Refused,
                    std::format(
                        "{} '{}' is for runtime UI; Editor UI lives under {}",
                        Kind,
                        Path,
                        core::EditorUiPathPrefix
                    )
                );
            }
            return {};
    }
    std::unreachable();
}

struct ListSettings {
    UiBindSource From;
    std::vector<std::string> TemplatePaths;
    UiListItemKind Item;
    bool Virtual = false;
};

core::Result<ListSettings> ReadListSettings(
    const ScreenRules& Rules,
    const core::Json& Entity,
    const UiListItemKind* Row
) {
    const core::Json& List = FieldsOf<UiListComponent>(Entity);
    core::Result<UiBindSource> From = core::FieldCodec<UiBindSource>::FromJson(List["from"]);
    if (!From) {
        return core::Fail(std::move(From).error());
    }
    const core::Result<UiListItemKind> Item =
        Row != nullptr ? FindRowListItemKind(*From, *Row) : FindListItemKind(Rules.Game, *From);
    if (!Item) {
        return core::Fail(Item.error());
    }
    ListSettings Settings{
        .From = *std::move(From),
        .TemplatePaths = {TextOf(List["template"])},
        .Item = *Item,
        .Virtual = List["virtual"].AsBool().value_or(false),
    };
    for (const core::Json& Other : List["item_templates"].Elements()) {
        Settings.TemplatePaths.push_back(TextOf(Other));
    }
    if (Settings.TemplatePaths.front().empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "names its item file: \"template\"");
    }
    if (std::ranges::contains(Settings.TemplatePaths, std::string())) {
        return core::Fail(core::ErrorCode::InvalidData, "item_templates are item file paths");
    }
    if (Has<UiTreeComponent>(Entity) && !Settings.Virtual) {
        return core::Fail(core::ErrorCode::InvalidData, R"(the list of a UiTree is virtual: "virtual": true)");
    }
    if (Has<UiTreeComponent>(Entity) && Item->ElementKind != core::FieldKind::Object) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "the items of a UiTree are objects with a whole-number \"depth\""
        );
    }
    if (Settings.Virtual &&
        (TextOf(FieldsOf<NodeComponent>(Entity)["overflow_y"]) != "Scroll" || !Has<ScrollPositionComponent>(Entity))) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            R"(a virtual UiList scrolls: its Node has "overflow_y": "Scroll" and it has a ScrollPosition)"
        );
    }
    return Settings;
}

core::Result<void> CheckTemplate(
    const ScreenRules& Rules,
    const core::Json& Template,
    const UiListItemKind& Item,
    bool ListsAllowed
) {
    usize Roots = 0;
    for (const core::Json& Entity : Template["entities"].Elements()) {
        Roots += Has<world::ChildOfComponent>(Entity) ? 0u : 1u;
        if (!ListsAllowed && Has<UiListComponent>(Entity)) {
            return core::Fail(core::ErrorCode::Unsupported, "lists nest one level");
        }
        if (core::Result<void> Bound = CheckEntityBindings(Entity["components"], Rules.Game, &Item); !Bound) {
            return Bound;
        }
    }
    if (Roots != 1) {
        return Refuse("needs exactly one root");
    }
    return CheckContent(Rules, Template);
}

// All templates of a virtual list have rows of one fixed height.
core::Result<void> CheckRowHeights(const std::vector<std::string>& Paths, const UiListTemplates& Templates) {
    const std::optional<f32> First = FindTemplateRowHeight(Templates.at(Paths.front()));
    for (const std::string& Path : Paths) {
        const std::optional<f32> Height = FindTemplateRowHeight(Templates.at(Path));
        if (!Height.has_value()) {
            return Refuse(
                std::format(R"(template '{}': a virtual UiList's row root has a fixed height, such as "48px")", Path)
            );
        }
        if (Height != First) {
            return Refuse(std::format("template '{}': a virtual UiList's templates have the same row height", Path));
        }
    }
    return {};
}

core::Result<void> ReadList(
    const ScreenRules& Rules,
    const core::Json& Entity,
    const UiListItemKind* Row,
    UiListTemplates& OutTemplates
);

core::Result<core::Json> ReadListTemplate(
    const ScreenRules& Rules,
    const std::string& Path,
    const UiListItemKind& Item,
    bool ListsAllowed,
    UiListTemplates& OutTemplates
) {
    core::Result<core::Json> Template = ReadTemplate(Rules.ReadFile, Path);
    if (!Template) {
        return Template;
    }
    if (core::Result<void> Checked = CheckTemplate(Rules, *Template, Item, ListsAllowed); !Checked) {
        return core::Fail(std::move(Checked).error());
    }
    for (const core::Json& Entity : (*Template)["entities"].Elements()) {
        if (!Has<UiListComponent>(Entity)) {
            continue;
        }
        if (core::Result<void> Nested = ReadList(Rules, Entity, &Item, OutTemplates); !Nested) {
            return core::Fail(std::move(Nested).error());
        }
    }
    return Template;
}

core::Result<void> ReadList(
    const ScreenRules& Rules,
    const core::Json& Entity,
    const UiListItemKind* Row,
    UiListTemplates& OutTemplates
) {
    const core::Result<ListSettings> Settings = ReadListSettings(Rules, Entity, Row);
    if (!Settings) {
        return core::Fail(Settings.error().WithContext("UiList"));
    }
    for (const std::string& Path : Settings->TemplatePaths) {
        if (core::Result<void> Checked = CheckScreenPurpose(Rules.Purpose, Path, "template"); !Checked) {
            return Checked;
        }
        core::Result<core::Json> Template =
            ReadListTemplate(Rules, Path, Settings->Item, /*ListsAllowed=*/Row == nullptr, OutTemplates);
        if (!Template) {
            return core::Fail(std::move(Template).error().WithContext(std::format("template '{}'", Path)));
        }
        OutTemplates.insert_or_assign(Path, *std::move(Template));
    }
    return Settings->Virtual ? CheckRowHeights(Settings->TemplatePaths, OutTemplates) : core::Result<void>{};
}

core::Result<UiListTemplates> ReadListTemplates(
    const ScreenRules& Rules,
    const core::Json& Screen,
    const std::optional<UiListItemKind>& PreviewItem
) {
    UiListTemplates Templates;
    for (const core::Json& Entity : Screen["entities"].Elements()) {
        const UiListItemKind* Item = PreviewItem.has_value() ? &*PreviewItem : nullptr;
        core::Result<void> Read = CheckEntityBindings(Entity["components"], Rules.Game, Item);
        if (Read && Has<UiListComponent>(Entity)) {
            Read = ReadList(Rules, Entity, Item, Templates);
        }
        if (!Read) {
            return core::Fail(std::move(Read).error());
        }
    }
    for (auto& [Path, Template] : Templates) {
        core::Result<void> Checked = CheckActions(Template, Rules.ActionNames);
        if (Checked) {
            Checked = ResolveEntities(Rules, Template, Path);
        }
        if (!Checked) {
            return core::Fail(std::move(Checked).error().WithContext(std::format("template '{}'", Path)));
        }
    }
    return Templates;
}

core::Result<core::Json> ReadScene(const ScreenRules& Rules, std::string_view Path, const core::Json& Screen) {
    if (core::Result<void> Checked = CheckActions(Screen, Rules.ActionNames); !Checked) {
        return core::Fail(std::move(Checked).error());
    }
    core::Json Scene = Screen;
    Scene["scene_name"] = Screen["screen"];
    for (const std::string_view ScreenOnly :
         {std::string_view("screen"), UiPreviewItemKey, UiInputModeKey, UiCancelActionKey}) {
        Scene.Erase(ScreenOnly);
    }
    if (core::Result<void> Resolved = ResolveEntities(Rules, Scene, Path); !Resolved) {
        return core::Fail(std::move(Resolved).error());
    }
    return Scene;
}

core::Result<ScreenFile> ReadCheckedScreen(const ScreenRules& Rules, std::string_view Path, const core::Json& Screen) {
    if (core::Result<void> Checked = CheckContent(Rules, Screen); !Checked) {
        return core::Fail(std::move(Checked).error());
    }
    ScreenFile Read{.Path = std::string(Path)};
    const core::Result<UiInputMode> InputMode = ReadInputMode(Screen);
    if (!InputMode) {
        return core::Fail(InputMode.error());
    }
    Read.InputMode = *InputMode;
    const core::Result<core::StringId> CancelAction = ReadCancelAction(Screen, Read.InputMode, Rules.ActionNames);
    if (!CancelAction) {
        return core::Fail(CancelAction.error());
    }
    Read.CancelAction = *CancelAction;
    std::optional<UiListItemKind> PreviewKind;
    if (const core::Json* Preview = Screen.Find(UiPreviewItemKey); Preview != nullptr) {
        const core::Result<UiListItemKind> Kind = ReadPreviewItemKind(*Preview);
        if (!Kind) {
            return core::Fail(Kind.error());
        }
        PreviewKind = *Kind;
        Read.PreviewItem = *Preview;
    }
    core::Result<UiListTemplates> Templates = ReadListTemplates(Rules, Screen, PreviewKind);
    if (!Templates) {
        return core::Fail(std::move(Templates).error());
    }
    Read.Templates = *std::move(Templates);
    core::Result<core::Json> Scene = ReadScene(Rules, Path, Screen);
    if (!Scene) {
        return core::Fail(std::move(Scene).error());
    }
    Read.Scene = *std::move(Scene);
    return Read;
}

}  // namespace

namespace {

// By name and by uuid: a parent is named either way.
std::set<std::string> FindButtons(const core::Json& Screen) {
    std::set<std::string> Buttons;
    for (const core::Json& Entity : Screen["entities"].Elements()) {
        if (Has<ButtonComponent>(Entity)) {
            Buttons.insert(TextOf(Entity["name"]));
            Buttons.insert(TextOf(Entity["uuid"]));
        }
    }
    Buttons.erase("");
    return Buttons;
}

}  // namespace

core::Result<void> CheckScreenStyles(const core::Json& Screen, const UiStyles& Styles) {
    static const std::array StyledComponents{
        Styled<TextComponent, &UiStyles::FindText>("text"),
        Styled<PanelComponent, &UiStyles::FindPanel>("panel"),
        Styled<ButtonComponent, &UiStyles::FindButton>("button"),
        Styled<CheckboxComponent, &UiStyles::FindCheckbox>("checkbox"),
        Styled<SliderComponent, &UiStyles::FindSlider>("slider"),
        Styled<TextInputComponent, &UiStyles::FindTextInput>("text input"),
    };
    const std::set<std::string> Buttons = FindButtons(Screen);
    for (const core::Json& Entity : Screen["entities"].Elements()) {
        for (const StyledComponent& Rule : StyledComponents) {
            const core::Json* Fields = Entity["components"].Find(Rule.Component);
            if (Fields == nullptr) {
                continue;
            }
            if (Rule.Component == PanelComponent::DescribeType().Name && Has<ButtonComponent>(Entity)) {
                if (Fields->Contains("style")) {
                    return Refuse("'Panel' on a Button takes no 'style': the Button's style names its panels");
                }
                continue;
            }
            const bool InButton = Buttons.contains(TextOf(FieldsOf<world::ChildOfComponent>(Entity)["parent"]));
            if (Rule.Component == TextComponent::DescribeType().Name && InButton && !Fields->Contains("style")) {
                continue;
            }
            // An endless slider has no track or thumb to draw.
            if (Rule.Component == SliderComponent::DescribeType().Name && (*Fields)["endless"] == true) {
                continue;
            }
            if (core::Result<void> Checked = CheckStyleName(*Fields, Rule, Styles); !Checked) {
                return Checked;
            }
        }
        if (const core::StringId Color =
                core::StringId::FromText(TextOf(FieldsOf<ImageNodeComponent>(Entity)["color"]));
            !Color.IsEmpty() && Styles.FindColor(Color) == nullptr) {
            return Refuse(std::format("'ImageNode' color '{}' is not a palette color", Color.GetText()));
        }
        if (const core::StringId Bar =
                core::StringId::FromText(TextOf(FieldsOf<ScrollPositionComponent>(Entity)["bar"]));
            !Bar.IsEmpty() && Styles.FindScrollBar(Bar) == nullptr) {
            return Refuse(std::format("'ScrollPosition' bar '{}' is not one of scroll_bar_styles", Bar.GetText()));
        }
        if (core::Result<void> Checked = CheckSliderRange(FieldsOf<SliderComponent>(Entity)); !Checked) {
            return Checked;
        }
    }
    return {};
}

namespace {

// What fills the {arguments} of an entity's text, or nothing when a binding picks the key while the game runs.
std::optional<std::set<std::string>> FindGivenArgs(const core::Json& Entity) {
    std::set<std::string> Given;
    for (const auto& [Name, Value] : FieldsOf<TextComponent>(Entity)["args"].Members()) {
        Given.insert(std::string(Name));
    }
    for (const core::Json& Value : FieldsOf<UiBindComponent>(Entity)["bindings"].Elements()) {
        const core::Result<UiBinding> Binding = core::FieldCodec<UiBinding>::FromJson(Value);
        if (Binding && Binding->To == UiBindTarget::TextKey) {
            return std::nullopt;
        }
        if (Binding && Binding->To == UiBindTarget::TextArg) {
            Given.insert(Binding->ArgName);
        }
    }
    return Given;
}

core::Result<void> CheckText(const core::Json& Entity, const UiStrings& Strings) {
    const std::string Key = TextOf(FieldsOf<TextComponent>(Entity)["key"]);
    const std::optional<std::set<std::string>> Given = FindGivenArgs(Entity);
    if (Key.empty() || !Given.has_value()) {
        return {};
    }
    const auto Found = Strings.find(core::StringId::FromText(Key));
    if (Found == Strings.end()) {
        return Refuse(std::format("text key '{}' has no string in the default language", Key));
    }
    const std::set<std::string_view> Wanted = FindTextArgs(Found->second);
    for (const std::string& Name : *Given) {
        if (!Wanted.contains(Name)) {
            const std::vector<std::string_view> Known(Wanted.begin(), Wanted.end());
            return Refuse(
                std::format(
                    "{} of text '{}' (\"{}\")",
                    core::DescribeUnknownName("argument", Name, Known),
                    Key,
                    Found->second
                )
            );
        }
    }
    for (const std::string_view Name : Wanted) {
        if (!Given->contains(std::string(Name))) {
            return Refuse(
                std::format(
                    "nothing fills {{{}}} of text '{}' (\"{}\"): neither args nor UiBind",
                    Name,
                    Key,
                    Found->second
                )
            );
        }
    }
    return {};
}

}  // namespace

core::Result<void> CheckScreenTexts(const core::Json& Screen, const UiStrings& Strings) {
    for (const core::Json& Entity : Screen["entities"].Elements()) {
        if (core::Result<void> Checked = CheckText(Entity, Strings); !Checked) {
            return core::Fail(std::move(Checked).error().WithContext(std::format("'{}'", NameOf(Entity))));
        }
    }
    return {};
}

core::Result<ScreenFile> ReadScreenFile(const ScreenRules& Rules, std::string_view Path, const core::Json& Screen) {
    if (core::Result<void> Checked = CheckScreenPurpose(Rules.Purpose, Path, "screen"); !Checked) {
        return core::Fail(std::move(Checked).error());
    }
    core::Result<ScreenFile> Read = ReadCheckedScreen(Rules, Path, Screen);
    if (!Read) {
        return core::Fail(std::move(Read).error().WithContext(std::format("screen '{}'", Path)));
    }
    return Read;
}

}  // namespace plana::ui

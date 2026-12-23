#include "plana/ui/UiWorld.h"

#include <algorithm>
#include <format>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "UiSystems.h"
#include "UiText.h"
#include "UiWriteKey.h"
#include "plana/core/AssetPath.h"
#include "plana/core/Profiler.h"
#include "plana/core/Uuid.h"
#include "plana/ui/UiComponents.h"
#include "plana/world/Components.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/SystemSchedulerImpl.h"
#include "plana/world/World.h"

namespace plana::world {
template class BasicSystemScheduler<ui::UiStage>;
}  // namespace plana::world

namespace plana::ui {

namespace {

bool IsLanguageCode(std::string_view Code) {
    return !Code.empty() && Code.size() <= 16 && std::ranges::all_of(Code, [](char Character) {
        return (Character >= 'a' && Character <= 'z') || (Character >= '0' && Character <= '9') || Character == '-';
    });
}

core::Result<UiStrings> LoadLanguageStrings(const UiFileReader& ReadFile, std::string_view Language) {
    UiStrings Strings;
    bool AnyTable = false;
    for (const std::string_view PathFormat : {"engine://localization/engine_{}.json", "game://localization/{}.json"}) {
        const std::string Path = std::vformat(PathFormat, std::make_format_args(Language));
        const core::Result<std::vector<u8>> Bytes = ReadFile(Path);
        if (!Bytes) {
            if (Bytes.error().Code == core::ErrorCode::NotFound) {
                continue;
            }
            return core::Fail(Bytes.error().Code, std::format("string table '{}': {}", Path, Bytes.error().Message));
        }
        AnyTable = true;
        const std::optional<core::Json> Parsed = core::Json::Parse(std::string(Bytes->begin(), Bytes->end()));
        if (!Parsed.has_value()) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("string table '{}': invalid JSON", Path));
        }
        core::Result<UiStringTable> Table = UiStringTable::FromJson(*Parsed);
        if (!Table) {
            return core::Fail(Table.error().Code, std::format("string table '{}': {}", Path, Table.error().Message));
        }
        for (auto& [Key, String] : Table->Strings) {
            Strings.insert_or_assign(Key, std::move(String));
        }
    }
    if (!AnyTable) {
        return core::Fail(
            core::ErrorCode::NotFound,
            std::format(
                "language '{0}' has no string table: neither engine://localization/engine_{0}.json nor "
                "game://localization/{0}.json exists",
                Language
            )
        );
    }
    return Strings;
}

UiFileReader ReaderForPurpose(UiPurpose Purpose, UiFileReader ReadFile) {
    if (Purpose == UiPurpose::Runtime || !ReadFile) {
        return ReadFile;
    }
    return [ReadFile = std::move(ReadFile)](std::string_view Path) -> core::Result<std::vector<u8>> {
        if (!Path.starts_with("engine://")) {
            return core::Fail(
                core::ErrorCode::NotFound,
                std::format("'{}': Editor UI reads only engine:// files, so a game cannot change it", Path)
            );
        }
        return ReadFile(Path);
    };
}

struct ScreenFile {
    std::string Path;
    core::Json Scene;
    UiInputMode InputMode = UiInputMode::Game;
    core::StringId CancelAction;
    std::optional<core::Json> PreviewItem;
    UiListTemplates Templates;
};

}  // namespace

struct UiWorld::Impl {
    explicit Impl(UiWorldConfig Config)
        : Purpose(Config.Purpose)
        , ReadFile(ReaderForPurpose(Config.Purpose, std::move(Config.ReadFile)))
        , DefaultLanguage(std::move(Config.DefaultLanguage))
        , Text(ReadFile, Config.GlyphAtlasSizePixels)
        , Images(std::move(Config.ResolveImage))
        , Videos(std::move(Config.PlayVideo)) {}

    UiPurpose Purpose = UiPurpose::Runtime;
    UiFileReader ReadFile;
    std::string DefaultLanguage;

    world::World Entities;
    UiScheduler Systems;
    UiLayoutService Layout;
    UiTextService Text;
    UiImageService Images;
    UiVideoService Videos;
    core::UiDrawList NoDrawList;
    std::set<std::string, std::less<>> ScreenComponents;
    std::vector<ScreenFile> Screens;
    core::Json StackScene;
    const world::World* Game = nullptr;
    UiListTemplates Templates;
    std::vector<core::StringId> ActionNames;

    [[nodiscard]] core::Result<ScreenFile> ReadScreen(std::string_view Path, const core::Json& Screen) const;
    [[nodiscard]] core::Result<void> ShowScreens(std::vector<ScreenFile> Next);
};

namespace {

core::Result<void> CheckStyleName(
    const core::Json& Fields,
    std::string_view Component,
    std::string_view Kind,
    const auto& Find
) {
    const std::string* Name = Fields["style"].AsString();
    if (Name == nullptr || Name->empty()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(R"('{}' names a {} style: "style": "<name>" (ui style files))", Component, Kind)
        );
    }
    if (!Find(core::StringId::FromText(*Name))) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("'{}' names {} style '{}', which the ui style files do not have", Component, Kind, *Name)
        );
    }
    return {};
}

core::Result<void> CheckSliderRange(const core::Json& Fields) {
    const f64 Min = Fields["min"].AsF64().value_or(0.0);
    const f64 Max = Fields["max"].AsF64().value_or(1.0);
    if (!(Max > Min)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("'Slider' max ({}) must be above its min ({})", Max, Min)
        );
    }
    return {};
}

core::Result<void> CheckScreenStyles(const core::Json& Screen, const UiStyles& Styles) {
    for (const core::Json& Entity : Screen["entities"].Elements()) {
        for (const auto& [Component, Fields] : Entity["components"].Members()) {
            core::Result<void> Named;
            if (Component == TextComponent::DescribeType().Name) {
                Named = CheckStyleName(Fields, Component, "text", [&](core::StringId Name) {
                    return Styles.FindText(Name) != nullptr;
                });
            } else if (Component == PanelComponent::DescribeType().Name) {
                Named = CheckStyleName(Fields, Component, "panel", [&](core::StringId Name) {
                    return Styles.FindPanel(Name) != nullptr;
                });
            } else if (Component == ButtonComponent::DescribeType().Name) {
                Named = CheckStyleName(Fields, Component, "button", [&](core::StringId Name) {
                    return Styles.FindButton(Name) != nullptr;
                });
            } else if (Component == CheckboxComponent::DescribeType().Name) {
                Named = CheckStyleName(Fields, Component, "checkbox", [&](core::StringId Name) {
                    return Styles.FindCheckbox(Name) != nullptr;
                });
            } else if (Component == SliderComponent::DescribeType().Name) {
                Named = CheckStyleName(Fields, Component, "slider", [&](core::StringId Name) {
                    return Styles.FindSlider(Name) != nullptr;
                });
                if (Named) {
                    Named = CheckSliderRange(Fields);
                }
            } else if (Component == TextInputComponent::DescribeType().Name) {
                Named = CheckStyleName(Fields, Component, "text input", [&](core::StringId Name) {
                    return Styles.FindTextInput(Name) != nullptr;
                });
            }
            if (!Named) {
                return Named;
            }
        }
    }
    return {};
}

std::string ParentUuid(const core::Json& Entity) {
    const std::string* Parent = Entity["components"][world::ChildOfComponent::DescribeType().Name]["parent"].AsString();
    return Parent != nullptr ? *Parent : std::string();
}

std::string OwnUuid(const core::Json& Entity) {
    return Entity["uuid"].AsString() != nullptr ? *Entity["uuid"].AsString() : std::string();
}

core::Result<void> CheckWidgetParents(const core::Json& Screen) {
    const std::string_view Popup = PopupComponent::DescribeType().Name;
    std::map<std::string, u32, std::less<>> PopupsOfOwner;
    std::map<std::string, const core::Json*, std::less<>> ByUuid;
    for (const core::Json& Entity : Screen["entities"].Elements()) {
        const core::Json& Components = Entity["components"];
        ByUuid.insert_or_assign(OwnUuid(Entity), &Entity);
        if (Components.Contains(DropdownComponent::DescribeType().Name) ||
            Components.Contains(MenuComponent::DescribeType().Name)) {
            PopupsOfOwner.try_emplace(OwnUuid(Entity), 0u);
        }
    }
    const auto ParentHas = [&](const core::Json& Entity, std::string_view Component) {
        const auto Parent = ByUuid.find(ParentUuid(Entity));
        return Parent != ByUuid.end() && (*Parent->second)["components"].Contains(Component);
    };
    const std::string_view ChildOf = world::ChildOfComponent::DescribeType().Name;
    for (const core::Json& Entity : Screen["entities"].Elements()) {
        const core::Json* Current = &Entity;
        for (u32 Depth = 0; (*Current)["components"].Contains(ChildOf); ++Depth) {
            const auto Found = ByUuid.find(ParentUuid(*Current));
            if (Found == ByUuid.end() || Depth >= world::World::MaxTransformParentDepth) {
                return core::Fail(
                    core::ErrorCode::InvalidData,
                    "a 'ChildOf' parent is another entity of the same screen, with no cycle"
                );
            }
            Current = Found->second;
        }
        const core::Json& Components = Entity["components"];
        if (Components.Contains(Popup)) {
            const auto Found = PopupsOfOwner.find(ParentUuid(Entity));
            if (Found == PopupsOfOwner.end()) {
                return core::Fail(core::ErrorCode::InvalidData, "a 'Popup' is the child of a 'Dropdown' or 'Menu'");
            }
            ++Found->second;
        }
        if (Components.Contains(TooltipComponent::DescribeType().Name) &&
            !ParentHas(Entity, ButtonComponent::DescribeType().Name)) {
            return core::Fail(core::ErrorCode::InvalidData, "a 'Tooltip' is the child of a 'Button'");
        }
        if (Components.Contains(TabPageComponent::DescribeType().Name) &&
            !ParentHas(Entity, TabsComponent::DescribeType().Name)) {
            return core::Fail(core::ErrorCode::InvalidData, "a 'TabPage' is the child of a 'Tabs'");
        }
        if (const core::Json& Splitter = Components[SplitterComponent::DescribeType().Name]; Splitter.IsObject()) {
            const std::string* Target = Splitter["target"].AsString();
            const auto Found = Target != nullptr ? ByUuid.find(*Target) : ByUuid.end();
            if (Found == ByUuid.end() || ParentUuid(*Found->second) != ParentUuid(Entity) || Found->second == &Entity) {
                return core::Fail(
                    core::ErrorCode::InvalidData,
                    std::format(
                        "'Splitter' '{}' resizes a sibling Node: its target names another Node with the same parent",
                        Entity.StringOr("name").empty() ? OwnUuid(Entity) : Entity.StringOr("name")
                    )
                );
            }
        }
    }
    for (const auto& [Uuid, Count] : PopupsOfOwner) {
        if (Count != 1u) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("'Dropdown' or 'Menu' {} has {} 'Popup' children; it needs one", Uuid, Count)
            );
        }
    }
    return {};
}

core::Result<void> CheckTextInputs(const core::Json& Screen) {
    const std::string_view Input = TextInputComponent::DescribeType().Name;
    const std::string_view Node = NodeComponent::DescribeType().Name;
    std::map<std::string, u32, std::less<>> TextsOfInput;
    for (const core::Json& Entity : Screen["entities"].Elements()) {
        const core::Json& Components = Entity["components"];
        if (!Components.Contains(Input)) {
            continue;
        }
        const std::string* Overflow = Components[Node]["overflow_x"].AsString();
        if (Overflow == nullptr || *Overflow != "Scroll") {
            return core::Fail(
                core::ErrorCode::InvalidData,
                R"(a 'TextInput' scrolls sideways to its caret: its Node has "overflow_x": "Scroll")"
            );
        }
        TextsOfInput.try_emplace(Entity["uuid"].AsString() != nullptr ? *Entity["uuid"].AsString() : "", 0u);
    }
    for (const core::Json& Entity : Screen["entities"].Elements()) {
        const core::Json& Components = Entity["components"];
        const std::string* Parent = Components[world::ChildOfComponent::DescribeType().Name]["parent"].AsString();
        const auto Found = Parent != nullptr ? TextsOfInput.find(*Parent) : TextsOfInput.end();
        if (Found == TextsOfInput.end() || !Components.Contains(TextComponent::DescribeType().Name)) {
            continue;
        }
        const std::string* LineBreak = Components[TextLayoutComponent::DescribeType().Name]["line_break"].AsString();
        if (LineBreak == nullptr || *LineBreak != "NoWrap") {
            return core::Fail(
                core::ErrorCode::InvalidData,
                R"(a 'TextInput''s Text is one line: "TextLayout": {"line_break": "NoWrap"})"
            );
        }
        const core::Json& Shrink = Components[Node]["flex_shrink_factor"];
        if (!Shrink.IsNumber() || Shrink.AsF64().value_or(1.0) != 0.0) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                R"(a 'TextInput''s Text keeps its whole line wide so the field can scroll: its Node has "flex_shrink_factor": 0)"
            );
        }
        ++Found->second;
    }
    for (const auto& [Uuid, Count] : TextsOfInput) {
        if (Count != 1u) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format(
                    "'TextInput' {} has {} Text children; it needs one (its key is the placeholder)",
                    Uuid,
                    Count
                )
            );
        }
    }
    return {};
}

core::Result<void> ResolveScreenEntities(
    const world::World& ComponentSource,
    core::Json& Screen,
    std::string_view Path
) {
    if (!Screen.Contains("entities") || !Screen["entities"].IsArray()) {
        return core::Fail(core::ErrorCode::InvalidData, "a screen file needs an 'entities' array");
    }
    if (core::Result<void> Resolved =
            world::SceneSerializer::ResolveFileNames(ComponentSource, Screen, std::format("{}#", Path));
        !Resolved) {
        return Resolved;
    }
    std::set<core::Uuid> SeenUuids;
    for (const core::Json& Entity : Screen["entities"].Elements()) {
        if (!Entity.IsObject()) {
            return core::Fail(core::ErrorCode::InvalidData, "entity entry must be a JSON object");
        }
        if (!Entity.Contains("uuid")) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format(
                    "entity '{}' has no uuid: an entity without \"uuid\" needs a name no other entity of the file has",
                    Entity.StringOr("name")
                )
            );
        }
        const std::string* UuidText = Entity["uuid"].AsString();
        const std::optional<core::Uuid> Id = UuidText != nullptr ? core::Uuid::Parse(*UuidText) : std::nullopt;
        if (!Id.has_value() || !Id->IsValid()) {
            return core::Fail(core::ErrorCode::InvalidData, "entity 'uuid' is invalid");
        }
        if (!SeenUuids.insert(*Id).second) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("duplicate entity uuid '{}'", Id->ToString()));
        }
    }
    return {};
}

core::Result<void> ResolveAndCheckScreenHierarchy(
    const world::World& ComponentSource,
    core::Json& Screen,
    std::string_view Path
) {
    if (core::Result<void> Resolved = ResolveScreenEntities(ComponentSource, Screen, Path); !Resolved) {
        return Resolved;
    }
    if (core::Result<void> Parents = CheckWidgetParents(Screen); !Parents) {
        return Parents;
    }
    return CheckTextInputs(Screen);
}

core::Result<void> CheckScreenFile(
    const core::Json& Screen,
    const std::set<std::string, std::less<>>& Allowed,
    const UiStyles& Styles
) {
    if (!Screen.IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, "a screen file is one JSON object");
    }
    const std::string* Name = Screen["screen"].AsString();
    if (Name == nullptr || Name->empty()) {
        return core::Fail(core::ErrorCode::InvalidData, R"(a screen file names its screen: "screen": "pause_menu")");
    }
    for (const std::string_view SceneOnly : {"scene_name", "required_game_module"}) {
        if (Screen.Contains(SceneOnly)) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("'{}' belongs to scenes, not screens", SceneOnly)
            );
        }
    }
    for (const core::Json& Entity : Screen["entities"].Elements()) {
        for (const auto& [Component, Fields] : Entity["components"].Members()) {
            if (!Allowed.contains(Component)) {
                return core::Fail(
                    core::ErrorCode::InvalidData,
                    std::format("'{}' is not a UI component: a screen holds only UI components", Component)
                );
            }
        }
    }
    return CheckScreenStyles(Screen, Styles);
}

core::Result<void> CheckActionName(std::string_view Name, std::span<const core::StringId> ActionNames) {
    if (!std::ranges::binary_search(ActionNames, core::StringId::FromText(Name))) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "UI action '{}' is not an action the game handles (GameComponentRegistrar::RegisterUiAction)",
                Name
            )
        );
    }
    return {};
}

core::Result<void> CheckScreenActions(const core::Json& Screen, std::span<const core::StringId> ActionNames) {
    for (const core::Json& Entity : Screen["entities"].Elements()) {
        const core::Json& Components = Entity["components"];
        if (const core::Json& Action = Components[UiActionComponent::DescribeType().Name]; Action.IsObject()) {
            const std::string* Name = Action["name"].AsString();
            if (Name == nullptr || Name->empty()) {
                return core::Fail(core::ErrorCode::InvalidData, R"('UiAction' names its action: "name": "memo.close")");
            }
            if (core::Result<void> Checked = CheckActionName(*Name, ActionNames); !Checked) {
                return Checked;
            }
        }
        const core::Json& Drop = Components[DropTargetComponent::DescribeType().Name];
        if (Drop.IsObject()) {
            const std::string* Name = Drop["action"].AsString();
            if (Name == nullptr || Name->empty()) {
                return core::Fail(
                    core::ErrorCode::InvalidData,
                    R"('DropTarget' names its action: "action": "editor.drop")"
                );
            }
            if (core::Result<void> Checked = CheckActionName(*Name, ActionNames); !Checked) {
                return Checked;
            }
        }
        const core::Json& Video = Components[VideoNodeComponent::DescribeType().Name];
        if (const std::string* Finished = Video["finished_action"].AsString();
            Finished != nullptr && !Finished->empty()) {
            if (core::Result<void> Checked = CheckActionName(*Finished, ActionNames); !Checked) {
                return Checked;
            }
        }
    }
    return {};
}

core::Result<UiStyles> ReadStyleFiles(const UiFileReader& ReadFile) {
    std::vector<core::Json> Files;
    for (const std::string_view Path : UiStyleFiles) {
        const core::Result<std::vector<u8>> Bytes = ReadFile(Path);
        if (!Bytes) {
            if (Bytes.error().Code == core::ErrorCode::NotFound && Path != UiStyleFiles.front()) {
                continue;
            }
            return core::Fail(Bytes.error().Code, std::format("style file '{}': {}", Path, Bytes.error().Message));
        }
        std::optional<core::Json> Parsed = core::Json::Parse(std::string(Bytes->begin(), Bytes->end()));
        if (!Parsed.has_value()) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("style file '{}': invalid JSON", Path));
        }
        Files.push_back(std::move(*Parsed));
    }
    core::Result<UiStyles> Styles = UiStyles::FromJson(Files);
    if (!Styles) {
        return core::Fail(Styles.error().Code, std::format("style files: {}", Styles.error().Message));
    }
    return Styles;
}

core::Result<core::Json> ReadTemplate(const UiFileReader& ReadFile, std::string_view Path) {
    if (!ReadFile) {
        return core::Fail(core::ErrorCode::Refused, "the UI has no file reader (UiWorldConfig::ReadFile)");
    }
    const core::Result<std::vector<u8>> Bytes = ReadFile(Path);
    if (!Bytes) {
        return core::Fail(Bytes.error().Code, std::format("template '{}': {}", Path, Bytes.error().Message));
    }
    std::optional<core::Json> Parsed = core::Json::Parse(std::string(Bytes->begin(), Bytes->end()));
    if (!Parsed.has_value()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("template '{}': invalid JSON", Path));
    }
    return std::move(*Parsed);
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
    if (Mode.IsNull() || (Mode.AsString() != nullptr && *Mode.AsString() == "game")) {
        return UiInputMode::Game;
    }
    if (Mode.AsString() != nullptr && *Mode.AsString() == "menu") {
        return UiInputMode::Menu;
    }
    return core::Fail(core::ErrorCode::InvalidData, R"(input_mode is "game" (the default) or "menu")");
}

core::Result<void> CheckVirtualList(const core::Json& Components, const core::Json& Template, std::string_view Path) {
    const core::Json& Node = Components[NodeComponent::DescribeType().Name];
    if (!Node["overflow_y"].IsString() || *Node["overflow_y"].AsString() != "Scroll" ||
        !Components.Contains(ScrollPositionComponent::DescribeType().Name)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            R"(a virtual UiList scrolls: its Node has "overflow_y": "Scroll" and it has a ScrollPosition)"
        );
    }
    if (!FindTemplateRowHeight(Template).has_value()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(R"(template '{}': a virtual UiList's row root has a fixed height, such as "48px")", Path)
        );
    }
    return {};
}

core::Result<core::Json> ReadListTemplate(
    const UiFileReader& ReadFile,
    std::string_view Path,
    const world::World* Game,
    const UiListItemKind& Item,
    bool ListsAllowed
) {
    core::Result<core::Json> Template = ReadTemplate(ReadFile, Path);
    if (!Template) {
        return core::Fail(std::move(Template).error());
    }
    usize Roots = 0;
    for (const core::Json& TemplateEntity : (*Template)["entities"].Elements()) {
        const core::Json& TemplateComponents = TemplateEntity["components"];
        Roots += TemplateComponents.Contains(world::ChildOfComponent::DescribeType().Name) ? 0u : 1u;
        if (!ListsAllowed && TemplateComponents.Contains(UiListComponent::DescribeType().Name)) {
            return core::Fail(core::ErrorCode::Unsupported, std::format("template '{}': lists nest one level", Path));
        }
        if (core::Result<void> Bound = CheckEntityBindings(TemplateComponents, Game, &Item); !Bound) {
            return core::Fail(Bound.error().Code, std::format("template '{}': {}", Path, Bound.error().Message));
        }
    }
    if (Roots != 1) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("template '{}' needs exactly one root", Path));
    }
    return Template;
}

core::Result<core::FieldKind> FindRowListElementKind(const UiBindSource& Source, const UiListItemKind& Row) {
    if (Source.Resource != UiListItemSource || Source.Field.empty() || Row.ElementKind != core::FieldKind::Object) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            R"(a list in a list template lists a field of its row's item, such as "item.options")"
        );
    }
    return core::FieldKind::Object;
}

core::Result<void> CheckScreenPurpose(UiPurpose Purpose, std::string_view Path, std::string_view Kind) {
    switch (Purpose) {
        case UiPurpose::Runtime:
            if (core::IsEditorUiPath(Path)) {
                return core::Fail(
                    core::ErrorCode::Refused,
                    std::format("{} '{}' is for Editor UI (engine://ui/editor/...), not runtime UI", Kind, Path)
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
    return {};
}

core::Result<void> ReadList(
    const core::Json& Components,
    UiPurpose Purpose,
    const world::World* Game,
    const UiFileReader& ReadFile,
    const std::set<std::string, std::less<>>& Allowed,
    const UiStyles& Styles,
    const UiListItemKind* Row,
    UiListTemplates& Templates
) {
    const core::Json& List = Components[UiListComponent::DescribeType().Name];
    core::Result<UiBindSource> From = core::FieldCodec<UiBindSource>::FromJson(List["from"]);
    if (!From) {
        return core::Fail(From.error().Code, std::format("UiList: {}", From.error().Message));
    }
    core::Result<core::FieldKind> ElementKind =
        Row != nullptr ? FindRowListElementKind(*From, *Row) : FindListElementKind(Game, *From);
    if (!ElementKind) {
        return core::Fail(ElementKind.error().Code, std::format("UiList: {}", ElementKind.error().Message));
    }
    const std::string* Path = List["template"].AsString();
    if (Path == nullptr || Path->empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "UiList names its item file: \"template\"");
    }
    std::vector<std::string> Paths{*Path};
    for (const core::Json& Other : List["item_templates"].Elements()) {
        if (Other.AsString() == nullptr || Other.AsString()->empty()) {
            return core::Fail(core::ErrorCode::InvalidData, "UiList item_templates are item file paths");
        }
        Paths.push_back(*Other.AsString());
    }
    if (Components.Contains(UiTreeComponent::DescribeType().Name) && !List["virtual"].AsBool().value_or(false)) {
        return core::Fail(core::ErrorCode::InvalidData, R"(a UiTree's UiList is virtual: "virtual": true)");
    }
    if (Components.Contains(UiTreeComponent::DescribeType().Name) && *ElementKind != core::FieldKind::Object) {
        return core::Fail(core::ErrorCode::InvalidData, "a UiTree's items are objects with a whole-number \"depth\"");
    }
    const UiListItemKind Item{.ElementKind = *ElementKind};
    std::optional<f32> RowHeight;
    for (const std::string& TemplatePath : Paths) {
        if (core::Result<void> PurposeOk = CheckScreenPurpose(Purpose, TemplatePath, "template"); !PurposeOk) {
            return PurposeOk;
        }
        core::Result<core::Json> Template = ReadListTemplate(ReadFile, TemplatePath, Game, Item, Row == nullptr);
        if (!Template) {
            return core::Fail(std::move(Template).error());
        }
        if (List["virtual"].AsBool().value_or(false)) {
            if (core::Result<void> Virtual = CheckVirtualList(Components, *Template, TemplatePath); !Virtual) {
                return core::Fail(std::move(Virtual).error());
            }
            const std::optional<f32> Height = FindTemplateRowHeight(*Template);
            if (RowHeight.has_value() && Height != RowHeight) {
                return core::Fail(
                    core::ErrorCode::InvalidData,
                    std::format("template '{}': a virtual UiList's templates have the same row height", TemplatePath)
                );
            }
            RowHeight = Height;
        }
        if (core::Result<void> Checked = CheckScreenFile(*Template, Allowed, Styles); !Checked) {
            return core::Fail(
                Checked.error().Code,
                std::format("template '{}': {}", TemplatePath, Checked.error().Message)
            );
        }
        for (const core::Json& Entity : (*Template)["entities"].Elements()) {
            const core::Json& RowComponents = Entity["components"];
            if (!RowComponents.Contains(UiListComponent::DescribeType().Name)) {
                continue;
            }
            core::Result<void> Nested =
                ReadList(RowComponents, Purpose, Game, ReadFile, Allowed, Styles, &Item, Templates);
            if (!Nested) {
                return core::Fail(
                    Nested.error().Code,
                    std::format("template '{}': {}", TemplatePath, Nested.error().Message)
                );
            }
        }
        Templates.insert_or_assign(TemplatePath, std::move(*Template));
    }
    return {};
}

core::Result<UiListTemplates> ReadListTemplates(
    const core::Json& Screen,
    UiPurpose Purpose,
    const world::World* Game,
    const UiFileReader& ReadFile,
    const std::set<std::string, std::less<>>& Allowed,
    const UiStyles& Styles,
    const UiListItemKind* PreviewItem
) {
    UiListTemplates Templates;
    for (const core::Json& Entity : Screen["entities"].Elements()) {
        const core::Json& Components = Entity["components"];
        if (core::Result<void> Bound = CheckEntityBindings(Components, Game, PreviewItem); !Bound) {
            return core::Fail(std::move(Bound).error());
        }
        if (!Components.Contains(UiListComponent::DescribeType().Name)) {
            continue;
        }
        if (core::Result<void> Read =
                ReadList(Components, Purpose, Game, ReadFile, Allowed, Styles, nullptr, Templates);
            !Read) {
            return core::Fail(std::move(Read).error());
        }
    }
    return Templates;
}

}  // namespace

UiWorld::UiWorld(UiWorldConfig Config)
    : Self(std::make_unique<Impl>(std::move(Config))) {}

UiWorld::~UiWorld() = default;

UiPurpose UiWorld::GetPurpose() const noexcept {
    return Self->Purpose;
}

world::World& UiWorld::GetWorld() noexcept {
    return Self->Entities;
}

const world::World& UiWorld::GetWorld() const noexcept {
    return Self->Entities;
}

UiScheduler& UiWorld::GetSystems() noexcept {
    return Self->Systems;
}

UiInputUse UiWorld::HandleInput(const UiInput& Input) {
    PLANA_PROFILE_SCOPE("UiWorld::HandleInput");
    world::World& Entities = Self->Entities;
    auto* const Current = Entities.TryGetResource<UiInput>();
    auto* const Use = Entities.TryGetResource<UiInputUse>();
    if (Current == nullptr || Use == nullptr) {
        return {};
    }
    *Current = Input;
    *Use = UiInputUse{};
    Self->Systems.RunFrameStartSyncPoint(Entities);
    world::BasicSystemContext<UiStage> Context{.TargetWorld = &Entities, .Stage = UiStage::Focus};
    if (!Self->Systems.RunStage(UiStage::Focus, Context)) {
        return {};
    }
    return std::move(*Use);
}

bool UiWorld::Update(const UiFrameOptions& Options) {
    PLANA_PROFILE_SCOPE("UiWorld::Update");
    world::World& Entities = Self->Entities;
    Self->Images.ForgetSwapped(Options.ImageRevision);
    if (auto* Time = Entities.TryGetResource<UiTime>(); Time != nullptr) {
        Time->DeltaSec = std::max(0.0, Options.DeltaSec);
        Time->ElapsedSec += Time->DeltaSec;
        ++Time->Frame;
    }
    if (auto* Display = Entities.TryGetResource<UiViewport>(); Display != nullptr) {
        Display->WidthPixels = Options.DisplayWidthPixels;
        Display->HeightPixels = Options.DisplayHeightPixels;
    }
    if (auto* SafeArea = Entities.TryGetResource<UiSafeArea>(); SafeArea != nullptr) {
        *SafeArea = Options.SafeArea;
    }
    if (auto* View = Entities.TryGetResource<UiWorldView>(); View != nullptr) {
        *View = Options.WorldView;
    }
    if (auto* Scale = Entities.TryGetResource<UiScale>(); Scale != nullptr) {
        const f32 FitWidth = static_cast<f32>(Options.DisplayWidthPixels) / Scale->ReferenceWidthPixels;
        const f32 FitHeight = static_cast<f32>(Options.DisplayHeightPixels) / Scale->ReferenceHeightPixels;
        Scale->Factor = std::min(FitWidth, FitHeight) * Scale->UserScale;
    }

    if (auto* Frame = Entities.TryGetResource<UiBindingFrame>(); Frame != nullptr) {
        Frame->Begin(Self->Game);
        if (Self->Game != nullptr) {
            SyncListItems(Entities, Self->Templates, *Frame);
        }
    }
    Self->Systems.RunFrameStartSyncPoint(Entities);
    for (const UiStage Stage : world::StagesOf<UiStage>) {
        if (Stage == UiStage::Focus) {
            continue;
        }
        world::BasicSystemContext<UiStage> Context{.TargetWorld = &Entities, .Stage = Stage};
        if (!Self->Systems.RunStage(Stage, Context)) {
            return false;
        }
    }
    return true;
}

core::Result<void> UiWorld::OpenScreen(std::string_view Path, const core::Json& Screen) {
    if (IsScreenOpen(Path)) {
        return {};
    }
    core::Result<ScreenFile> Read = Self->ReadScreen(Path, Screen);
    if (!Read) {
        return core::Fail(std::move(Read).error());
    }
    std::vector<ScreenFile> Next = Self->Screens;
    Next.push_back(std::move(*Read));
    return Self->ShowScreens(std::move(Next));
}

core::Result<void> UiWorld::CloseScreen(std::string_view Path) {
    std::vector<ScreenFile> Next = Self->Screens;
    if (std::erase_if(Next, [&](const ScreenFile& Open) {
            return Open.Path == Path;
        }) == 0) {
        return core::Fail(core::ErrorCode::NotFound, std::format("screen '{}' is not open", Path));
    }
    return Self->ShowScreens(std::move(Next));
}

core::Result<void> UiWorld::LoadScreen(std::string_view Path, const core::Json& Screen) {
    core::Result<ScreenFile> Read = Self->ReadScreen(Path, Screen);
    if (!Read) {
        return core::Fail(std::move(Read).error());
    }
    std::vector<ScreenFile> Next;
    Next.push_back(std::move(*Read));
    return Self->ShowScreens(std::move(Next));
}

core::Result<void> UiWorld::ReloadScreen(std::string_view Path, const core::Json& Screen) {
    std::vector<ScreenFile> Next = Self->Screens;
    const auto Open = std::ranges::find(Next, Path, &ScreenFile::Path);
    if (Open == Next.end()) {
        return core::Fail(core::ErrorCode::NotFound, std::format("screen '{}' is not open", Path));
    }
    core::Result<ScreenFile> Read = Self->ReadScreen(Path, Screen);
    if (!Read) {
        return core::Fail(std::move(Read).error());
    }
    *Open = std::move(*Read);
    return Self->ShowScreens(std::move(Next));
}

void UiWorld::ClearScreens() {
    if (auto* Output = Self->Entities.TryGetResource<UiDrawOutput>(); Output != nullptr) {
        Output->DrawList.Clear();
    }
    if (Self->Screens.empty() && Self->StackScene.IsNull()) {
        return;
    }
    if (core::Result<void> Closed = Self->ShowScreens({}); !Closed) {
        PLANA_LOG_ERROR("UI screens did not close: {}", Closed.error().Message);
    }
}

std::vector<std::string> UiWorld::GetOpenScreens() const {
    std::vector<std::string> Paths;
    for (const ScreenFile& Open : Self->Screens) {
        Paths.push_back(Open.Path);
    }
    return Paths;
}

bool UiWorld::IsScreenOpen(std::string_view Path) const {
    return std::ranges::find(Self->Screens, Path, &ScreenFile::Path) != Self->Screens.end();
}

core::Result<ScreenFile> UiWorld::Impl::ReadScreen(std::string_view Path, const core::Json& Screen) const {
    if (ScreenComponents.empty()) {
        return core::Fail(core::ErrorCode::Refused, "the UI world has no UI (RegisterUi)");
    }
    if (core::Result<void> PurposeOk = CheckScreenPurpose(Purpose, Path, "screen"); !PurposeOk) {
        return core::Fail(std::move(PurposeOk).error());
    }
    const auto Failed = [&](const core::Error& Error) {
        return core::Fail(Error.Code, std::format("screen '{}': {}", Path, Error.Message));
    };
    const auto* Styles = Entities.TryGetResource<UiStyles>();
    if (core::Result<void> Checked = CheckScreenFile(Screen, ScreenComponents, *Styles); !Checked) {
        return Failed(Checked.error());
    }
    ScreenFile Read{.Path = std::string(Path)};
    if (core::Result<UiInputMode> Mode = ReadInputMode(Screen); Mode) {
        Read.InputMode = *Mode;
    } else {
        return Failed(Mode.error());
    }
    if (const core::Json& Cancel = Screen[UiCancelActionKey]; !Cancel.IsNull()) {
        const std::string* Name = Cancel.AsString();
        if (Read.InputMode != UiInputMode::Menu || Name == nullptr ||
            !std::ranges::binary_search(ActionNames, core::StringId::FromText(*Name))) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format(
                    "screen '{}': cancel_action is a menu's (\"input_mode\": \"menu\") UI action the game handles "
                    "(GameComponentRegistrar::RegisterUiAction)",
                    Path
                )
            );
        }
        Read.CancelAction = core::StringId::FromText(*Name);
    }
    std::optional<UiListItemKind> PreviewKind;
    if (Screen.Contains(UiPreviewItemKey)) {
        core::Result<UiListItemKind> Kind = ReadPreviewItemKind(Screen[UiPreviewItemKey]);
        if (!Kind) {
            return Failed(Kind.error());
        }
        PreviewKind = *Kind;
        Read.PreviewItem = Screen[UiPreviewItemKey];
    }
    core::Result<UiListTemplates> ListTemplates = ReadListTemplates(
        Screen,
        Purpose,
        Game,
        ReadFile,
        ScreenComponents,
        *Styles,
        PreviewKind.has_value() ? &*PreviewKind : nullptr
    );
    if (!ListTemplates) {
        return Failed(ListTemplates.error());
    }
    if (core::Result<void> Actions = CheckScreenActions(Screen, ActionNames); !Actions) {
        return Failed(Actions.error());
    }
    for (auto& [TemplatePath, Template] : *ListTemplates) {
        if (core::Result<void> Actions = CheckScreenActions(Template, ActionNames); !Actions) {
            return core::Fail(
                Actions.error().Code,
                std::format("template '{}': {}", TemplatePath, Actions.error().Message)
            );
        }
        if (core::Result<void> Hierarchy = ResolveAndCheckScreenHierarchy(Entities, Template, TemplatePath);
            !Hierarchy) {
            return core::Fail(
                Hierarchy.error().Code,
                std::format("template '{}': {}", TemplatePath, Hierarchy.error().Message)
            );
        }
    }
    Read.Templates = std::move(*ListTemplates);
    Read.Scene = Screen;
    Read.Scene["scene_name"] = Screen["screen"];
    for (const std::string_view ScreenOnly : {UiPreviewItemKey, UiInputModeKey, UiCancelActionKey}) {
        Read.Scene.Erase(ScreenOnly);
    }
    if (core::Result<void> Hierarchy = ResolveAndCheckScreenHierarchy(Entities, Read.Scene, Path); !Hierarchy) {
        return Failed(Hierarchy.error());
    }
    return Read;
}

core::Result<void> UiWorld::Impl::ShowScreens(std::vector<ScreenFile> Next) {
    if (std::ranges::count_if(Next, [](const ScreenFile& Open) {
            return Open.PreviewItem.has_value();
        }) > 1) {
        return core::Fail(core::ErrorCode::Refused, "only one open screen at a time shows a preview_item");
    }
    core::Json Scene = core::Json::MakeObject();
    core::Json SceneEntities = core::Json::MakeArray();
    if (!Next.empty()) {
        Scene = Next.back().Scene;
        for (const ScreenFile& Open : Next) {
            for (const core::Json& Entity : Open.Scene["entities"].Elements()) {
                SceneEntities.PushBack(Entity);
            }
        }
    } else {
        Scene["schema_version"] = world::SceneSerializer::CurrentSchemaVersion;
        Scene["scene_name"] = "";
    }
    Scene["entities"] = std::move(SceneEntities);
    const core::Result<void> Loaded = StackScene.IsNull()
        ? world::SceneSerializer::FromJson(Entities, Scene)
        : world::SceneSerializer::HotReloadFromJson(Entities, Scene, &StackScene);
    if (!Loaded) {
        const std::string_view Path = Next.empty() ? std::string_view("(none)") : std::string_view(Next.back().Path);
        return core::Fail(Loaded.error().Code, std::format("screen '{}': {}", Path, Loaded.error().Message));
    }

    auto& Shown = *Entities.TryGetResource<UiScreens>();
    auto& Focus = *Entities.TryGetResource<InputFocus>();
    std::vector<UiScreenLayer> Layers;
    UiListTemplates OpenTemplates;
    std::optional<core::Json> PreviewItem;
    for (const ScreenFile& Open : Next) {
        UiScreenLayer Layer{.Path = Open.Path, .InputMode = Open.InputMode, .CancelAction = Open.CancelAction};
        if (const auto Kept = std::ranges::find(Shown.Layers, Open.Path, &UiScreenLayer::Path);
            Kept != Shown.Layers.end()) {
            Layer.SavedFocus = Kept->SavedFocus;
        }
        for (const core::Json& Entity : Open.Scene["entities"].Elements()) {
            const std::optional<core::Uuid> Id = core::Uuid::Parse(*Entity["uuid"].AsString());
            if (Id.has_value() && !Entity["components"].Contains(world::ChildOfComponent::DescribeType().Name)) {
                Layer.Roots.push_back(Entities.MakeRef(Entities.FindEntityByUuid(*Id)));
            }
        }
        Layers.push_back(std::move(Layer));
        for (const auto& [TemplatePath, Template] : Open.Templates) {
            OpenTemplates.insert_or_assign(TemplatePath, Template);
        }
        if (Open.PreviewItem.has_value()) {
            PreviewItem = Open.PreviewItem;
        }
    }
    const std::string_view OldTop = Shown.Layers.empty() ? std::string_view() : Shown.Layers.back().Path;
    const std::string_view NewTop = Layers.empty() ? std::string_view() : Layers.back().Path;
    if (OldTop != NewTop) {
        for (UiScreenLayer& Layer : Layers) {
            if (Layer.Path == OldTop) {
                Layer.SavedFocus = Focus.Focused;
            }
        }
        Focus.Focused = Layers.empty() ? world::EntityRef{} : Layers.back().SavedFocus;
    }
    Shown.Layers = std::move(Layers);
    Entities.TryGetResource<UiPreviewItem>()->Value = std::move(PreviewItem);
    Screens = std::move(Next);
    StackScene = std::move(Scene);
    Templates = std::move(OpenTemplates);
    return {};
}

void UiWorld::SetActionNames(std::vector<core::StringId> Names) {
    std::ranges::sort(Names);
    Self->ActionNames = std::move(Names);
}

void UiWorld::SetGameWorld(const world::World* Game) noexcept {
    Self->Game = Game;
}

core::Result<void> UiWorld::LoadStyles() {
    auto* Current = Self->Entities.TryGetResource<UiStyles>();
    if (Current == nullptr) {
        return core::Fail(core::ErrorCode::Refused, "the UI world has no UI (RegisterUi)");
    }
    if (!Self->ReadFile) {
        return core::Fail(core::ErrorCode::Refused, "the UI has no file reader (UiWorldConfig::ReadFile)");
    }
    core::Result<UiStyles> Loaded = ReadStyleFiles(Self->ReadFile);
    if (!Loaded) {
        return core::Fail(std::move(Loaded).error());
    }
    for (const ScreenFile& Open : Self->Screens) {
        if (core::Result<void> Checked = CheckScreenStyles(Open.Scene, *Loaded); !Checked) {
            return core::Fail(
                Checked.error().Code,
                std::format("screen '{}' with the new styles: {}", Open.Path, Checked.error().Message)
            );
        }
    }
    for (const auto& [TemplatePath, Template] : Self->Templates) {
        if (core::Result<void> Checked = CheckScreenStyles(Template, *Loaded); !Checked) {
            return core::Fail(
                Checked.error().Code,
                std::format("template '{}' with the new styles: {}", TemplatePath, Checked.error().Message)
            );
        }
    }
    *Current = std::move(*Loaded);
    return {};
}

UiStartLanguage PickStartLanguage(const UiStartLanguageOptions& Options) {
    const auto Supported = [&Options](std::string_view Language) {
        return std::ranges::find(Options.SupportedLanguages, Language) != Options.SupportedLanguages.end();
    };
    if (!Options.Chosen.empty() && Supported(Options.Chosen)) {
        return UiStartLanguage{.Language = std::string(Options.Chosen), .Source = UiLanguageSource::Chosen};
    }
    for (const std::string& OsLanguage : Options.OsLanguages) {
        const std::string_view LanguagePart = std::string_view(OsLanguage).substr(0, OsLanguage.find('-'));
        for (const std::string_view Candidate : {std::string_view(OsLanguage), LanguagePart}) {
            if (Supported(Candidate)) {
                return UiStartLanguage{.Language = std::string(Candidate), .Source = UiLanguageSource::Os};
            }
        }
    }
    return UiStartLanguage{.Language = std::string(Options.DefaultLanguage), .Source = UiLanguageSource::Default};
}

core::Result<void> UiWorld::SetLanguage(std::string_view Language) {
    auto* Locale = Self->Entities.TryGetResource<UiLocale>();
    auto* Table = Self->Entities.TryGetResource<UiStringTable>();
    if (Locale == nullptr || Table == nullptr) {
        return core::Fail(core::ErrorCode::Refused, "the UI world has no UI (RegisterUi)");
    }
    if (Self->DefaultLanguage.empty() || !Self->ReadFile) {
        return core::Fail(
            core::ErrorCode::Refused,
            "the UI has no default language or file reader (UiWorldConfig::DefaultLanguage, ReadFile)"
        );
    }
    if (!IsLanguageCode(Language)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(R"('{}' is not a language code: lowercase letters, digits and '-', such as "ko")", Language)
        );
    }
    auto Shown = LoadLanguageStrings(Self->ReadFile, Language);
    if (!Shown) {
        return core::Fail(Shown.error().Code, Shown.error().Message);
    }
    UiStringTable Loaded;
    if (Language != Self->DefaultLanguage) {
        auto Fallback = LoadLanguageStrings(Self->ReadFile, Self->DefaultLanguage);
        if (!Fallback) {
            return core::Fail(Fallback.error().Code, std::format("default language: {}", Fallback.error().Message));
        }
        Loaded.FallbackStrings = std::move(*Fallback);
    }
    Loaded.Strings = std::move(*Shown);
    *Table = std::move(Loaded);
    Locale->Language = std::string(Language);
    return {};
}

void UiWorld::SetPseudoLocalized(bool PseudoLocalized) {
    if (auto* Locale = Self->Entities.TryGetResource<UiLocale>(); Locale != nullptr) {
        Locale->PseudoLocalized = PseudoLocalized;
    }
}

const core::UiDrawList& UiWorld::GetDrawList() const noexcept {
    const UiDrawOutput* Output = Self->Entities.TryGetResource<UiDrawOutput>();
    return Output != nullptr ? Output->DrawList : Self->NoDrawList;
}

void UiWorld::SetTexture(core::StringId Name, UiImageInfo Texture) {
    if (auto* Textures = Self->Entities.TryGetResource<UiTextures>(); Textures != nullptr) {
        Textures->Textures.insert_or_assign(Name, Texture);
    }
}

void UiWorld::SetDrawing(core::StringId Name, UiDrawing Drawing) {
    if (auto* Drawings = Self->Entities.TryGetResource<UiDrawings>(); Drawings != nullptr) {
        Drawings->Drawings.insert_or_assign(Name, std::move(Drawing));
    }
}

bool UiWorld::EditText(std::string_view EntityName, std::string Text) {
    world::World& Ui = Self->Entities;
    const world::EntityId Field = Ui.FindEntityByName(EntityName);
    auto* Input = Field.IsValid() ? Ui.TryGet<TextInputComponent>(Field) : nullptr;
    auto* State = Field.IsValid() ? Ui.TryGet<TextInputRuntimeComponent>(UiWrite, Field) : nullptr;
    auto* Focus = Ui.TryGetResource<InputFocus>();
    if (Input == nullptr || State == nullptr || Focus == nullptr) {
        return false;
    }
    Input->Text = std::move(Text);
    State->Editing = true;
    State->CaretByte = static_cast<u32>(Input->Text.size());
    State->AnchorByte = State->CaretByte;
    State->Composition.clear();
    Focus->Focused = Ui.MakeRef(Field);
    return true;
}

std::optional<UiNodeRect> UiWorld::FindNodeRect(std::string_view EntityName) const {
    const world::EntityId Entity = Self->Entities.FindEntityByName(EntityName);
    const auto* Placed = Entity.IsValid() ? Self->Entities.TryGet<NodeRuntimeComponent>(Entity) : nullptr;
    if (Placed == nullptr || !Placed->Shown) {
        return std::nullopt;
    }
    return UiNodeRect{.MinPixels = Placed->PositionPixels, .SizePixels = Placed->SizePixels};
}

UiGlyphAtlasInfo UiWorld::GetGlyphAtlas() const noexcept {
    return Self->Text.GetAtlas();
}

void UiWorld::SetGlyphAtlasTexture(u32 BindlessTextureIndex) noexcept {
    Self->Text.SetAtlasTexture(BindlessTextureIndex);
}

core::Json UiWorld::Inspect() const {
    core::Json Result = core::Json::MakeObject();
    Result["purpose"] = Self->Purpose == UiPurpose::Editor ? "editor" : "runtime";
    Result["entities"] = static_cast<u64>(Self->Entities.GetAliveEntityCount());
    Result["layout_nodes"] = static_cast<u64>(Self->Layout.GetNodeCount());
    Result["fonts"] = static_cast<u64>(Self->Text.GetFontCount());
    Result["atlas_glyphs"] = static_cast<u64>(Self->Text.GetAtlasGlyphCount());
    Result["images"] = static_cast<u64>(Self->Images.GetImageCount());
    core::Json Screens = core::Json::MakeArray();
    if (const UiScreens* Open = Self->Entities.TryGetResource<UiScreens>(); Open != nullptr) {
        for (const UiScreenLayer& Layer : Open->Layers) {
            Screens.PushBack(
                core::Json{
                    {"path", Layer.Path},
                    {"input_mode", Layer.InputMode == UiInputMode::Menu ? "menu" : "game"},
                    {"cancel_action", std::string(Layer.CancelAction.GetText())},
                }
            );
        }
    }
    Result["screens"] = std::move(Screens);
    Result["focus"] = core::Json();
    if (const InputFocus* Focus = Self->Entities.TryGetResource<InputFocus>(); Focus != nullptr) {
        if (const world::EntityId Focused = Self->Entities.Resolve(Focus->Focused); Focused.IsValid()) {
            const auto* Name = Self->Entities.TryGet<world::NameComponent>(Focused);
            Result["focus"] = core::Json{
                {"uuid", Self->Entities.GetUuid(Focused).ToString()},
                {"name", Name != nullptr ? Name->Name : std::string()},
            };
        }
    }
    if (const UiScale* Scale = Self->Entities.TryGetResource<UiScale>(); Scale != nullptr) {
        Result["scale_factor"] = Scale->Factor;
    }
    if (const UiLocale* Locale = Self->Entities.TryGetResource<UiLocale>(); Locale != nullptr) {
        Result["language"] = Locale->Language;
        Result["default_language"] = Locale->DefaultLanguage;
        Result["pseudo_localized"] = Locale->PseudoLocalized;
    }
    if (const UiStyles* Styles = Self->Entities.TryGetResource<UiStyles>(); Styles != nullptr) {
        Result["text_styles"] = static_cast<u64>(Styles->TextStyles.size());
        Result["panel_styles"] = static_cast<u64>(Styles->PanelStyles.size());
        Result["button_styles"] = static_cast<u64>(Styles->ButtonStyles.size());
    }
    if (const UiTime* Time = Self->Entities.TryGetResource<UiTime>(); Time != nullptr) {
        Result["frame"] = Time->Frame;
    }
    Result["draw_commands"] = static_cast<u64>(GetDrawList().Commands.size());
    Result["systems"] = Self->Systems.Inspect();
    return Result;
}

core::Result<UiStringTable> UiStringTable::FromJson(const core::Json& Table) {
    if (!Table.IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, "a string table is one object of keys and strings");
    }
    UiStringTable Out;
    for (const auto& [Key, Value] : Table.Members()) {
        const std::string* Text = Value.AsString();
        if (Text == nullptr) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("string table key '{}': not a string", Key));
        }
        Out.Strings.emplace(core::StringId::FromText(Key), *Text);
    }
    return Out;
}

namespace {

template <typename ComponentType>
void RegisterScreenComponent(world::World& Entities, std::set<std::string, std::less<>>& ScreenComponents) {
    Entities.RegisterComponent<ComponentType>();
    ScreenComponents.insert(ComponentType::DescribeType().Name);
}

}  // namespace

core::Result<void> RegisterUi(UiWorld& Ui) {
    world::World& Entities = Ui.GetWorld();
    std::set<std::string, std::less<>>& ScreenComponents = Ui.Self->ScreenComponents;
    RegisterScreenComponent<NodeComponent>(Entities, ScreenComponents);
    Entities.RegisterComponent<NodeRuntimeComponent>();
    RegisterScreenComponent<PanelComponent>(Entities, ScreenComponents);
    RegisterScreenComponent<ZIndexComponent>(Entities, ScreenComponents);
    RegisterScreenComponent<ScrollPositionComponent>(Entities, ScreenComponents);
    RegisterScreenComponent<ImageNodeComponent>(Entities, ScreenComponents);
    RegisterScreenComponent<InputPromptComponent>(Entities, ScreenComponents);
    RegisterScreenComponent<VideoNodeComponent>(Entities, ScreenComponents);
    RegisterScreenComponent<UiTransformComponent>(Entities, ScreenComponents);
    RegisterScreenComponent<UiOpacityComponent>(Entities, ScreenComponents);
    RegisterScreenComponent<UiWorldAnchorComponent>(Entities, ScreenComponents);
    RegisterScreenComponent<UiTransitionComponent>(Entities, ScreenComponents);
    Entities.RegisterComponent<UiTransitionRuntimeComponent>();
    RegisterScreenComponent<UiClipComponent>(Entities, ScreenComponents);
    Entities.RegisterComponent<UiClipRuntimeComponent>();
    RegisterScreenComponent<TextComponent>(Entities, ScreenComponents);
    RegisterScreenComponent<TextLayoutComponent>(Entities, ScreenComponents);
    RegisterScreenComponent<UiBindComponent>(Entities, ScreenComponents);
    RegisterScreenComponent<UiListComponent>(Entities, ScreenComponents);
    Entities.RegisterComponent<UiListRuntimeComponent>();
    RegisterScreenComponent<UiTreeComponent>(Entities, ScreenComponents);
    Entities.RegisterComponent<UiTreeRuntimeComponent>();
    RegisterScreenComponent<TreeToggleComponent>(Entities, ScreenComponents);
    RegisterScreenComponent<ButtonComponent>(Entities, ScreenComponents);
    Entities.RegisterComponent<InteractionRuntimeComponent>();
    RegisterScreenComponent<UiActionComponent>(Entities, ScreenComponents);
    RegisterScreenComponent<CheckboxComponent>(Entities, ScreenComponents);
    RegisterScreenComponent<SliderComponent>(Entities, ScreenComponents);
    RegisterScreenComponent<DropdownComponent>(Entities, ScreenComponents);
    Entities.RegisterComponent<DropdownRuntimeComponent>();
    RegisterScreenComponent<PopupComponent>(Entities, ScreenComponents);
    RegisterScreenComponent<MenuComponent>(Entities, ScreenComponents);
    Entities.RegisterComponent<MenuRuntimeComponent>();
    RegisterScreenComponent<TooltipComponent>(Entities, ScreenComponents);
    RegisterScreenComponent<TabsComponent>(Entities, ScreenComponents);
    RegisterScreenComponent<TabPageComponent>(Entities, ScreenComponents);
    RegisterScreenComponent<TabButtonComponent>(Entities, ScreenComponents);
    RegisterScreenComponent<SplitterComponent>(Entities, ScreenComponents);
    Entities.RegisterComponent<SplitterRuntimeComponent>();
    RegisterScreenComponent<TextureNodeComponent>(Entities, ScreenComponents);
    RegisterScreenComponent<DrawingNodeComponent>(Entities, ScreenComponents);
    RegisterScreenComponent<DragSourceComponent>(Entities, ScreenComponents);
    RegisterScreenComponent<DropTargetComponent>(Entities, ScreenComponents);
    RegisterScreenComponent<TextInputComponent>(Entities, ScreenComponents);
    Entities.RegisterComponent<TextInputRuntimeComponent>();
    RegisterScreenComponent<GlobalZIndexComponent>(Entities, ScreenComponents);
    Entities.RegisterComponent<TextRuntimeComponent>();
    ScreenComponents.insert(world::ChildOfComponent::DescribeType().Name);
    ScreenComponents.insert(world::VisibilityComponent::DescribeType().Name);
    Entities.SetResource(UiTime{});
    Entities.SetResource(UiViewport{});
    Entities.SetResource(UiWorldView{});
    Entities.SetResource(UiScale{});
    Entities.SetResource(UiSafeArea{});
    Entities.SetResource(UiDrawOutput{});
    Entities.SetResource(UiInput{});
    Entities.SetResource(InputFocus{});
    Entities.SetResource(UiInputUse{});
    Entities.SetResource(UiStringTable{});
    Entities.SetResource(UiStyles{});
    Entities.SetResource(UiBindingFrame{});
    Entities.SetResource(UiPreviewItem{});
    Entities.SetResource(UiTextures{});
    Entities.SetResource(UiDrawings{});
    Entities.SetResource(UiDrag{});
    Entities.SetResource(UiScrollBarDrag{});
    Entities.SetResource(UiPointer{});
    Entities.SetResource(UiScreens{});
    Entities.SetResource(
        UiLocale{.Language = {}, .DefaultLanguage = Ui.Self->DefaultLanguage, .PseudoLocalized = false}
    );
    Entities.SetService(Ui.Self->Layout);
    Entities.SetService(Ui.Self->Text);
    Entities.SetService(Ui.Self->Images);
    Entities.SetService(Ui.Self->Videos);

    UiScheduler& Systems = Ui.GetSystems();
    if (core::Result<void> Added = AddFocusSystems(Systems); !Added) {
        return Added;
    }
    if (core::Result<void> Added = AddTextInputSystems(Systems); !Added) {
        return Added;
    }
    if (core::Result<void> Added = AddBindSystems(Systems); !Added) {
        return Added;
    }
    if (core::Result<void> Added = AddTextSystems(Systems); !Added) {
        return Added;
    }
    if (core::Result<void> Added = AddLayoutSystems(Systems); !Added) {
        return Added;
    }
    if (core::Result<void> Added = AddTransitionSystems(Systems); !Added) {
        return Added;
    }
    if (core::Result<void> Added = AddClipSystems(Systems); !Added) {
        return Added;
    }
    if (core::Result<void> Added = AddStackSystems(Systems); !Added) {
        return Added;
    }
    return Systems.Build();
}

}  // namespace plana::ui

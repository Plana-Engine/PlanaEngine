#include "plana/ui/UiWorld.h"

#include <algorithm>
#include <format>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "UiSystems.h"
#include "UiText.h"
#include "plana/core/Profiler.h"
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

// A language code names the string table files, so only lowercase letters, digits and '-' ("ko", "en-us").
bool IsLanguageCode(std::string_view Code) {
    return !Code.empty() && Code.size() <= 16 && std::ranges::all_of(Code, [](char Character) {
        return (Character >= 'a' && Character <= 'z') || (Character >= '0' && Character <= '9') || Character == '-';
    });
}

// One language's strings: its engine table, then its game table over it. NotFound when neither file exists.
core::Result<UiStrings> LoadLanguageStrings(const UiFileReader& ReadFile, std::string_view Language) {
    UiStrings Strings;
    bool AnyTable = false;
    for (const std::string_view Root : {"engine://", "game://"}) {
        const std::string Path = std::format("{}loc/{}.json", Root, Language);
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
                "language '{0}' has no string table: neither engine://loc/{0}.json nor game://loc/{0}.json exists",
                Language
            )
        );
    }
    return Strings;
}

}  // namespace

struct UiWorld::Impl {
    explicit Impl(UiWorldConfig Config)
        : ReadFile(Config.ReadFile)
        , DefaultLanguage(std::move(Config.DefaultLanguage))
        , Text(std::move(Config.ReadFile), Config.GlyphAtlasSizePixels)
        , Images(std::move(Config.ResolveImage)) {}

    UiFileReader ReadFile;
    std::string DefaultLanguage;

    world::World Entities;
    UiScheduler Systems;
    UiLayoutService Layout;
    UiTextService Text;
    UiImageService Images;
    core::UiDrawList NoDrawList;
    // Components a screen file may hold: the UI's own and the hierarchy and visibility the game World shares.
    std::set<std::string, std::less<>> ScreenComponents;
    std::string ScreenPath;
    core::Json ScreenJson;
    const world::World* Game = nullptr;
    // The UiList templates the loaded screen names.
    UiListTemplates Templates;
    // The UI actions the game handles (SetActionNames), sorted.
    std::vector<core::StringId> ActionNames;
};

namespace {

// That the style a screen component names (its "style" field) exists in Styles.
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
            std::format(R"('{}' names a {} style: "style": "<name>" (ui/styles.json))", Component, Kind)
        );
    }
    if (!Find(core::StringId::FromText(*Name))) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("'{}' names {} style '{}', which ui/styles.json does not have", Component, Kind, *Name)
        );
    }
    return {};
}

// That every style a screen's components name exists.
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
            }
            if (!Named) {
                return Named;
            }
        }
    }
    return {};
}

// A screen file's header, that every component of every entity is one a screen may hold, and that every style it
// names exists.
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

// That every UiAction of a screen (or template) names an action the game handles.
core::Result<void> CheckScreenActions(const core::Json& Screen, std::span<const core::StringId> ActionNames) {
    for (const core::Json& Entity : Screen["entities"].Elements()) {
        const core::Json& Action = Entity["components"][UiActionComponent::DescribeType().Name];
        if (!Action.IsObject()) {
            continue;
        }
        const std::string* Name = Action["name"].AsString();
        if (Name == nullptr || Name->empty()) {
            return core::Fail(core::ErrorCode::InvalidData, R"('UiAction' names its action: "name": "memo.close")");
        }
        if (!std::ranges::binary_search(ActionNames, core::StringId::FromText(*Name))) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format(
                    "UiAction '{}' is not an action the game handles (GameComponentRegistrar::RegisterUiAction)",
                    *Name
                )
            );
        }
    }
    return {};
}

// Reads every style file that exists; the engine's must.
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

// The kind of a template's preview_item: what its "item" sources read when the template is shown alone.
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

// Checks the bindings of a screen's entities and reads and checks every UiList template it names.
core::Result<UiListTemplates> ReadListTemplates(
    const core::Json& Screen,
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
        const core::Json& List = Components[UiListComponent::DescribeType().Name];
        core::Result<UiBindSource> From = core::FieldCodec<UiBindSource>::FromJson(List["from"]);
        if (!From) {
            return core::Fail(From.error().Code, std::format("UiList: {}", From.error().Message));
        }
        core::Result<core::FieldKind> ElementKind = FindListElementKind(Game, *From);
        if (!ElementKind) {
            return core::Fail(ElementKind.error().Code, std::format("UiList: {}", ElementKind.error().Message));
        }
        const std::string* Path = List["template"].AsString();
        if (Path == nullptr || Path->empty()) {
            return core::Fail(core::ErrorCode::InvalidData, "UiList names its item file: \"template\"");
        }
        core::Result<core::Json> Template = ReadTemplate(ReadFile, *Path);
        if (!Template) {
            return core::Fail(std::move(Template).error());
        }
        const UiListItemKind Item{.ElementKind = *ElementKind};
        usize Roots = 0;
        for (const core::Json& TemplateEntity : (*Template)["entities"].Elements()) {
            const core::Json& TemplateComponents = TemplateEntity["components"];
            Roots += TemplateComponents.Contains(world::ChildOfComponent::DescribeType().Name) ? 0u : 1u;
            if (TemplateComponents.Contains(UiListComponent::DescribeType().Name)) {
                return core::Fail(core::ErrorCode::Unsupported, std::format("template '{}': lists do not nest", *Path));
            }
            if (core::Result<void> Bound = CheckEntityBindings(TemplateComponents, Game, &Item); !Bound) {
                return core::Fail(Bound.error().Code, std::format("template '{}': {}", *Path, Bound.error().Message));
            }
        }
        if (Roots != 1) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("template '{}' needs exactly one root", *Path));
        }
        if (core::Result<void> Checked = CheckScreenFile(*Template, Allowed, Styles); !Checked) {
            return core::Fail(Checked.error().Code, std::format("template '{}': {}", *Path, Checked.error().Message));
        }
        Templates.insert_or_assign(*Path, std::move(*Template));
    }
    return Templates;
}

}  // namespace

UiWorld::UiWorld(UiWorldConfig Config)
    : Self(std::make_unique<Impl>(std::move(Config))) {}

UiWorld::~UiWorld() = default;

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
    if (auto* Scale = Entities.TryGetResource<UiScale>(); Scale != nullptr) {
        const f32 FitWidth = static_cast<f32>(Options.DisplayWidthPixels) / Scale->ReferenceWidthPixels;
        const f32 FitHeight = static_cast<f32>(Options.DisplayHeightPixels) / Scale->ReferenceHeightPixels;
        Scale->Factor = std::min(FitWidth, FitHeight) * Scale->UserScale;
    }

    SyncListItems(Entities, Self->Templates, Self->Game);
    Self->Systems.RunFrameStartSyncPoint(Entities);
    for (const UiStage Stage : world::StagesOf<UiStage>) {
        // HandleInput runs Focus before the game's ticks.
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

core::Result<void> UiWorld::LoadScreen(std::string_view Path, const core::Json& Screen) {
    if (Self->ScreenComponents.empty()) {
        return core::Fail(core::ErrorCode::Refused, "the UI world has no UI (RegisterUi)");
    }
    const auto* Styles = Self->Entities.TryGetResource<UiStyles>();
    if (core::Result<void> Checked = CheckScreenFile(Screen, Self->ScreenComponents, *Styles); !Checked) {
        return core::Fail(Checked.error().Code, std::format("screen '{}': {}", Path, Checked.error().Message));
    }
    // A list template opened alone (a designer's preview) shows its preview_item where a list shows each item.
    std::optional<UiListItemKind> PreviewKind;
    if (Screen.Contains(UiPreviewItemKey)) {
        core::Result<UiListItemKind> Kind = ReadPreviewItemKind(Screen[UiPreviewItemKey]);
        if (!Kind) {
            return core::Fail(Kind.error().Code, std::format("screen '{}': {}", Path, Kind.error().Message));
        }
        PreviewKind = *Kind;
    }
    core::Result<UiListTemplates> Templates = ReadListTemplates(
        Screen,
        Self->Game,
        Self->ReadFile,
        Self->ScreenComponents,
        *Styles,
        PreviewKind.has_value() ? &*PreviewKind : nullptr
    );
    if (!Templates) {
        return core::Fail(Templates.error().Code, std::format("screen '{}': {}", Path, Templates.error().Message));
    }
    if (core::Result<void> Actions = CheckScreenActions(Screen, Self->ActionNames); !Actions) {
        return core::Fail(Actions.error().Code, std::format("screen '{}': {}", Path, Actions.error().Message));
    }
    for (const auto& [TemplatePath, Template] : *Templates) {
        if (core::Result<void> Actions = CheckScreenActions(Template, Self->ActionNames); !Actions) {
            return core::Fail(
                Actions.error().Code,
                std::format("template '{}': {}", TemplatePath, Actions.error().Message)
            );
        }
    }
    // The scene loader reads the screen's name as the world's scene name.
    core::Json AsScene = Screen;
    AsScene["scene_name"] = Screen["screen"];
    const bool Reload = Path == Self->ScreenPath;
    const core::Result<void> Loaded = Reload
        ? world::SceneSerializer::HotReloadFromJson(Self->Entities, AsScene, &Self->ScreenJson)
        : world::SceneSerializer::FromJson(Self->Entities, AsScene);
    if (!Loaded) {
        return core::Fail(Loaded.error().Code, std::format("screen '{}': {}", Path, Loaded.error().Message));
    }
    Self->Entities.TryGetResource<UiPreviewItem>()->Value =
        PreviewKind.has_value() ? std::optional<core::Json>(Screen[UiPreviewItemKey]) : std::nullopt;
    Self->ScreenPath = std::string(Path);
    Self->ScreenJson = std::move(AsScene);
    Self->Templates = std::move(*Templates);
    return {};
}

void UiWorld::SetActionNames(std::vector<core::StringId> Names) {
    std::ranges::sort(Names);
    Self->ActionNames = std::move(Names);
}

void UiWorld::SetGameWorld(const world::World* Game) noexcept {
    Self->Game = Game;
    if (auto* Linked = Self->Entities.TryGetResource<UiGameWorld>(); Linked != nullptr) {
        Linked->Game = Game;
    }
}

const std::string& UiWorld::GetScreenPath() const noexcept {
    return Self->ScreenPath;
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
    if (!Self->ScreenPath.empty()) {
        if (core::Result<void> Checked = CheckScreenStyles(Self->ScreenJson, *Loaded); !Checked) {
            return core::Fail(
                Checked.error().Code,
                std::format("screen '{}' with the new styles: {}", Self->ScreenPath, Checked.error().Message)
            );
        }
        for (const auto& [TemplatePath, Template] : Self->Templates) {
            if (core::Result<void> Checked = CheckScreenStyles(Template, *Loaded); !Checked) {
                return core::Fail(
                    Checked.error().Code,
                    std::format("template '{}' with the new styles: {}", TemplatePath, Checked.error().Message)
                );
            }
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

UiGlyphAtlasInfo UiWorld::GetGlyphAtlas() const noexcept {
    return Self->Text.GetAtlas();
}

void UiWorld::SetGlyphAtlasTexture(u32 BindlessTextureIndex) noexcept {
    Self->Text.SetAtlasTexture(BindlessTextureIndex);
}

core::Json UiWorld::Inspect() const {
    core::Json Result = core::Json::MakeObject();
    Result["entities"] = static_cast<u64>(Self->Entities.GetAliveEntityCount());
    Result["layout_nodes"] = static_cast<u64>(Self->Layout.GetNodeCount());
    Result["fonts"] = static_cast<u64>(Self->Text.GetFontCount());
    Result["atlas_glyphs"] = static_cast<u64>(Self->Text.GetAtlasGlyphCount());
    Result["images"] = static_cast<u64>(Self->Images.GetImageCount());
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

core::Result<void> RegisterUi(UiWorld& Ui) {
    world::World& Entities = Ui.GetWorld();
    std::set<std::string, std::less<>>& ScreenComponents = Ui.Self->ScreenComponents;
    const auto RegisterScreenComponent = [&]<typename ComponentType>() {
        (void)Entities.RegisterComponent<ComponentType>();
        ScreenComponents.insert(ComponentType::DescribeType().Name);
    };
    RegisterScreenComponent.operator()<NodeComponent>();
    (void)Entities.RegisterComponent<NodeRuntimeComponent>();
    RegisterScreenComponent.operator()<PanelComponent>();
    RegisterScreenComponent.operator()<ZIndexComponent>();
    RegisterScreenComponent.operator()<ScrollPositionComponent>();
    RegisterScreenComponent.operator()<ImageNodeComponent>();
    RegisterScreenComponent.operator()<UiTransformComponent>();
    RegisterScreenComponent.operator()<UiOpacityComponent>();
    RegisterScreenComponent.operator()<UiTransitionComponent>();
    (void)Entities.RegisterComponent<UiTransitionRuntimeComponent>();
    RegisterScreenComponent.operator()<TextComponent>();
    RegisterScreenComponent.operator()<TextLayoutComponent>();
    RegisterScreenComponent.operator()<UiBindComponent>();
    RegisterScreenComponent.operator()<UiListComponent>();
    (void)Entities.RegisterComponent<UiListRuntimeComponent>();
    RegisterScreenComponent.operator()<ButtonComponent>();
    (void)Entities.RegisterComponent<InteractionRuntimeComponent>();
    RegisterScreenComponent.operator()<UiActionComponent>();
    (void)Entities.RegisterComponent<TextRuntimeComponent>();
    ScreenComponents.insert(world::ChildOfComponent::DescribeType().Name);
    ScreenComponents.insert(world::VisibilityComponent::DescribeType().Name);
    (void)Entities.SetResource(UiTime{});
    (void)Entities.SetResource(UiViewport{});
    (void)Entities.SetResource(UiScale{});
    (void)Entities.SetResource(UiSafeArea{});
    (void)Entities.SetResource(UiDrawOutput{});
    (void)Entities.SetResource(UiInput{});
    (void)Entities.SetResource(InputFocus{});
    (void)Entities.SetResource(UiInputUse{});
    (void)Entities.SetResource(UiStringTable{});
    (void)Entities.SetResource(UiStyles{});
    (void)Entities.SetResource(UiGameWorld{.Game = Ui.Self->Game});
    (void)Entities.SetResource(UiPreviewItem{});
    (void)Entities.SetResource(
        UiLocale{.Language = {}, .DefaultLanguage = Ui.Self->DefaultLanguage, .PseudoLocalized = false}
    );
    Entities.SetService(Ui.Self->Layout);
    Entities.SetService(Ui.Self->Text);
    Entities.SetService(Ui.Self->Images);

    UiScheduler& Systems = Ui.GetSystems();
    if (core::Result<void> Added = AddFocusSystems(Systems); !Added) {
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
    if (core::Result<void> Added = AddStackSystems(Systems); !Added) {
        return Added;
    }
    return Systems.Build();
}

}  // namespace plana::ui

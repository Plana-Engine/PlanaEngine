#include "plana/ui/UiWorld.h"

#include <algorithm>
#include <format>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "UiScreenFile.h"
#include "UiSystems.h"
#include "UiText.h"
#include "UiWriteKey.h"
#include "plana/core/AsciiText.h"
#include "plana/core/ByteIo.h"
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
        return core::IsAsciiLower(Character) || core::IsAsciiDigit(Character) || Character == '-';
    });
}

core::Result<UiStrings> LoadLanguageStrings(
    const UiFileReader& ReadFile,
    UiPurpose Purpose,
    std::string_view Language
) {
    UiStrings Strings;
    bool AnyTable = false;
    std::string Missing;
    for (const std::string& Path : ListStringTables(Purpose, Language)) {
        const core::Result<std::vector<u8>> Bytes = ReadFile(Path);
        if (!Bytes) {
            if (Bytes.error().Code == core::ErrorCode::NotFound) {
                Missing += std::format("{}{}", Missing.empty() ? "" : ", ", Path);
                continue;
            }
            return core::Fail(Bytes.error().Code, std::format("string table '{}': {}", Path, Bytes.error().Message));
        }
        AnyTable = true;
        const core::Result<core::Json> Parsed = core::Json::Parse(core::AsText(*Bytes));
        if (!Parsed) {
            return core::Fail(Parsed.error().WithContext(std::format("string table '{}' is not valid JSON", Path)));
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
            std::format("language '{}' has no string table (looked for {})", Language, Missing)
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
    UiBindingFrame BindingFrame;
    UiVideoService Videos;
    core::UiDrawList NoDrawList;
    std::set<std::string, std::less<>> ScreenComponents;
    std::vector<ScreenFile> Screens;
    core::Json StackScene;
    const world::World* Game = nullptr;
    std::optional<core::Json> PreviewItem;
    UiListTemplates Templates;
    std::vector<core::StringId> ActionNames;

    [[nodiscard]] core::Result<ScreenFile> ReadScreen(std::string_view Path, const core::Json& Screen) const;
    [[nodiscard]] core::Result<void> ShowScreens(std::vector<ScreenFile> Next);
};

namespace {

// Fails when a file cannot be read; a style that is wrong is a problem of its own.
core::Result<UiStylesRead> ReadStyleFiles(const UiFileReader& ReadFile, UiPurpose Purpose, const UiStyles& Previous) {
    std::vector<core::Json> Files;
    std::vector<core::Error> Problems;
    UiStylesRead Read;
    for (const std::string_view Path : Purpose == UiPurpose::Editor ? EditorUiStyleFiles : UiStyleFiles) {
        const core::Result<std::vector<u8>> Bytes = ReadFile(Path);
        if (!Bytes) {
            if (Bytes.error().Code == core::ErrorCode::NotFound && Path.starts_with("game://")) {
                continue;
            }
            return core::Fail(Bytes.error().WithContext(std::format("style file '{}'", Path)));
        }
        core::Result<core::Json> Parsed = core::Json::Parse(core::AsText(*Bytes));
        if (!Parsed) {
            return core::Fail(Parsed.error().WithContext(std::format("style file '{}' is not valid JSON", Path)));
        }
        Files.push_back(std::move(*Parsed));
        // Read again with each file, so that a problem names the file that brought it.
        Read = UiStyles::FromJson(Files, Previous);
        for (const core::Error& Problem : Read.Problems) {
            if (std::ranges::none_of(Problems, [&Problem](const core::Error& Known) {
                    return Known.Message.ends_with(Problem.Message);
                })) {
                Problems.push_back(Problem.WithContext(std::format("style file '{}'", Path)));
            }
        }
    }
    Read.Problems = std::move(Problems);
    return Read;
}

core::Result<void> JoinProblems(const std::vector<core::Error>& Problems) {
    if (Problems.empty()) {
        return {};
    }
    std::string Message;
    for (const core::Error& Problem : Problems) {
        Message += Message.empty() ? Problem.Message : "; " + Problem.Message;
    }
    return core::Fail(Problems.front().Code, std::move(Message));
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

UiInputResult UiWorld::HandleInput(const UiInput& Input) {
    PLANA_PROFILE_SCOPE("UiWorld::HandleInput");
    world::World& Entities = Self->Entities;
    auto* const Current = Entities.TryGetResource<UiInput>();
    auto* const Use = Entities.TryGetResource<UiInputResult>();
    if (Current == nullptr || Use == nullptr) {
        return {};
    }
    *Current = Input;
    *Use = UiInputResult{};
    Entities.ApplyCommands();
    world::BasicSystemContext<UiStage> Context{.TargetWorld = &Entities, .Stage = UiStage::Focus};
    if (const core::Result<void> Ran = Self->Systems.RunStage(UiStage::Focus, Context); !Ran) {
        PLANA_LOG_ERROR("UI input: {}", Ran.error().Message);
        return {};
    }
    return std::move(*Use);
}

core::Result<void> UiWorld::Update(const UiFrameOptions& Options) {
    PLANA_PROFILE_SCOPE("UiWorld::Update");
    world::World& Entities = Self->Entities;
    Self->Images.ClearIfRevisionChanged(Options.ImageRevision);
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

    Self->BindingFrame.Begin(Self->Game, Self->PreviewItem);
    if (Self->Game != nullptr) {
        SyncListItems(Entities, Self->Templates, Self->BindingFrame);
    }
    Entities.ApplyCommands();
    for (const UiStage Stage : world::StagesOf<UiStage>) {
        if (Stage == UiStage::Focus) {
            continue;
        }
        world::BasicSystemContext<UiStage> Context{.TargetWorld = &Entities, .Stage = Stage};
        if (core::Result<void> Ran = Self->Systems.RunStage(Stage, Context); !Ran) {
            return Ran;
        }
    }
    return {};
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

core::Result<void> UiWorld::CheckScreen(std::string_view Path, const core::Json& Screen) const {
    if (core::Result<ScreenFile> Read = Self->ReadScreen(Path, Screen); !Read) {
        return core::Fail(std::move(Read).error());
    }
    // A string table that does not load is a problem of its own file.
    const core::Result<UiStrings> Strings = LoadLanguageStrings(Self->ReadFile, Self->Purpose, Self->DefaultLanguage);
    return Strings ? CheckScreenTexts(Screen, *Strings) : core::Result<void>{};
}

core::Result<void> UiWorld::CheckStringTable(std::string_view Path, const core::Json& Table) const {
    const core::Result<UiStringTable> Read = UiStringTable::FromJson(Table);
    if (!Read) {
        return core::Fail(Read.error());
    }
    const bool OfEditor = Path.starts_with(EditorStringTableFolder);
    const core::Result<UiStrings> Defaults = LoadLanguageStrings(
        Self->ReadFile,
        OfEditor ? UiPurpose::Editor : UiPurpose::Runtime,
        OfEditor ? EngineContentLanguage : std::string_view(Self->DefaultLanguage)
    );
    if (!Defaults) {
        return {};
    }
    for (const auto& [Key, String] : Read->Strings) {
        const auto Default = Defaults->find(Key);
        if (Default != Defaults->end() && FindTextArgs(String) != FindTextArgs(Default->second)) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format(
                    R"('{}' ("{}") has other {{arguments}} than the default language's string ("{}"))",
                    Key.GetText(),
                    String,
                    Default->second
                )
            );
        }
    }
    return {};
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
    const auto* Styles = Entities.TryGetResource<UiStyles>();
    if (Styles == nullptr) {
        return core::Fail(core::ErrorCode::Refused, "the UI world has no UI (RegisterUi)");
    }
    const ScreenRules Rules{
        .Purpose = Purpose,
        .ReadFile = ReadFile,
        .UiEntities = Entities,
        .Game = Game,
        .Components = ScreenComponents,
        .Styles = *Styles,
        .ActionNames = ActionNames,
    };
    return ReadScreenFile(Rules, Path, Screen);
}

namespace {

// One scene that holds the entities of every open screen.
core::Json MergeScenes(const std::vector<ScreenFile>& Open) {
    core::Json Scene{
        {"schema_version", world::SceneSerializer::CurrentSchemaVersion},
        {"scene_name", ""},
    };
    if (!Open.empty()) {
        Scene = Open.back().Scene;
    }
    core::Json SceneEntities = core::Json::MakeArray();
    for (const ScreenFile& Screen : Open) {
        for (const core::Json& Entity : Screen.Scene["entities"].Elements()) {
            SceneEntities.PushBack(Entity);
        }
    }
    Scene["entities"] = std::move(SceneEntities);
    return Scene;
}

UiFileOrder ReadFileOrder(const world::World& Entities, const core::Json& Scene) {
    UiFileOrder Order;
    for (const core::Json& Entity : Scene["entities"].Elements()) {
        if (const std::optional<core::Uuid> Id = core::Uuid::Parse(*Entity["uuid"].AsString()); Id.has_value()) {
            Order.PlaceOf.emplace(Entities.FindEntityByUuid(*Id).Pack64(), Order.PlaceOf.size());
        }
    }
    return Order;
}

UiScreenLayer MakeLayer(const world::World& Entities, const ScreenFile& Screen) {
    UiScreenLayer Layer{.Path = Screen.Path, .InputMode = Screen.InputMode, .CancelAction = Screen.CancelAction};
    for (const core::Json& Entity : Screen.Scene["entities"].Elements()) {
        const std::optional<core::Uuid> Id = core::Uuid::Parse(*Entity["uuid"].AsString());
        if (Id.has_value() && !Entity["components"].Contains(world::ChildOfComponent::DescribeType().Name)) {
            Layer.Roots.push_back(Entities.MakeRef(Entities.FindEntityByUuid(*Id)));
        }
    }
    return Layer;
}

// A screen that gets covered keeps its focus, and gets it back once it is on top again.
void MoveFocusToTop(const UiScreens& Before, std::vector<UiScreenLayer>& After, InputFocus& Focus) {
    for (UiScreenLayer& Layer : After) {
        if (const auto Kept = std::ranges::find(Before.Layers, Layer.Path, &UiScreenLayer::Path);
            Kept != Before.Layers.end()) {
            Layer.SavedFocus = Kept->SavedFocus;
        }
    }
    const std::string_view OldTop = Before.Layers.empty() ? std::string_view() : Before.Layers.back().Path;
    const std::string_view NewTop = After.empty() ? std::string_view() : After.back().Path;
    if (OldTop == NewTop) {
        return;
    }
    if (const auto Covered = std::ranges::find(After, OldTop, &UiScreenLayer::Path); Covered != After.end()) {
        Covered->SavedFocus = Focus.Focused;
    }
    Focus.Focused = After.empty() ? world::EntityRef{} : After.back().SavedFocus;
}

}  // namespace

core::Result<void> UiWorld::Impl::ShowScreens(std::vector<ScreenFile> Next) {
    std::optional<core::Json> NextPreview;
    for (const ScreenFile& Open : Next) {
        if (Open.PreviewItem.has_value() && NextPreview.has_value()) {
            return core::Fail(core::ErrorCode::Refused, "only one open screen at a time shows a preview_item");
        }
        if (Open.PreviewItem.has_value()) {
            NextPreview = Open.PreviewItem;
        }
    }
    core::Json Scene = MergeScenes(Next);
    const core::Result<void> Loaded = StackScene.IsNull()
        ? world::SceneSerializer::FromJson(Entities, Scene)
        : world::SceneSerializer::HotReloadFromJson(Entities, Scene, &StackScene);
    if (!Loaded) {
        const std::string_view Path = Next.empty() ? std::string_view("(none)") : std::string_view(Next.back().Path);
        return core::Fail(Loaded.error().WithContext(std::format("screen '{}'", Path)));
    }
    std::vector<UiScreenLayer> Layers;
    UiListTemplates OpenTemplates;
    for (const ScreenFile& Open : Next) {
        Layers.push_back(MakeLayer(Entities, Open));
        for (const auto& [TemplatePath, Template] : Open.Templates) {
            OpenTemplates.insert_or_assign(TemplatePath, Template);
        }
    }
    auto& Shown = *Entities.TryGetResource<UiScreens>();
    MoveFocusToTop(Shown, Layers, *Entities.TryGetResource<InputFocus>());
    Shown.Layers = std::move(Layers);
    PreviewItem = std::move(NextPreview);
    *Entities.TryGetResource<UiFileOrder>() = ReadFileOrder(Entities, Scene);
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

core::Result<void> UiWorld::CheckStyles() const {
    if (!Self->ReadFile) {
        return core::Fail(core::ErrorCode::Refused, "the UI has no file reader (UiWorldConfig::ReadFile)");
    }
    const core::Result<UiStylesRead> Read = ReadStyleFiles(Self->ReadFile, Self->Purpose, UiStyles{});
    return Read ? JoinProblems(Read->Problems) : core::Fail(Read.error());
}

core::Result<std::string> UiWorld::LoadStyles() {
    auto* Current = Self->Entities.TryGetResource<UiStyles>();
    if (Current == nullptr) {
        return core::Fail(core::ErrorCode::Refused, "the UI world has no UI (RegisterUi)");
    }
    if (!Self->ReadFile) {
        return core::Fail(core::ErrorCode::Refused, "the UI has no file reader (UiWorldConfig::ReadFile)");
    }
    core::Result<UiStylesRead> Loaded = ReadStyleFiles(Self->ReadFile, Self->Purpose, *Current);
    if (!Loaded) {
        return core::Fail(std::move(Loaded).error());
    }
    for (const ScreenFile& Open : Self->Screens) {
        if (core::Result<void> Checked = CheckScreenStyles(Open.Scene, Loaded->Styles); !Checked) {
            return core::Fail(
                Checked.error().Code,
                std::format("screen '{}' with the new styles: {}", Open.Path, Checked.error().Message)
            );
        }
    }
    for (const auto& [TemplatePath, Template] : Self->Templates) {
        if (core::Result<void> Checked = CheckScreenStyles(Template, Loaded->Styles); !Checked) {
            return core::Fail(
                Checked.error().Code,
                std::format("template '{}' with the new styles: {}", TemplatePath, Checked.error().Message)
            );
        }
    }
    *Current = std::move(Loaded->Styles);
    const core::Result<void> Joined = JoinProblems(Loaded->Problems);
    return Joined ? std::string() : Joined.error().Message;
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

std::vector<std::string> ListStringTables(UiPurpose Purpose, std::string_view Language) {
    if (Purpose == UiPurpose::Editor) {
        return {std::format("{}{}.json", EditorStringTableFolder, Language)};
    }
    return {
        std::format("engine://localization/engine_{}.json", Language),
        std::format("game://localization/{}.json", Language)
    };
}

core::Result<void> UiWorld::ReloadLanguage() {
    const auto* const Locale = Self->Entities.TryGetResource<UiLocale>();
    return SetLanguage(Locale != nullptr ? std::string(Locale->Language) : std::string());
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
    auto Shown = LoadLanguageStrings(Self->ReadFile, Self->Purpose, Language);
    if (!Shown) {
        return core::Fail(Shown.error().Code, Shown.error().Message);
    }
    UiStringTable Loaded;
    if (Language != Self->DefaultLanguage) {
        auto Fallback = LoadLanguageStrings(Self->ReadFile, Self->Purpose, Self->DefaultLanguage);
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

std::string UiWorld::GetText(core::StringId Key, const UiTextArgs& Args) const {
    const auto* Locale = Self->Entities.TryGetResource<UiLocale>();
    const auto* Table = Self->Entities.TryGetResource<UiStringTable>();
    return Locale != nullptr && Table != nullptr ? LocalizedText(Key, Args, *Table, *Locale, Self->Text)
                                                 : std::string(Key.GetText());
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

bool UiWorld::EditText(std::string_view EntityName, std::optional<std::string> Text) {
    world::World& Ui = Self->Entities;
    const world::EntityId Field = Ui.FindEntityByName(EntityName);
    auto* Input = Field.IsValid() ? Ui.TryGet<TextInputComponent>(Field) : nullptr;
    auto* State = Field.IsValid() ? Ui.TryGet<TextInputRuntimeComponent>(UiWrite, Field) : nullptr;
    auto* Focus = Ui.TryGetResource<InputFocus>();
    if (Input == nullptr || State == nullptr || Focus == nullptr) {
        return false;
    }
    if (Text.has_value()) {
        Input->Text = *std::move(Text);
        State->UndoStates.clear();
        State->RedoStates.clear();
        State->InTypingRun = false;
    }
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
    RegisterScreenComponent<UiRadialFillComponent>(Entities, ScreenComponents);
    RegisterScreenComponent<UiWorldAnchorComponent>(Entities, ScreenComponents);
    RegisterScreenComponent<UiTransitionComponent>(Entities, ScreenComponents);
    Entities.RegisterComponent<UiTransitionRuntimeComponent>();
    RegisterScreenComponent<UiAnimationComponent>(Entities, ScreenComponents);
    Entities.RegisterComponent<UiAnimationRuntimeComponent>();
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
    Entities.SetResource(UiInputResult{});
    Entities.SetResource(UiStringTable{});
    Entities.SetResource(UiStyles{});
    Entities.SetResource(UiFileOrder{});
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
    Entities.SetService(Ui.Self->BindingFrame);
    Entities.SetService(Ui.Self->Videos);

    UiScheduler& Systems = Ui.GetSystems();
    for (const auto& AddModule : {
             &AddFocusSystems,
             &AddTextInputSystems,
             &AddBindSystems,
             &AddTextSystems,
             &AddLayoutSystems,
             &AddTransitionSystems,
             &AddClipSystems,
             &AddStackSystems,
         }) {
        if (core::Result<void> Added = AddModule(Systems); !Added) {
            return Added;
        }
    }
    return Systems.Build();
}

}  // namespace plana::ui

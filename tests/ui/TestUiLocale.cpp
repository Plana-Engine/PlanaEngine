#include <catch2/catch_test_macros.hpp>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestRuntimeConfig.h"
#include "TestUiFiles.h"
#include "plana/core/Json.h"
#include "plana/runtime/GameProjectConfig.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

using LocaleFiles = std::map<std::string, std::string, std::less<>>;

// String tables held in memory by path (shared, so a test edits them after the UI was made); fonts come from the
// engine content folder.
std::shared_ptr<LocaleFiles> MakeLocaleFiles() {
    return std::make_shared<LocaleFiles>(LocaleFiles{
        {"engine://loc/ko.json", R"({"menu.start": "시작", "menu.quit": "끝내기", "hud.ammo": "탄약 {ammo}"})"},
        {"game://loc/ko.json", R"({"menu.quit": "그만하기", "game.title": "숲의 노래"})"},
        {"engine://loc/en.json", R"({"menu.start": "Start", "hud.ammo": "Ammo {ammo}"})"},
        {"game://loc/en.json", R"({"game.title": "Song of the Forest"})"},
    });
}

// Reads LocaleFiles by path; fonts from the engine content folder.
struct LocaleReader {
    std::shared_ptr<const LocaleFiles> Files;
    ui::UiFileReader Fonts = test::MakeContentFileReader();

    core::Result<std::vector<u8>> operator()(std::string_view Path) const {
        if (const auto Found = Files->find(Path); Found != Files->end()) {
            return std::vector<u8>(Found->second.begin(), Found->second.end());
        }
        if (Path.starts_with("engine://loc/") || Path.starts_with("game://")) {
            return core::Fail(core::ErrorCode::NotFound, std::format("'{}' does not exist", Path));
        }
        return Fonts(Path);
    }
};

struct LocaleTestWorld {
    std::shared_ptr<LocaleFiles> Files = MakeLocaleFiles();
    ui::UiWorld Ui;
    world::EntityId Root{};

    explicit LocaleTestWorld(std::string DefaultLanguage = "ko")
        : Ui(ui::UiWorldConfig{
              .ReadFile = LocaleReader{.Files = Files},
              .GlyphAtlasSizePixels = 1024,
              .DefaultLanguage = std::move(DefaultLanguage),
          }) {
        REQUIRE(ui::RegisterUi(Ui));
        REQUIRE(Ui.LoadStyles());
        ui::NodeComponent RootNode{};
        RootNode.Width = ui::UiLength::Percent(100.0f);
        RootNode.Height = ui::UiLength::Percent(100.0f);
        RootNode.FlexDirection = ui::UiFlexDirection::Column;
        RootNode.AlignItems = ui::UiAlignItems::FlexStart;
        Root = Ui.GetWorld().Spawn();
        Ui.GetWorld().AddOrReplace<ui::NodeComponent>(Root, RootNode);
    }

    world::EntityId SpawnText(const std::string& Key, ui::UiTextArgs Args = {}) {
        world::World& Target = Ui.GetWorld();
        const world::EntityId Entity = Target.Spawn();
        Target.AddOrReplace<ui::NodeComponent>(Entity, ui::NodeComponent{});
        Target.AddOrReplace<world::ChildOfComponent>(Entity, world::ChildOfComponent{.Parent = Target.MakeRef(Root)});
        Target.AddOrReplace<ui::TextComponent>(
            Entity,
            ui::TextComponent{.Key = core::StringId::FromText(Key), .Args = std::move(Args), .Style = "body"_id}
        );
        return Entity;
    }

    void Update() {
        REQUIRE(Ui.Update(
            ui::UiFrameOptions{.DeltaSec = 1.0 / 60.0, .DisplayWidthPixels = 1920, .DisplayHeightPixels = 1080}
        ));
    }

    const ui::TextRuntimeComponent& Shown(world::EntityId Entity) {
        const auto* Found = Ui.GetWorld().TryGet<ui::TextRuntimeComponent>(Entity);
        REQUIRE(Found != nullptr);
        return *Found;
    }
};

}  // namespace

TEST_CASE("Switching the UI language resolves and shapes every text again", "[ui][text][locale]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    LocaleTestWorld Test;
    REQUIRE(Test.Ui.SetLanguage("ko"));
    ui::UiTextArgs Ammo;
    Ammo.Set("ammo", core::Json(12));
    const world::EntityId Start = Test.SpawnText("menu.start");
    const world::EntityId Quit = Test.SpawnText("menu.quit");
    const world::EntityId Title = Test.SpawnText("game.title");
    const world::EntityId Counter = Test.SpawnText("hud.ammo", Ammo);
    Test.Update();
    CHECK(Test.Shown(Start).String == "시작");
    // The game's table wins over the engine's for a key both have.
    CHECK(Test.Shown(Quit).String == "그만하기");
    CHECK(Test.Shown(Title).String == "숲의 노래");
    CHECK(Test.Shown(Counter).String == "탄약 12");
    const usize KoreanTitleGlyphs = Test.Shown(Title).Glyphs.size();

    REQUIRE(Test.Ui.SetLanguage("en"));
    Test.Update();
    CHECK(Test.Shown(Start).String == "Start");
    CHECK(Test.Shown(Title).String == "Song of the Forest");
    CHECK(Test.Shown(Counter).String == "Ammo 12");
    CHECK(Test.Shown(Title).Glyphs.size() > KoreanTitleGlyphs);
    // English has no menu.quit: the default language's string shows.
    CHECK(Test.Shown(Quit).String == "그만하기");

    const core::Json Inspected = Test.Ui.Inspect();
    CHECK(*Inspected["language"].AsString() == "en");
    CHECK(*Inspected["default_language"].AsString() == "ko");

    REQUIRE(Test.Ui.SetLanguage("ko"));
    Test.Update();
    CHECK(Test.Shown(Start).String == "시작");
    CHECK(Test.Shown(Title).Glyphs.size() == KoreanTitleGlyphs);
}

TEST_CASE("A key the default language lacks shows the key itself", "[ui][text][locale]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    LocaleTestWorld Test;
    const world::EntityId Missing = Test.SpawnText("menu.options");
    // Before any language is shown, every text shows its key.
    Test.Update();
    CHECK(Test.Shown(Missing).String == "menu.options");
    REQUIRE(Test.Ui.SetLanguage("en"));
    Test.Update();
    CHECK(Test.Shown(Missing).String == "menu.options");
    Test.Update();
    CHECK(Test.Shown(Missing).String == "menu.options");
}

TEST_CASE("A language that cannot load is refused and the shown one stays", "[ui][locale]") {
    LocaleTestWorld Test;
    REQUIRE(Test.Ui.SetLanguage("ko"));
    const world::EntityId Start = Test.SpawnText("menu.start");
    (*Test.Files)["engine://loc/fr.json"] = R"({"menu.start": 1})";
    (*Test.Files)["engine://loc/de.json"] = R"({"menu.start": )";
    (*Test.Files)["game://loc/ja.json"] = R"(["menu.start"])";

    for (const char* Refused : {"fr", "de", "ja", "es", "../ko", "KO", ""}) {
        INFO(Refused);
        CHECK_FALSE(Test.Ui.SetLanguage(Refused));
    }
    CHECK(Test.Ui.SetLanguage("es").error().Code == core::ErrorCode::NotFound);
    CHECK(Test.Ui.SetLanguage("../ko").error().Code == core::ErrorCode::InvalidData);
    CHECK(Test.Ui.SetLanguage("fr").error().Message.find("engine://loc/fr.json") != std::string::npos);

    // Another language needs the default language's tables too.
    Test.Files->erase("engine://loc/ko.json");
    Test.Files->erase("game://loc/ko.json");
    const core::Result<void> NoDefault = Test.Ui.SetLanguage("en");
    REQUIRE_FALSE(NoDefault);
    CHECK(NoDefault.error().Message.find("default language") != std::string::npos);

    Test.Update();
    CHECK(Test.Shown(Start).String == "시작");
    CHECK(*Test.Ui.Inspect()["language"].AsString() == "ko");
}

TEST_CASE("A read error other than a missing file is refused", "[ui][locale]") {
    ui::UiWorld Ui(
        ui::UiWorldConfig{
            .ReadFile = [](std::string_view Path) -> core::Result<std::vector<u8>> {
                return core::Fail(core::ErrorCode::IoFailed, std::format("'{}' could not be read", Path));
            },
            .GlyphAtlasSizePixels = 256,
            .DefaultLanguage = "ko",
        }
    );
    REQUIRE(ui::RegisterUi(Ui));
    const core::Result<void> Shown = Ui.SetLanguage("ko");
    REQUIRE_FALSE(Shown);
    CHECK(Shown.error().Code == core::ErrorCode::IoFailed);
}

TEST_CASE("A UI without a default language or registration loads no language", "[ui][locale]") {
    LocaleTestWorld NoDefault("");
    CHECK(NoDefault.Ui.SetLanguage("ko").error().Code == core::ErrorCode::Refused);

    ui::UiWorld Unregistered;
    CHECK(Unregistered.SetLanguage("ko").error().Code == core::ErrorCode::Refused);
    Unregistered.SetPseudoLocalized(true);
}

TEST_CASE("Pseudo-localization makes every string 40% longer between brackets", "[ui][text][locale]") {
    LocaleTestWorld Test;
    REQUIRE(Test.Ui.SetLanguage("en"));
    ui::UiTextArgs Ammo;
    Ammo.Set("ammo", core::Json(7));
    const world::EntityId Title = Test.SpawnText("game.title");
    const world::EntityId Counter = Test.SpawnText("hud.ammo", Ammo);
    const world::EntityId Korean = Test.SpawnText("menu.quit");
    Test.Update();
    const usize PlainWidth = Test.Shown(Title).Glyphs.size();

    Test.Ui.SetPseudoLocalized(true);
    CHECK(Test.Ui.Inspect()["pseudo_localized"].AsBool() == true);
    Test.Update();
    // 18 characters become 26 (ceil(18 x 1.4)): the brackets and 6 tildes.
    CHECK(Test.Shown(Title).String == "[Song of the Forest~~~~~~]");
    CHECK(Test.Shown(Counter).String == "[Ammo 7~]");
    // Characters, not bytes: 4 Korean characters become 6.
    CHECK(Test.Shown(Korean).String == "[그만하기]");
    CHECK(Test.Shown(Title).Glyphs.size() > PlainWidth);

    Test.Ui.SetPseudoLocalized(false);
    Test.Update();
    CHECK(Test.Shown(Title).String == "Song of the Forest");
}

TEST_CASE("The start language is the chosen one, else the OS's, else the default", "[ui][locale]") {
    const std::vector<std::string> Supported = {"ko", "en", "pt-br"};
    const auto Pick = [&Supported](std::string_view Chosen, std::vector<std::string> Os) {
        return ui::PickStartLanguage(
            ui::UiStartLanguageOptions{
                .Chosen = Chosen,
                .OsLanguages = Os,
                .SupportedLanguages = Supported,
                .DefaultLanguage = "ko",
            }
        );
    };
    const ui::UiStartLanguage Chosen = Pick("en", {"ko-kr"});
    CHECK(Chosen.Language == "en");
    CHECK(Chosen.Source == ui::UiLanguageSource::Chosen);
    // An OS language matches its whole code first, then its language part; unsupported ones are passed over.
    const ui::UiStartLanguage Os = Pick("fr", {"fr-fr", "en-us", "ko-kr"});
    CHECK(Os.Language == "en");
    CHECK(Os.Source == ui::UiLanguageSource::Os);
    CHECK(Pick("", {"pt-br"}).Language == "pt-br");
    const ui::UiStartLanguage Fallback = Pick("", {"fr-fr", "de"});
    CHECK(Fallback.Language == "ko");
    CHECK(Fallback.Source == ui::UiLanguageSource::Default);
    CHECK(Pick("", {}).Source == ui::UiLanguageSource::Default);
}

TEST_CASE("The engine's default project languages are its own content language", "[ui][locale]") {
    const runtime::GameProjectConfig Project{};
    CHECK(Project.DefaultLanguage == ui::EngineContentLanguage);
    REQUIRE(Project.Languages.size() == 1u);
    CHECK(Project.Languages.front() == ui::EngineContentLanguage);
}

TEST_CASE("The runtime starts the UI in a project language, never one the game lacks", "[ui][locale][runtime]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::RuntimeConfig Config = test::MakeGpuSceneConfig("plana-ui-languages", "", 64, 64);
    // A language the project does not list falls back to its default.
    Config.UiLanguage = "fr";
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping the UI start language check");
    }
    ui::UiWorld* Ui = Engine.GetUi();
    REQUIRE(Ui != nullptr);
    const auto* Locale = Ui->GetWorld().TryGetResource<ui::UiLocale>();
    REQUIRE(Locale != nullptr);
    CHECK(Locale->Language == Config.Project.DefaultLanguage);
    CHECK(Locale->DefaultLanguage == Config.Project.DefaultLanguage);
    Engine.Shutdown();
}

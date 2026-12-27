#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestUiFiles.h"
#include "TestValueOf.h"
#include "plana/core/Json.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiStyle.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

core::Json ParseJson(std::string_view Text) {
    const core::Result<core::Json> Parsed = core::Json::Parse(Text);
    REQUIRE(Parsed.has_value());
    return test::ValueOf(Parsed);
}

constexpr std::string_view EngineStyles = R"({
  "Palette": {"white": [1, 1, 1, 1], "dark": [0.1, 0.1, 0.1, 1]},
  "TextStyles": {"body": {"Color": "white", "SizePixels": 32}, "title": {"Color": "white", "SizePixels": 48}},
  "PanelStyles": {"panel": {"BackgroundColor": "dark"}, "outline": {"BorderColor": "white"}},
  "ButtonStyles": {"button": {
    "Normal": {"Panel": "panel", "Text": "body"}, "Hovered": {"Panel": "outline", "Text": "body"},
    "Pressed": {"Panel": "outline", "Text": "title"}, "Disabled": {"Panel": "panel", "Text": "body"}}}
})";

struct MapReader {
    std::shared_ptr<std::map<std::string, std::string, std::less<>>> Files;

    core::Result<std::vector<u8>> operator()(std::string_view Path) const {
        if (const auto Found = Files->find(Path); Found != Files->end()) {
            return std::vector<u8>(Found->second.begin(), Found->second.end());
        }
        return core::Fail(core::ErrorCode::NotFound, std::format("'{}' does not exist", Path));
    }
};

}  // namespace

TEST_CASE("Style files: palette colors resolve, and the game's names replace the engine's", "[ui][style]") {
    const std::vector<core::Json> Files = {
        ParseJson(EngineStyles),
        ParseJson(R"({"Palette": {"white": [1, 0.9, 0.8, 1]},
                      "TextStyles": {"body": {"Color": "dark", "SizePixels": 40}}})"),
    };
    const core::Result<ui::UiStyles> Styles = test::ReadUiStyles(Files);
    REQUIRE(Styles);
    const ui::UiTextStyle* Body = Styles->FindText("body"_id);
    REQUIRE(Body != nullptr);
    CHECK(Body->SizePixels == 40.0f);
    CHECK(Body->Color == core::Vec4{0.1f, 0.1f, 0.1f, 1.0f});
    CHECK(Body->Font == ui::UiTextStyle{}.Font);
    const ui::UiTextStyle* Title = Styles->FindText("title"_id);
    REQUIRE(Title != nullptr);
    CHECK(Title->Color == core::Vec4{1.0f, 0.9f, 0.8f, 1.0f});
    const ui::UiPanelStyle* Outline = Styles->FindPanel("outline"_id);
    REQUIRE(Outline != nullptr);
    CHECK_FALSE(Outline->BackgroundColor.has_value());
    CHECK(Outline->BorderColor == core::Vec4{1.0f, 0.9f, 0.8f, 1.0f});
    const ui::UiButtonStyle* Button = Styles->FindButton("button"_id);
    REQUIRE(Button != nullptr);
    CHECK(Button->Get(ui::UiButtonState::Pressed).Text == "title"_id);
    CHECK(Button->Get(ui::UiButtonState::Hovered).Panel == "outline"_id);
    CHECK(Styles->FindText("missing"_id) == nullptr);
}

TEST_CASE("Broken style files are refused with the reason", "[ui][style]") {
    const auto [Text, Reason] = GENERATE(
        std::pair<const char*, const char*>{R"([1])", "one JSON object"},
        std::pair<const char*, const char*>{R"({"Colors": {}})", "unknown key 'Colors'"},
        std::pair<const char*, const char*>{R"({"Palette": {"a": [1, 2]}})", "palette 'a'"},
        std::pair<const char*, const char*>{
            R"({"TextStyles": {"a": {"SizePixels": 10}}})",
            "TextStyles.a.Color: is required"
        },
        std::pair<const char*, const char*>{
            R"({"PanelStyles": {"a": {"BackgroundColor": "red"}}})",
            "'red' is not a palette color"
        },
        std::pair<const char*, const char*>{
            R"({"Palette": {"w": [1, 1, 1, 1]}, "TextStyles": {"a": {"Color": "w", "Size": 10}}})",
            "unknown key 'Size'"
        },
        std::pair<const char*, const char*>{
            R"({"Palette": {"w": [1, 1, 1, 1]}, "TextStyles": {"a": {"Color": "w", "SizePixels": 0}}})",
            "above 0"
        },
        std::pair<const char*, const char*>{
            R"({"Palette": {"w": [1, 1, 1, 1]}, "TextStyles": {"a": {"Color": "w", "OutlinePixels": 2}}})",
            "goes with an OutlineColor"
        },
        std::pair<const char*, const char*>{
            R"({"Palette": {"w": [1, 1, 1, 1]},
                "TextStyles": {"a": {"Color": "w", "SizePixels": 14, "OutlineColor": "w", "OutlinePixels": 3}}})",
            "at most a seventh"
        },
        std::pair<const char*, const char*>{
            R"({"Palette": {"w": [1, 1, 1, 1]}, "PanelStyles": {"a": {"BackgroundEndColor": "w"}}})",
            "goes with a BackgroundColor"
        },
        std::pair<const char*, const char*>{
            R"({"ButtonStyles": {"b": {"Normal": {"Panel": "p", "Text": "t"}}}})",
            "'p' is not a panel style"
        }
    );
    INFO(Text);
    const std::vector<core::Json> Files = {ParseJson(Text)};
    const core::Result<ui::UiStyles> Styles = test::ReadUiStyles(Files);
    REQUIRE_FALSE(Styles);
    CHECK(Styles.error().Code == core::ErrorCode::InvalidData);
    CHECK(Styles.error().Message.find(Reason) != std::string::npos);
}

TEST_CASE("A button style needs a look for every state", "[ui][style]") {
    const std::vector<core::Json> Files = {
        ParseJson(EngineStyles),
        ParseJson(R"({"ButtonStyles": {"half": {"Normal": {"Panel": "panel", "Text": "body"}}}})"),
    };
    const core::Result<ui::UiStyles> Styles = test::ReadUiStyles(Files);
    REQUIRE_FALSE(Styles);
    CHECK(Styles.error().Message.find("ButtonStyles.half.Hovered") != std::string::npos);
}

TEST_CASE("A button style's click sound is a sound cue path", "[ui][style]") {
    constexpr std::string_view Looks = R"("Normal": {"Panel": "panel", "Text": "body"},
        "Hovered": {"Panel": "panel", "Text": "body"}, "Pressed": {"Panel": "panel", "Text": "body"},
        "Disabled": {"Panel": "panel", "Text": "body"})";
    const core::Result<ui::UiStyles> Styles = test::ReadUiStyles(
        std::vector<core::Json>{
            ParseJson(EngineStyles),
            ParseJson(
                std::format(
                    R"({{"ButtonStyles": {{"clicky": {{{}, "ClickSound": "game://audio/click.soundcue.json"}}}}}})",
                    Looks
                )
            ),
        }
    );
    REQUIRE(Styles);
    CHECK(Styles->FindButton("clicky"_id)->ClickSound == core::SoundCuePath("game://audio/click.soundcue.json"));
    CHECK_FALSE(Styles->FindButton("button"_id)->ClickSound.IsSet());

    const core::Result<ui::UiStyles> Wrong = test::ReadUiStyles(
        std::vector<core::Json>{
            ParseJson(EngineStyles),
            ParseJson(
                std::format(
                    R"({{"ButtonStyles": {{"clicky": {{{}, "ClickSound": "game://audio/click.wav"}}}}}})",
                    Looks
                )
            ),
        }
    );
    REQUIRE_FALSE(Wrong);
    CHECK(Wrong.error().Message.find("ButtonStyles.clicky.ClickSound") != std::string::npos);
}

TEST_CASE("UiWorld loads the engine's and the game's style files", "[ui][style]") {
    auto Files = std::make_shared<std::map<std::string, std::string, std::less<>>>();
    ui::UiWorld Ui(ui::UiWorldConfig{.ReadFile = MapReader{.Files = Files}});
    REQUIRE(ui::RegisterUi(Ui));

    const core::Result<std::string> Missing = Ui.LoadStyles();
    REQUIRE_FALSE(Missing);
    CHECK(Missing.error().Code == core::ErrorCode::NotFound);

    (*Files)["engine://ui/default_styles.json"] = EngineStyles;
    REQUIRE(Ui.LoadStyles());
    const auto Styles = [&Ui] {
        return Ui.GetWorld().TryGetResource<ui::UiStyles>();
    };
    CHECK(Styles()->FindText("body"_id)->SizePixels == 32.0f);
    CHECK(Ui.Inspect()["TextStyles"].AsU64() == 2u);

    (*Files)["game://ui/styles.json"] = R"({"TextStyles": {"body": {"Color": "white", "SizePixels": 20}}})";
    REQUIRE(Ui.LoadStyles());
    CHECK(Styles()->FindText("body"_id)->SizePixels == 20.0f);

    (*Files)["game://ui/styles.json"] = "{";
    CHECK_FALSE(Ui.LoadStyles());
    CHECK(Styles()->FindText("body"_id)->SizePixels == 20.0f);

    (*Files)["game://ui/styles.json"] = "{}";
    REQUIRE(Ui.LoadScreen("game://ui/hud.ui.json", ParseJson(R"({"SchemaVersion": 5, "Screen": "hud", "Entities": [
            {"Name": "title", "Components": {"Node": {}, "Text": {"Key": "hud.title", "Style": "title"}}}]})")));
    (*Files)["engine://ui/default_styles.json"] = R"({"Palette": {"w": [1, 1, 1, 1]},
        "TextStyles": {"body": {"Color": "w"}}})";
    const core::Result<std::string> Dropped = Ui.LoadStyles();
    REQUIRE_FALSE(Dropped);
    CHECK(Dropped.error().Message.find("'title'") != std::string::npos);
    CHECK(Styles()->FindText("title"_id) != nullptr);
}

TEST_CASE("Outlines and gradients of the style files read as written", "[ui][style]") {
    const std::vector<core::Json> Files = {
        ParseJson(EngineStyles),
        ParseJson(R"({"TextStyles": {"loud": {"Color": "white", "SizePixels": 42, "OutlineColor": "dark",
                                               "OutlinePixels": 4}},
                      "PanelStyles": {"fade": {"BackgroundColor": "dark", "BackgroundEndColor": "white",
                                                "BackgroundDirection": [1, 0]}}})"),
    };
    const core::Result<ui::UiStyles> Styles = test::ReadUiStyles(Files);
    REQUIRE(Styles);
    CHECK(Styles->FindText("loud"_id)->OutlinePixels == 4.0f);
    CHECK(Styles->FindText("loud"_id)->OutlineColor == core::Vec4{0.1f, 0.1f, 0.1f, 1.0f});
    CHECK(Styles->FindPanel("fade"_id)->BackgroundEndColor == core::Vec4{1.0f});
    CHECK(Styles->FindPanel("fade"_id)->BackgroundDirection == core::Vec2{1.0f, 0.0f});
}

TEST_CASE("A wrong style stops only the screens that use it", "[ui][style]") {
    auto Files = std::make_shared<std::map<std::string, std::string, std::less<>>>();
    (*Files)["engine://ui/default_styles.json"] = EngineStyles;
    (*Files)["game://ui/styles.json"] = R"({"PanelStyles": {"torn": {"BackgroundColor": "whte"}}})";
    ui::UiWorld Ui(ui::UiWorldConfig{.ReadFile = MapReader{.Files = Files}});
    REQUIRE(ui::RegisterUi(Ui));
    const auto Open = [&Ui](std::string_view Name, std::string_view Style) {
        return Ui.OpenScreen(
            std::format("game://ui/{}.ui.json", Name),
            ParseJson(
                std::format(
                    R"({{"SchemaVersion": 5, "Screen": "{0}", "Entities": [
                {{"Name": "{0}_box", "Components": {{"Node": {{}}, "Panel": {{"Style": "{1}"}}}}}}]}})",
                    Name,
                    Style
                )
            )
        );
    };

    const core::Result<std::string> WrongStyles = Ui.LoadStyles();
    REQUIRE(WrongStyles);
    CHECK(WrongStyles->contains("game://ui/styles.json"));
    CHECK(WrongStyles->contains("PanelStyles.torn.BackgroundColor"));
    CHECK(WrongStyles->contains("whte"));
    CHECK(Open("whole", "panel"));
    const core::Result<void> Torn = Open("torn", "torn");
    REQUIRE_FALSE(Torn);
    CHECK(Torn.error().Message.contains("game://ui/torn.ui.json"));
    CHECK(Ui.GetOpenScreens().size() == 1u);

    (*Files)["game://ui/styles.json"] = R"({"PanelStyles": {"torn": {"BackgroundColor": "white"}}})";
    CHECK(test::ValueOf(Ui.LoadStyles()).empty());
    CHECK(Open("torn", "torn"));

    (*Files)["game://ui/styles.json"] = R"({"PanelStyles": {"torn": {"BackgroundColor": "whte"}},
                                            "TextStyles": {"body": {"Color": "dark"}}})";
    CHECK_FALSE(test::ValueOf(Ui.LoadStyles()).empty());
    const auto* Styles = Ui.GetWorld().TryGetResource<ui::UiStyles>();
    CHECK(Styles->FindPanel("torn"_id)->BackgroundColor == core::Vec4{1.0f});
    CHECK(Styles->FindText("body"_id)->Color == core::Vec4{0.1f, 0.1f, 0.1f, 1.0f});
}

TEST_CASE("The Editor and a game each add their own styles and strings to the engine's", "[ui][style]") {
    auto Files = std::make_shared<std::map<std::string, std::string, std::less<>>>();
    (*Files)["engine://ui/default_styles.json"] = EngineStyles;
    (*Files)["game://ui/styles.json"] = R"({"TextStyles": {"body": {"Color": "white", "SizePixels": 20}}})";
    (*Files)["engine://localization/engine_ko.json"] = R"({"menu.file": "파일"})";
    (*Files)["game://localization/ko.json"] = R"({"menu.file": "게임"})";
    (*Files)["engine://editor/ui/styles.json"] = R"({"TextStyles": {"body": {"Color": "white", "SizePixels": 14}}})";
    (*Files)["engine://editor/localization/ko.json"] = R"({"menu.file": "편집"})";
    const auto Check = [&Files](ui::UiPurpose Purpose, f32 BodySizePixels, std::string_view FileMenu) {
        ui::UiWorld Ui(
            ui::UiWorldConfig{.Purpose = Purpose, .ReadFile = MapReader{.Files = Files}, .DefaultLanguage = "ko"}
        );
        REQUIRE(ui::RegisterUi(Ui));
        REQUIRE(Ui.LoadStyles());
        REQUIRE(Ui.SetLanguage("ko"));
        CHECK(Ui.GetWorld().TryGetResource<ui::UiStyles>()->FindText("body"_id)->SizePixels == BodySizePixels);
        CHECK(Ui.GetWorld().TryGetResource<ui::UiStringTable>()->Strings.at("menu.file"_id) == FileMenu);
    };
    Check(ui::UiPurpose::Runtime, 20.0f, "게임");
    Check(ui::UiPurpose::Editor, 14.0f, "편집");
}

TEST_CASE("Styles are refused before RegisterUi and without a file reader", "[ui][style]") {
    ui::UiWorld Bare;
    CHECK(Bare.LoadStyles().error().Code == core::ErrorCode::Refused);
    REQUIRE(ui::RegisterUi(Bare));
    CHECK(Bare.LoadStyles().error().Code == core::ErrorCode::Refused);
}

TEST_CASE("A text or panel whose style is missing does not draw", "[ui][style]") {
    ui::UiWorld Ui(ui::UiWorldConfig{.ReadFile = test::MakeContentFileReader()});
    REQUIRE(ui::RegisterUi(Ui));
    REQUIRE(Ui.LoadStyles());
    world::World& Entities = Ui.GetWorld();
    const world::EntityId Box = Entities.Spawn();
    Entities.AddOrReplace<ui::NodeComponent>(Box, ui::NodeComponent{});
    Entities.AddOrReplace<ui::PanelComponent>(Box, ui::PanelComponent{.Style = "panel"_id});
    REQUIRE(Ui.Update(ui::UiFrameOptions{.DeltaSec = 0.0, .DisplayWidthPixels = 1920, .DisplayHeightPixels = 1080}));
    CHECK(Ui.GetDrawList().Commands.size() == 1u);

    Entities.Get<ui::PanelComponent>(Box).Style = "nothing"_id;
    REQUIRE(Ui.Update(ui::UiFrameOptions{.DeltaSec = 0.0, .DisplayWidthPixels = 1920, .DisplayHeightPixels = 1080}));
    CHECK(Ui.GetDrawList().Commands.empty());
}

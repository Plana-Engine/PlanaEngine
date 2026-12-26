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
    return Parsed.value_or(core::Json());
}

constexpr std::string_view EngineStyles = R"({
  "palette": {"white": [1, 1, 1, 1], "dark": [0.1, 0.1, 0.1, 1]},
  "text_styles": {"body": {"color": "white", "size_pixels": 32}, "title": {"color": "white", "size_pixels": 48}},
  "panel_styles": {"panel": {"background_color": "dark"}, "outline": {"border_color": "white"}},
  "button_styles": {"button": {
    "normal": {"panel": "panel", "text": "body"}, "hovered": {"panel": "outline", "text": "body"},
    "pressed": {"panel": "outline", "text": "title"}, "disabled": {"panel": "panel", "text": "body"}}}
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
        ParseJson(R"({"palette": {"white": [1, 0.9, 0.8, 1]},
                      "text_styles": {"body": {"color": "dark", "size_pixels": 40}}})"),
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
        std::pair<const char*, const char*>{R"({"colors": {}})", "unknown key 'colors'"},
        std::pair<const char*, const char*>{R"({"palette": {"a": [1, 2]}})", "palette 'a'"},
        std::pair<const char*, const char*>{
            R"({"text_styles": {"a": {"size_pixels": 10}}})",
            "text_styles.a.color: is required"
        },
        std::pair<const char*, const char*>{
            R"({"panel_styles": {"a": {"background_color": "red"}}})",
            "'red' is not a palette color"
        },
        std::pair<const char*, const char*>{
            R"({"palette": {"w": [1, 1, 1, 1]}, "text_styles": {"a": {"color": "w", "size": 10}}})",
            "unknown key 'size'"
        },
        std::pair<const char*, const char*>{
            R"({"palette": {"w": [1, 1, 1, 1]}, "text_styles": {"a": {"color": "w", "size_pixels": 0}}})",
            "above 0"
        },
        std::pair<const char*, const char*>{
            R"({"palette": {"w": [1, 1, 1, 1]}, "text_styles": {"a": {"color": "w", "outline_pixels": 2}}})",
            "goes with an outline_color"
        },
        std::pair<const char*, const char*>{
            R"({"palette": {"w": [1, 1, 1, 1]},
                "text_styles": {"a": {"color": "w", "size_pixels": 14, "outline_color": "w", "outline_pixels": 3}}})",
            "at most a seventh"
        },
        std::pair<const char*, const char*>{
            R"({"palette": {"w": [1, 1, 1, 1]}, "panel_styles": {"a": {"background_end_color": "w"}}})",
            "goes with a background_color"
        },
        std::pair<const char*, const char*>{
            R"({"button_styles": {"b": {"normal": {"panel": "p", "text": "t"}}}})",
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
        ParseJson(R"({"button_styles": {"half": {"normal": {"panel": "panel", "text": "body"}}}})"),
    };
    const core::Result<ui::UiStyles> Styles = test::ReadUiStyles(Files);
    REQUIRE_FALSE(Styles);
    CHECK(Styles.error().Message.find("button_styles.half.hovered") != std::string::npos);
}

TEST_CASE("A button style's click sound is a sound cue path", "[ui][style]") {
    constexpr std::string_view Looks = R"("normal": {"panel": "panel", "text": "body"},
        "hovered": {"panel": "panel", "text": "body"}, "pressed": {"panel": "panel", "text": "body"},
        "disabled": {"panel": "panel", "text": "body"})";
    const core::Result<ui::UiStyles> Styles = test::ReadUiStyles(
        std::vector<core::Json>{
            ParseJson(EngineStyles),
            ParseJson(
                std::format(
                    R"({{"button_styles": {{"clicky": {{{}, "click_sound": "game://audio/click.soundcue.json"}}}}}})",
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
                    R"({{"button_styles": {{"clicky": {{{}, "click_sound": "game://audio/click.wav"}}}}}})",
                    Looks
                )
            ),
        }
    );
    REQUIRE_FALSE(Wrong);
    CHECK(Wrong.error().Message.find("button_styles.clicky.click_sound") != std::string::npos);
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
    CHECK(Ui.Inspect()["text_styles"].AsU64() == 2u);

    (*Files)["game://ui/styles.json"] = R"({"text_styles": {"body": {"color": "white", "size_pixels": 20}}})";
    REQUIRE(Ui.LoadStyles());
    CHECK(Styles()->FindText("body"_id)->SizePixels == 20.0f);

    (*Files)["game://ui/styles.json"] = "{";
    CHECK_FALSE(Ui.LoadStyles());
    CHECK(Styles()->FindText("body"_id)->SizePixels == 20.0f);

    (*Files)["game://ui/styles.json"] = "{}";
    REQUIRE(Ui.LoadScreen("game://ui/hud.ui.json", ParseJson(R"({"schema_version": 5, "screen": "hud", "entities": [
            {"name": "title", "components": {"Node": {}, "Text": {"key": "hud.title", "style": "title"}}}]})")));
    (*Files)["engine://ui/default_styles.json"] = R"({"palette": {"w": [1, 1, 1, 1]},
        "text_styles": {"body": {"color": "w"}}})";
    const core::Result<std::string> Dropped = Ui.LoadStyles();
    REQUIRE_FALSE(Dropped);
    CHECK(Dropped.error().Message.find("'title'") != std::string::npos);
    CHECK(Styles()->FindText("title"_id) != nullptr);
}

TEST_CASE("Outlines and gradients of the style files read as written", "[ui][style]") {
    const std::vector<core::Json> Files = {
        ParseJson(EngineStyles),
        ParseJson(R"({"text_styles": {"loud": {"color": "white", "size_pixels": 42, "outline_color": "dark",
                                               "outline_pixels": 4}},
                      "panel_styles": {"fade": {"background_color": "dark", "background_end_color": "white",
                                                "background_direction": [1, 0]}}})"),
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
    (*Files)["game://ui/styles.json"] = R"({"panel_styles": {"torn": {"background_color": "whte"}}})";
    ui::UiWorld Ui(ui::UiWorldConfig{.ReadFile = MapReader{.Files = Files}});
    REQUIRE(ui::RegisterUi(Ui));
    const auto Open = [&Ui](std::string_view Name, std::string_view Style) {
        return Ui.OpenScreen(
            std::format("game://ui/{}.ui.json", Name),
            ParseJson(
                std::format(
                    R"({{"schema_version": 5, "screen": "{0}", "entities": [
                {{"name": "{0}_box", "components": {{"Node": {{}}, "Panel": {{"style": "{1}"}}}}}}]}})",
                    Name,
                    Style
                )
            )
        );
    };

    const core::Result<std::string> WrongStyles = Ui.LoadStyles();
    REQUIRE(WrongStyles);
    CHECK(WrongStyles->contains("game://ui/styles.json"));
    CHECK(WrongStyles->contains("panel_styles.torn.background_color"));
    CHECK(WrongStyles->contains("whte"));
    CHECK(Open("whole", "panel"));
    const core::Result<void> Torn = Open("torn", "torn");
    REQUIRE_FALSE(Torn);
    CHECK(Torn.error().Message.contains("game://ui/torn.ui.json"));
    CHECK(Ui.GetOpenScreens().size() == 1u);

    (*Files)["game://ui/styles.json"] = R"({"panel_styles": {"torn": {"background_color": "white"}}})";
    CHECK(test::ValueOf(Ui.LoadStyles()).empty());
    CHECK(Open("torn", "torn"));

    (*Files)["game://ui/styles.json"] = R"({"panel_styles": {"torn": {"background_color": "whte"}},
                                            "text_styles": {"body": {"color": "dark"}}})";
    CHECK_FALSE(test::ValueOf(Ui.LoadStyles()).empty());
    const auto* Styles = Ui.GetWorld().TryGetResource<ui::UiStyles>();
    CHECK(Styles->FindPanel("torn"_id)->BackgroundColor == core::Vec4{1.0f});
    CHECK(Styles->FindText("body"_id)->Color == core::Vec4{0.1f, 0.1f, 0.1f, 1.0f});
}

TEST_CASE("The Editor and a game each add their own styles and strings to the engine's", "[ui][style]") {
    auto Files = std::make_shared<std::map<std::string, std::string, std::less<>>>();
    (*Files)["engine://ui/default_styles.json"] = EngineStyles;
    (*Files)["game://ui/styles.json"] = R"({"text_styles": {"body": {"color": "white", "size_pixels": 20}}})";
    (*Files)["engine://localization/engine_ko.json"] = R"({"menu.file": "파일"})";
    (*Files)["game://localization/ko.json"] = R"({"menu.file": "게임"})";
    (*Files)["engine://editor/ui/styles.json"] = R"({"text_styles": {"body": {"color": "white", "size_pixels": 14}}})";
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

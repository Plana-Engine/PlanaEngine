#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestUiFiles.h"
#include "plana/core/Json.h"
#include "plana/core/StringId.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

constexpr std::string_view HudPath = "game://ui/hud.ui.json";
constexpr std::string_view PausePath = "game://ui/pause.ui.json";
constexpr std::string_view OptionsPath = "game://ui/options.ui.json";

constexpr const char* Hud = R"({
  "SchemaVersion": 5,
  "Screen": "hud",
  "Entities": [
    {"Name": "root", "Components": {
      "Node": {"Width": "100%", "Height": "100%"}}},
    {"Name": "hud_map", "Components": {
      "ChildOf": {"Parent": "root"},
      "Node": {"PositionType": "Absolute", "Left": "100px", "Top": "100px", "Width": "400px", "Height": "100px"},
      "Panel": {"Style": "button"},
      "ZIndex": {"Value": 10},
      "Button": {"Style": "button"},
      "UiAction": {"Name": "hud.map"}}}
  ]
})";

constexpr const char* Pause = R"({
  "SchemaVersion": 5,
  "Screen": "pause",
  "InputMode": "menu",
  "CancelAction": "pause.resume",
  "Entities": [
    {"Name": "root", "Components": {
      "Node": {"Width": "100%", "Height": "100%"}}},
    {"Name": "pause_resume", "Components": {
      "ChildOf": {"Parent": "root"},
      "Node": {"PositionType": "Absolute", "Left": "100px", "Top": "100px", "Width": "400px", "Height": "100px"},
      "Panel": {"Style": "button"},
      "Button": {"Style": "button"},
      "UiAction": {"Name": "pause.resume"}}},
    {"Name": "pause_options", "Components": {
      "ChildOf": {"Parent": "root"},
      "Node": {"PositionType": "Absolute", "Left": "100px", "Top": "300px", "Width": "400px", "Height": "100px"},
      "Panel": {"Style": "button"},
      "Button": {"Style": "button"},
      "UiAction": {"Name": "pause.options"}}}
  ]
})";

constexpr const char* Options = R"({
  "SchemaVersion": 5,
  "Screen": "options",
  "InputMode": "menu",
  "Entities": [
    {"Name": "root", "Components": {
      "Node": {"Width": "100%", "Height": "100%"}}},
    {"Name": "options_back", "Components": {
      "ChildOf": {"Parent": "root"},
      "Node": {"PositionType": "Absolute", "Left": "700px", "Top": "100px", "Width": "400px", "Height": "100px"},
      "Panel": {"Style": "button"},
      "Button": {"Style": "button"},
      "UiAction": {"Name": "options.back"}}}
  ]
})";

constexpr core::Vec2 OnFirstButton{300.0f, 150.0f};

core::Json Parse(std::string_view Text) {
    core::Result<core::Json> Parsed = core::Json::Parse(Text);
    REQUIRE(Parsed.has_value());
    return std::move(Parsed).value_or(core::Json());
}

struct StackWorld {
    ui::UiWorld Ui{ui::UiWorldConfig{.ReadFile = test::MakeContentFileReader()}};

    StackWorld() {
        REQUIRE(ui::RegisterUi(Ui));
        REQUIRE(Ui.LoadStyles());
        Ui.SetActionNames({"hud.map"_id, "pause.resume"_id, "pause.options"_id, "options.back"_id});
    }

    void Open(std::string_view Path, const char* Screen) {
        REQUIRE(Ui.OpenScreen(Path, Parse(Screen)));
        Update();
    }

    void Update() {
        REQUIRE(Ui.Update(
            ui::UiFrameOptions{.DeltaSec = 1.0 / 60.0, .DisplayWidthPixels = 1920, .DisplayHeightPixels = 1080}
        ));
    }

    world::EntityId Find(std::string_view Name) {
        return Ui.GetWorld().FindEntityByName(Name);
    }

    world::EntityId Focused() {
        return Ui.GetWorld().Resolve(Ui.GetWorld().TryGetResource<ui::InputFocus>()->Focused);
    }

    u32 StackIndexOf(std::string_view Name) {
        return Ui.GetWorld().Get<ui::NodeRuntimeComponent>(Find(Name)).StackIndex;
    }

    std::vector<core::StringId> Click(core::Vec2 At) {
        const ui::UiInput Tap{
            .PointerPresent = true,
            .PointerPixels = At,
            .PointerPressed = true,
            .PointerDown = false,
            .PointerReleased = true,
        };
        std::vector<core::StringId> Names;
        for (const ui::UiRequestedAction& Action : Ui.HandleInput(Tap).Actions) {
            Names.push_back(Action.Action);
        }
        return Names;
    }
};

}  // namespace

TEST_CASE("A menu opened over a HUD draws on top and takes the input from the HUD's buttons", "[ui][screen][stack]") {
    StackWorld Test;
    Test.Open(HudPath, Hud);

    CHECK(Test.Click(OnFirstButton) == std::vector<core::StringId>{"hud.map"_id});
    const ui::UiInputUse HudKeys = Test.Ui.HandleInput(ui::UiInput{.DownPressed = true, .ConfirmPressed = true});
    CHECK_FALSE(HudKeys.NavigationUsed);
    CHECK_FALSE(HudKeys.AllInputUsed);
    CHECK(HudKeys.Actions.empty());
    CHECK_FALSE(Test.Focused().IsValid());

    Test.Open(PausePath, Pause);
    CHECK(Test.Ui.GetOpenScreens() == std::vector<std::string>{std::string(HudPath), std::string(PausePath)});
    CHECK_FALSE(Test.Focused().IsValid());
    CHECK(Test.StackIndexOf("pause_resume") > Test.StackIndexOf("hud_map"));
    CHECK(Test.Click(OnFirstButton) == std::vector<core::StringId>{"pause.resume"_id});
    CHECK_FALSE(Test.Focused().IsValid());
    Test.Ui.HandleInput(ui::UiInput{.DownPressed = true});
    CHECK(Test.Focused() == Test.Find("pause_resume"));
    const ui::UiInputUse MenuKeys = Test.Ui.HandleInput(ui::UiInput{.DownPressed = true});
    CHECK(MenuKeys.NavigationUsed);
    CHECK(MenuKeys.AllInputUsed);
    CHECK(Test.Focused() == Test.Find("pause_options"));
    CHECK(
        Test.Ui.HandleInput(ui::UiInput{.CancelPressed = true}).Actions ==
        std::vector<ui::UiRequestedAction>{{"pause.resume"_id}}
    );
    CHECK(Test.Ui.OpenScreen(PausePath, Parse(Pause)));
    Test.Update();
    CHECK(Test.Ui.GetOpenScreens() == std::vector<std::string>{std::string(HudPath), std::string(PausePath)});
    CHECK(Test.Focused() == Test.Find("pause_options"));

    REQUIRE(Test.Ui.CloseScreen(PausePath));
    Test.Update();
    CHECK(Test.Ui.GetOpenScreens() == std::vector<std::string>{std::string(HudPath)});
    CHECK_FALSE(Test.Find("pause_resume").IsValid());
    CHECK_FALSE(Test.Focused().IsValid());
    CHECK(Test.Click(OnFirstButton) == std::vector<core::StringId>{"hud.map"_id});
    CHECK_FALSE(Test.Ui.CloseScreen(PausePath));
}

TEST_CASE("Closing a menu gives the focus back to where it was on the menu under it", "[ui][screen][stack][focus]") {
    StackWorld Test;
    Test.Open(PausePath, Pause);
    Test.Ui.HandleInput(ui::UiInput{.DownPressed = true});
    Test.Ui.HandleInput(ui::UiInput{.DownPressed = true});
    const world::EntityId OptionsButton = Test.Find("pause_options");
    REQUIRE(Test.Focused() == OptionsButton);

    Test.Open(OptionsPath, Options);
    CHECK_FALSE(Test.Focused().IsValid());
    Test.Ui.HandleInput(ui::UiInput{.DownPressed = true});
    CHECK(Test.Focused() == Test.Find("options_back"));
    CHECK(Test.Ui.HandleInput(ui::UiInput{.CancelPressed = true}).Actions.empty());

    REQUIRE(Test.Ui.ReloadScreen(PausePath, Parse(Pause)));
    CHECK(Test.Ui.GetOpenScreens().size() == 2u);
    CHECK(Test.Find("pause_options") == OptionsButton);

    REQUIRE(Test.Ui.CloseScreen(OptionsPath));
    Test.Update();
    CHECK(Test.Focused() == OptionsButton);
}

TEST_CASE("Hot Reload can turn an open screen's text into a node with children", "[ui][screen][hotreload]") {
    StackWorld Test;
    constexpr std::string_view Path = "game://ui/label.ui.json";
    Test.Open(Path, R"({"SchemaVersion": 5, "Screen": "label", "Entities": [
        {"Name": "label", "Components": {"Node": {}, "Text": {"Key": "menu.resume", "Style": "button"}}}]})");
    const core::Json AsContainer = Parse(R"({"SchemaVersion": 5, "Screen": "label", "Entities": [
        {"Name": "label", "Components": {"Node": {}}},
        {"Name": "icon", "Components": {
            "Node": {"Width": "20px", "Height": "10px"}, "ChildOf": {"Parent": "label"}}}]})");
    REQUIRE(Test.Ui.ReloadScreen(Path, AsContainer));
    Test.Update();
    const auto& Placed = std::as_const(Test.Ui.GetWorld()).Get<ui::NodeRuntimeComponent>(Test.Find("icon"));
    CHECK(Placed.SizePixels == core::Vec2{20.0f, 10.0f});
}

TEST_CASE("A screen's input mode and cancel action are checked when it opens", "[ui][screen][stack]") {
    StackWorld Test;
    const auto WithHeader = [](std::string_view Header) {
        return Parse(
            std::string(R"({"SchemaVersion": 5, "Screen": "a", )") + std::string(Header) +
            R"(, "Entities": [{"Name": "root", "Components": {"Node": {}}}]})"
        );
    };
    CHECK(Test.Ui.OpenScreen("game://ui/a.ui.json", WithHeader(R"("InputMode": "game")")));
    CHECK_FALSE(Test.Ui.OpenScreen("game://ui/b.ui.json", WithHeader(R"("InputMode": "hud")")));
    CHECK_FALSE(Test.Ui.OpenScreen("game://ui/b.ui.json", WithHeader(R"("CancelAction": "pause.resume")")));
    CHECK_FALSE(
        Test.Ui.OpenScreen("game://ui/b.ui.json", WithHeader(R"("InputMode": "menu", "CancelAction": "pause.quit")"))
    );
    CHECK(
        Test.Ui.OpenScreen("game://ui/b.ui.json", WithHeader(R"("InputMode": "menu", "CancelAction": "pause.resume")"))
    );
    CHECK_FALSE(Test.Ui.ReloadScreen("game://ui/c.ui.json", WithHeader(R"("InputMode": "game")")));
    CHECK(Test.Ui.GetOpenScreens() == std::vector<std::string>{"game://ui/a.ui.json", "game://ui/b.ui.json"});
}

TEST_CASE("Inspect lists the open screens and the focused button", "[ui][screen][stack]") {
    const ui::UiWorld Empty;
    CHECK(Empty.Inspect()["Screens"].Size() == 0u);
    CHECK(Empty.Inspect()["Focus"].IsNull());

    StackWorld Test;
    Test.Open(HudPath, Hud);
    Test.Open(PausePath, Pause);
    CHECK(Test.Ui.Inspect()["Focus"].IsNull());
    Test.Ui.HandleInput(ui::UiInput{.DownPressed = true});
    const core::Json State = Test.Ui.Inspect();
    REQUIRE(State["Screens"].Size() == 2u);
    CHECK(State["Screens"][0]["Path"] == std::string(HudPath));
    CHECK(State["Screens"][0]["InputMode"] == "game");
    CHECK(State["Screens"][1]["InputMode"] == "menu");
    CHECK(State["Screens"][1]["CancelAction"] == "pause.resume");
    CHECK(State["Focus"]["Name"] == "pause_resume");
}

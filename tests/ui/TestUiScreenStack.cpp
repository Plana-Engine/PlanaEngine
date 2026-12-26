#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestUiFiles.h"
#include "TestValueOf.h"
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
  "schema_version": 5,
  "screen": "hud",
  "entities": [
    {"name": "root", "components": {
      "Node": {"width": "100%", "height": "100%"}}},
    {"name": "hud_map", "components": {
      "ChildOf": {"parent": "root"},
      "Node": {"position_type": "Absolute", "left": "100px", "top": "100px", "width": "400px", "height": "100px"},
      "Panel": {"style": "button"},
      "ZIndex": {"value": 10},
      "Button": {"style": "button"},
      "UiAction": {"name": "hud.map"}}}
  ]
})";

constexpr const char* Pause = R"({
  "schema_version": 5,
  "screen": "pause",
  "input_mode": "menu",
  "cancel_action": "pause.resume",
  "entities": [
    {"name": "root", "components": {
      "Node": {"width": "100%", "height": "100%"}}},
    {"name": "pause_resume", "components": {
      "ChildOf": {"parent": "root"},
      "Node": {"position_type": "Absolute", "left": "100px", "top": "100px", "width": "400px", "height": "100px"},
      "Panel": {"style": "button"},
      "Button": {"style": "button"},
      "UiAction": {"name": "pause.resume"}}},
    {"name": "pause_options", "components": {
      "ChildOf": {"parent": "root"},
      "Node": {"position_type": "Absolute", "left": "100px", "top": "300px", "width": "400px", "height": "100px"},
      "Panel": {"style": "button"},
      "Button": {"style": "button"},
      "UiAction": {"name": "pause.options"}}}
  ]
})";

constexpr const char* Options = R"({
  "schema_version": 5,
  "screen": "options",
  "input_mode": "menu",
  "entities": [
    {"name": "root", "components": {
      "Node": {"width": "100%", "height": "100%"}}},
    {"name": "options_back", "components": {
      "ChildOf": {"parent": "root"},
      "Node": {"position_type": "Absolute", "left": "700px", "top": "100px", "width": "400px", "height": "100px"},
      "Panel": {"style": "button"},
      "Button": {"style": "button"},
      "UiAction": {"name": "options.back"}}}
  ]
})";

constexpr core::Vec2 OnFirstButton{300.0f, 150.0f};

core::Json Parse(std::string_view Text) {
    core::Result<core::Json> Parsed = core::Json::Parse(Text);
    REQUIRE(Parsed.has_value());
    return test::ValueOf(std::move(Parsed));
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
    Test.Open(Path, R"({"schema_version": 5, "screen": "label", "entities": [
        {"name": "label", "components": {"Node": {}, "Text": {"key": "menu.resume", "style": "button"}}}]})");
    const core::Json AsContainer = Parse(R"({"schema_version": 5, "screen": "label", "entities": [
        {"name": "label", "components": {"Node": {}}},
        {"name": "icon", "components": {
            "Node": {"width": "20px", "height": "10px"}, "ChildOf": {"parent": "label"}}}]})");
    REQUIRE(Test.Ui.ReloadScreen(Path, AsContainer));
    Test.Update();
    const auto& Placed = std::as_const(Test.Ui.GetWorld()).Get<ui::NodeRuntimeComponent>(Test.Find("icon"));
    CHECK(Placed.SizePixels == core::Vec2{20.0f, 10.0f});
}

TEST_CASE("A screen's input mode and cancel action are checked when it opens", "[ui][screen][stack]") {
    StackWorld Test;
    const auto WithHeader = [](std::string_view Header) {
        return Parse(
            std::string(R"({"schema_version": 5, "screen": "a", )") + std::string(Header) +
            R"(, "entities": [{"name": "root", "components": {"Node": {}}}]})"
        );
    };
    CHECK(Test.Ui.OpenScreen("game://ui/a.ui.json", WithHeader(R"("input_mode": "game")")));
    CHECK_FALSE(Test.Ui.OpenScreen("game://ui/b.ui.json", WithHeader(R"("input_mode": "hud")")));
    CHECK_FALSE(Test.Ui.OpenScreen("game://ui/b.ui.json", WithHeader(R"("cancel_action": "pause.resume")")));
    CHECK_FALSE(
        Test.Ui.OpenScreen("game://ui/b.ui.json", WithHeader(R"("input_mode": "menu", "cancel_action": "pause.quit")"))
    );
    CHECK(Test.Ui.OpenScreen(
        "game://ui/b.ui.json",
        WithHeader(R"("input_mode": "menu", "cancel_action": "pause.resume")")
    ));
    CHECK_FALSE(Test.Ui.ReloadScreen("game://ui/c.ui.json", WithHeader(R"("input_mode": "game")")));
    CHECK(Test.Ui.GetOpenScreens() == std::vector<std::string>{"game://ui/a.ui.json", "game://ui/b.ui.json"});
}

TEST_CASE("Inspect lists the open screens and the focused button", "[ui][screen][stack]") {
    const ui::UiWorld Empty;
    CHECK(Empty.Inspect()["screens"].Size() == 0u);
    CHECK(Empty.Inspect()["focus"].IsNull());

    StackWorld Test;
    Test.Open(HudPath, Hud);
    Test.Open(PausePath, Pause);
    CHECK(Test.Ui.Inspect()["focus"].IsNull());
    Test.Ui.HandleInput(ui::UiInput{.DownPressed = true});
    const core::Json State = Test.Ui.Inspect();
    REQUIRE(State["screens"].Size() == 2u);
    CHECK(State["screens"][0]["path"] == std::string(HudPath));
    CHECK(State["screens"][0]["input_mode"] == "game");
    CHECK(State["screens"][1]["input_mode"] == "menu");
    CHECK(State["screens"][1]["cancel_action"] == "pause.resume");
    CHECK(State["focus"]["name"] == "pause_resume");
}

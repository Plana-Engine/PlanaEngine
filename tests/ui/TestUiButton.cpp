#include <catch2/catch_test_macros.hpp>
#include <optional>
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

// A menu of three buttons in a column at x 100..500: resume (y 100..200, with a label), quit (y 300..400) and a
// disabled one (y 500..600).
constexpr const char* Menu = R"({
  "schema_version": 5,
  "screen": "menu",
  "entities": [
    {"uuid": "7a000000-0000-4000-8000-000000000001", "name": "resume", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "100px", "width": "400px", "height": "100px"},
      "Panel": {"style": "button"},
      "Button": {"style": "button"},
      "UiAction": {"name": "menu.resume"}}},
    {"uuid": "7a000000-0000-4000-8000-000000000002", "name": "resume_label", "components": {
      "Node": {},
      "Text": {"key": "menu.resume", "style": "button"},
      "ChildOf": {"parent": "7a000000-0000-4000-8000-000000000001"}}},
    {"uuid": "7a000000-0000-4000-8000-000000000003", "name": "quit", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "300px", "width": "400px", "height": "100px"},
      "Panel": {"style": "button"},
      "Button": {"style": "button"},
      "UiAction": {"name": "menu.quit"}}},
    {"uuid": "7a000000-0000-4000-8000-000000000004", "name": "locked", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "500px", "width": "400px", "height": "100px"},
      "Panel": {"style": "button"},
      "Button": {"style": "button", "disabled": true},
      "UiAction": {"name": "menu.quit"}}}
  ]
})";

core::Json Parse(const char* Text) {
    std::optional<core::Json> Parsed = core::Json::Parse(Text);
    REQUIRE(Parsed.has_value());
    return std::move(Parsed).value_or(core::Json());
}

struct MenuWorld {
    ui::UiWorld Ui{ui::UiWorldConfig{.ReadFile = test::MakeContentFileReader()}};

    MenuWorld() {
        REQUIRE(ui::RegisterUi(Ui));
        REQUIRE(Ui.LoadStyles());
        Ui.SetActionNames({"menu.resume"_id, "menu.quit"_id});
        REQUIRE(Ui.LoadScreen("game://ui/menu.ui.json", Parse(Menu)));
        Update();
    }

    world::EntityId Find(std::string_view Name) {
        return Ui.GetWorld().FindEntityByName(Name);
    }

    ui::UiInteraction InteractionOf(std::string_view Name) {
        return Ui.GetWorld().TryGet<ui::InteractionRuntimeComponent>(Find(Name))->Value;
    }

    core::StringId PanelStyleOf(std::string_view Name) {
        return Ui.GetWorld().TryGet<ui::PanelComponent>(Find(Name))->Style;
    }

    world::EntityId Focused() {
        return Ui.GetWorld().Resolve(Ui.GetWorld().TryGetResource<ui::InputFocus>()->Focused);
    }

    void Update() {
        REQUIRE(Ui.Update(
            ui::UiFrameOptions{.DeltaSec = 1.0 / 60.0, .DisplayWidthPixels = 1920, .DisplayHeightPixels = 1080}
        ));
    }

    ui::UiInputUse Pointer(core::Vec2 At, bool Pressed, bool Down, bool Released) {
        return Ui.HandleInput(
            ui::UiInput{
                .PointerPresent = true,
                .PointerPixels = At,
                .PointerPressed = Pressed,
                .PointerDown = Down,
                .PointerReleased = Released,
            }
        );
    }
};

constexpr core::Vec2 OnResume{300.0f, 150.0f};
constexpr core::Vec2 OnQuit{300.0f, 350.0f};
constexpr core::Vec2 OnLocked{300.0f, 550.0f};
constexpr core::Vec2 OnNothing{1500.0f, 900.0f};

}  // namespace

TEST_CASE("A screen loads only the UI actions the game handles and the button styles that exist", "[ui][button]") {
    ui::UiWorld Ui{ui::UiWorldConfig{.ReadFile = test::MakeContentFileReader()}};
    REQUIRE(ui::RegisterUi(Ui));
    REQUIRE(Ui.LoadStyles());
    CHECK_FALSE(Ui.LoadScreen("game://ui/menu.ui.json", Parse(Menu)));
    Ui.SetActionNames({"menu.resume"_id});
    CHECK_FALSE(Ui.LoadScreen("game://ui/menu.ui.json", Parse(Menu)));
    Ui.SetActionNames({"menu.quit"_id, "menu.resume"_id});
    CHECK(Ui.LoadScreen("game://ui/menu.ui.json", Parse(Menu)));

    constexpr const char* UnknownStyle = R"({"schema_version": 5, "screen": "menu", "entities": [
      {"components": {"Node": {}, "Button": {"style": "no_such_style"}}}]})";
    CHECK_FALSE(Ui.LoadScreen("game://ui/other.ui.json", Parse(UnknownStyle)));
}

TEST_CASE("A click is a press and a release on the same button, and it asks for the button's action", "[ui][button]") {
    MenuWorld Test;
    CHECK(Test.InteractionOf("resume") == ui::UiInteraction::None);

    // Hovering shows the hovered look and takes no input.
    const ui::UiInputUse Hover = Test.Pointer(OnResume, false, false, false);
    CHECK_FALSE(Hover.PointerUsed);
    CHECK(Test.InteractionOf("resume") == ui::UiInteraction::Hovered);
    Test.Update();
    CHECK(Test.PanelStyleOf("resume") == "button_hovered"_id);
    CHECK(Test.PanelStyleOf("quit") == "button"_id);

    const ui::UiInputUse Press = Test.Pointer(OnResume, true, true, false);
    CHECK(Press.PointerUsed);
    CHECK(Press.Actions.empty());
    CHECK(Test.InteractionOf("resume") == ui::UiInteraction::Pressed);
    Test.Update();
    CHECK(Test.PanelStyleOf("resume") == "button_pressed"_id);

    const ui::UiInputUse Release = Test.Pointer(OnResume, false, false, true);
    CHECK(Release.PointerUsed);
    CHECK(Release.Actions == std::vector<core::StringId>{"menu.resume"_id});
    CHECK(Test.InteractionOf("resume") == ui::UiInteraction::Hovered);

    // Pressed on one button and let go over another: no click.
    CHECK(Test.Pointer(OnResume, true, true, false).PointerUsed);
    const ui::UiInputUse Moved = Test.Pointer(OnQuit, false, false, true);
    CHECK(Moved.PointerUsed);
    CHECK(Moved.Actions.empty());

    // A press on no button is the game's.
    CHECK_FALSE(Test.Pointer(OnNothing, true, true, false).PointerUsed);
    CHECK_FALSE(Test.Pointer(OnNothing, false, false, true).PointerUsed);

    // A disabled button takes the click and asks for nothing.
    CHECK(Test.Pointer(OnLocked, true, true, false).PointerUsed);
    CHECK(Test.InteractionOf("locked") == ui::UiInteraction::None);
    CHECK(Test.Pointer(OnLocked, false, false, true).Actions.empty());
    Test.Update();
    CHECK(Test.PanelStyleOf("locked") == "button_disabled"_id);
}

TEST_CASE(
    "Navigation moves the input focus between buttons and confirm presses the focused one",
    "[ui][button][focus]"
) {
    MenuWorld Test;
    CHECK_FALSE(Test.Focused().IsValid());

    // Confirm with nothing focused is the game's.
    const ui::UiInputUse Unfocused = Test.Ui.HandleInput(ui::UiInput{.ConfirmPressed = true});
    CHECK_FALSE(Unfocused.NavigationUsed);
    CHECK(Unfocused.Actions.empty());

    // The first press focuses the top-left button.
    CHECK(Test.Ui.HandleInput(ui::UiInput{.DownPressed = true}).NavigationUsed);
    CHECK(Test.Focused() == Test.Find("resume"));
    Test.Update();
    CHECK(Test.PanelStyleOf("resume") == "button_hovered"_id);

    (void)Test.Ui.HandleInput(ui::UiInput{.DownPressed = true});
    CHECK(Test.Focused() == Test.Find("quit"));
    // The disabled button below never takes the focus.
    CHECK(Test.Ui.HandleInput(ui::UiInput{.DownPressed = true}).NavigationUsed);
    CHECK(Test.Focused() == Test.Find("quit"));

    const ui::UiInputUse Confirm = Test.Ui.HandleInput(ui::UiInput{.ConfirmPressed = true});
    CHECK(Confirm.NavigationUsed);
    CHECK(Confirm.Actions == std::vector<core::StringId>{"menu.quit"_id});

    (void)Test.Ui.HandleInput(ui::UiInput{.UpPressed = true});
    CHECK(Test.Focused() == Test.Find("resume"));

    // A click moves the focus to the clicked button.
    (void)Test.Pointer(OnQuit, true, true, false);
    CHECK(Test.Focused() == Test.Find("quit"));
}

TEST_CASE("A button's text children show its look's text style", "[ui][button]") {
    MenuWorld Test;
    auto& Styles = *Test.Ui.GetWorld().TryGetResource<ui::UiStyles>();
    ui::UiButtonStyle Style = *Styles.FindButton("button"_id);
    Style.States[static_cast<usize>(ui::UiButtonState::Hovered)].Text = "title"_id;
    Styles.ButtonStyles.insert_or_assign("button"_id, Style);

    Test.Update();
    const world::EntityId Label = Test.Find("resume_label");
    CHECK(Test.Ui.GetWorld().TryGet<ui::TextComponent>(Label)->Style == "button"_id);
    (void)Test.Pointer(OnResume, false, false, false);
    Test.Update();
    CHECK(Test.Ui.GetWorld().TryGet<ui::TextComponent>(Label)->Style == "title"_id);
}

// Dropdown: a Button that opens its list of options (a DropdownPopup child, drawn over the screen with GlobalZIndex),
// shows the chosen option's text and asks for its UiAction with the chosen index.

#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestUiFiles.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

struct LanguageResource {
    static constexpr std::string_view ResourceName = "Language";
    u32 Chosen = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<LanguageResource>("Language", "Test game language setting")
                .Field("Chosen", &LanguageResource::Chosen)
                .Build();
        return Descriptor;
    }
};

// A menu: a language dropdown (x 100..500, y 100..160) inside a clipping row, its three-option list opening below it
// (y 160..340, 60 each), and an apply button (x 250..650, y 200..260) that the open list partly covers.
constexpr const char* LanguageMenu = R"({
  "schema_version": 5,
  "screen": "language",
  "input_mode": "menu",
  "cancel_action": "settings.close",
  "entities": [
    {"uuid": "d0000000-0000-4000-8000-000000000010", "name": "row", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "100px", "width": "400px", "height": "60px",
               "overflow_x": "Clip", "overflow_y": "Clip"}}},
    {"uuid": "d0000000-0000-4000-8000-000000000011", "name": "language", "components": {
      "Node": {"width": "400px", "height": "60px"},
      "Panel": {"style": "button"},
      "Button": {"style": "button"},
      "Dropdown": {},
      "UiAction": {"name": "settings.language"},
      "ChildOf": {"parent": "d0000000-0000-4000-8000-000000000010"}}},
    {"uuid": "d0000000-0000-4000-8000-000000000012", "name": "face", "components": {
      "Node": {},
      "Text": {"key": "lang.none", "style": "body"},
      "ChildOf": {"parent": "d0000000-0000-4000-8000-000000000011"}}},
    {"uuid": "d0000000-0000-4000-8000-000000000013", "name": "popup", "components": {
      "Node": {"position_type": "Absolute", "left": "0px", "top": "100%", "width": "100%",
               "flex_direction": "Column"},
      "Panel": {"style": "panel"},
      "DropdownPopup": {},
      "GlobalZIndex": {"value": 1},
      "ChildOf": {"parent": "d0000000-0000-4000-8000-000000000011"}}},
    {"uuid": "d0000000-0000-4000-8000-000000000014", "name": "english", "components": {
      "Node": {"height": "60px"}, "Button": {"style": "row"},
      "ChildOf": {"parent": "d0000000-0000-4000-8000-000000000013"}}},
    {"uuid": "d0000000-0000-4000-8000-000000000015", "components": {
      "Node": {}, "Text": {"key": "lang.en", "style": "body"},
      "ChildOf": {"parent": "d0000000-0000-4000-8000-000000000014"}}},
    {"uuid": "d0000000-0000-4000-8000-000000000016", "name": "korean", "components": {
      "Node": {"height": "60px"}, "Button": {"style": "row"},
      "ChildOf": {"parent": "d0000000-0000-4000-8000-000000000013"}}},
    {"uuid": "d0000000-0000-4000-8000-000000000017", "components": {
      "Node": {}, "Text": {"key": "lang.ko", "style": "body", "args": {"region": "KR"}},
      "ChildOf": {"parent": "d0000000-0000-4000-8000-000000000016"}}},
    {"uuid": "d0000000-0000-4000-8000-000000000018", "name": "japanese", "components": {
      "Node": {"height": "60px"}, "Button": {"style": "row"},
      "ChildOf": {"parent": "d0000000-0000-4000-8000-000000000013"}}},
    {"uuid": "d0000000-0000-4000-8000-000000000019", "components": {
      "Node": {}, "Text": {"key": "lang.ja", "style": "body"},
      "ChildOf": {"parent": "d0000000-0000-4000-8000-000000000018"}}},
    {"uuid": "d0000000-0000-4000-8000-000000000020", "name": "apply", "components": {
      "Node": {"position_type": "Absolute", "left": "250px", "top": "200px", "width": "400px", "height": "60px"},
      "Panel": {"style": "button"},
      "Button": {"style": "button"},
      "UiAction": {"name": "settings.apply"}}}
  ]
})";

core::Json Parse(std::string_view Text) {
    std::optional<core::Json> Parsed = core::Json::Parse(Text);
    REQUIRE(Parsed.has_value());
    return std::move(Parsed).value_or(core::Json());
}

// LanguageMenu with Old replaced by New.
core::Json Edited(std::string_view Old, std::string_view New) {
    std::string Text(LanguageMenu);
    const usize At = Text.find(Old);
    REQUIRE(At != std::string::npos);
    Text.replace(At, Old.size(), New);
    return Parse(Text);
}

struct LanguageWorld {
    world::World Game;
    ui::UiWorld Ui{ui::UiWorldConfig{.ReadFile = test::MakeContentFileReader()}};

    LanguageWorld() {
        Game.RegisterGameResource<LanguageResource>();
        REQUIRE(ui::RegisterUi(Ui));
        REQUIRE(Ui.LoadStyles());
        Ui.SetGameWorld(&Game);
        Ui.SetActionNames({"settings.apply"_id, "settings.close"_id, "settings.language"_id});
        REQUIRE(Ui.LoadScreen("game://ui/language.ui.json", Parse(LanguageMenu)));
        Update();
    }

    world::EntityId Find(std::string_view Name) {
        return Ui.GetWorld().FindEntityByName(Name);
    }

    void Update() {
        REQUIRE(Ui.Update(
            ui::UiFrameOptions{.DeltaSec = 1.0 / 60.0, .DisplayWidthPixels = 1920, .DisplayHeightPixels = 1080}
        ));
    }

    ui::UiInputUse Click(core::Vec2 At) {
        return Ui.HandleInput(
            ui::UiInput{
                .PointerPresent = true,
                .PointerPixels = At,
                .PointerPressed = true,
                .PointerDown = false,
                .PointerReleased = true,
            }
        );
    }

    ui::UiInputUse Keys(const ui::UiInput& Input) {
        return Ui.HandleInput(Input);
    }

    bool Open() {
        return Ui.GetWorld().TryGet<ui::DropdownRuntimeComponent>(Find("language"))->Open;
    }

    u32 Selected() {
        return Ui.GetWorld().TryGet<ui::DropdownComponent>(Find("language"))->Selected;
    }

    world::EntityId Focused() {
        return Ui.GetWorld().Resolve(Ui.GetWorld().TryGetResource<ui::InputFocus>()->Focused);
    }

    const ui::NodeRuntimeComponent& Placed(std::string_view Name) {
        return *Ui.GetWorld().TryGet<ui::NodeRuntimeComponent>(Find(Name));
    }

    const ui::TextComponent& Face() {
        return *Ui.GetWorld().TryGet<ui::TextComponent>(Find("face"));
    }
};

using Actions = std::vector<ui::UiRequestedAction>;

constexpr core::Vec2 OnDropdown{300.0f, 130.0f};
constexpr core::Vec2 OnKorean{300.0f, 250.0f};
constexpr core::Vec2 OnApplyUncovered{600.0f, 230.0f};

}  // namespace

TEST_CASE("A dropdown opens its list over the screen and asks for the chosen option's index", "[ui][dropdown]") {
    LanguageWorld Test;
    // Closed, the list is not shown and the face shows the chosen option's text.
    CHECK_FALSE(Test.Placed("popup").Shown);
    CHECK(Test.Face().Key == "lang.en"_id);

    const ui::UiInputUse Opened = Test.Click(OnDropdown);
    CHECK(Opened.Actions.empty());
    CHECK(Test.Open());
    Test.Update();
    CHECK(Test.Placed("popup").Shown);
    // The focus goes to the chosen option on the first frame the list is shown.
    CHECK(Test.Focused() == Test.Find("language"));
    (void)Test.Keys(ui::UiInput{});
    CHECK(Test.Focused() == Test.Find("english"));
    CHECK(Test.Placed("korean").PositionPixels == core::Vec2{100.0f, 220.0f});
    // Its clipping row does not cut the list, and the list draws over the apply button.
    CHECK(Test.Placed("popup").ClipMaxPixels == core::Vec2{1920.0f, 1080.0f});
    CHECK(Test.Placed("korean").StackIndex > Test.Placed("apply").StackIndex);

    // The list covers the apply button: the click is the option's.
    const ui::UiInputUse Chosen = Test.Click(OnKorean);
    CHECK(Chosen.Actions == Actions{{.Action = "settings.language"_id, .Input = 1.0f}});
    CHECK_FALSE(Test.Open());
    CHECK(Test.Selected() == 1u);
    CHECK(Test.Focused() == Test.Find("language"));
    Test.Update();
    CHECK_FALSE(Test.Placed("popup").Shown);
    CHECK(Test.Face().Key == "lang.ko"_id);
    CHECK(Test.Face().Args.Find("region") != nullptr);

    // Closed again, the apply button takes clicks.
    CHECK(Test.Click(OnKorean).Actions == Actions{{.Action = "settings.apply"_id}});
}

TEST_CASE("While a dropdown's list is open only its options take input", "[ui][dropdown][focus]") {
    LanguageWorld Test;

    // A press outside the open list closes it and asks for nothing, not even of the button it lands on.
    (void)Test.Click(OnDropdown);
    const ui::UiInputUse Outside = Test.Click(OnApplyUncovered);
    CHECK(Outside.PointerUsed);
    CHECK(Outside.Actions.empty());
    CHECK_FALSE(Test.Open());

    // Keyboard (closing gave the focus back to the dropdown): confirm opens with the focus on the chosen option,
    // navigation stays in the list.
    REQUIRE(Test.Focused() == Test.Find("language"));
    (void)Test.Keys(ui::UiInput{.ConfirmPressed = true});
    Test.Update();
    (void)Test.Keys(ui::UiInput{});
    CHECK(Test.Focused() == Test.Find("english"));
    (void)Test.Keys(ui::UiInput{.DownPressed = true});
    (void)Test.Keys(ui::UiInput{.DownPressed = true});
    CHECK(Test.Focused() == Test.Find("japanese"));
    (void)Test.Keys(ui::UiInput{.DownPressed = true});
    CHECK(Test.Focused() == Test.Find("japanese"));

    // Cancel closes the list before the menu's cancel_action.
    const ui::UiInputUse Cancelled = Test.Keys(ui::UiInput{.CancelPressed = true});
    CHECK(Cancelled.Actions.empty());
    CHECK_FALSE(Test.Open());
    CHECK(Test.Selected() == 0u);
    CHECK(Test.Keys(ui::UiInput{.CancelPressed = true}).Actions == Actions{{.Action = "settings.close"_id}});

    (void)Test.Keys(ui::UiInput{.ConfirmPressed = true});
    Test.Update();
    (void)Test.Keys(ui::UiInput{.DownPressed = true});
    CHECK(
        Test.Keys(ui::UiInput{.ConfirmPressed = true}).Actions ==
        Actions{{.Action = "settings.language"_id, .Input = 1.0f}}
    );
    CHECK_FALSE(Test.Open());
}

TEST_CASE("A bound dropdown shows the game's choice", "[ui][dropdown][bind]") {
    LanguageWorld Test;
    REQUIRE(Test.Ui.LoadScreen(
        "game://ui/language.ui.json",
        Edited(
            R"("Dropdown": {},)",
            R"("Dropdown": {}, "UiBind": {"bindings": [{"to": "Dropdown.selected", "from": "Language.chosen"}]},)"
        )
    ));
    Test.Game.TryGetResource<LanguageResource>()->Chosen = 2;
    Test.Update();
    CHECK(Test.Selected() == 2u);
    CHECK(Test.Face().Key == "lang.ja"_id);
}

TEST_CASE("A dropdown loads only with one list child, and a list only under a dropdown", "[ui][dropdown]") {
    LanguageWorld Test;
    constexpr std::string_view Path = "game://ui/language.ui.json";
    // A list without GlobalZIndex.
    CHECK_FALSE(Test.Ui.LoadScreen(Path, Edited(R"("GlobalZIndex": {"value": 1},)", "")));
    // A dropdown without a list.
    CHECK_FALSE(Test.Ui.LoadScreen(Path, Edited(R"("DropdownPopup": {},)", "")));
    // A list under something that is not a dropdown.
    CHECK_FALSE(Test.Ui.LoadScreen(
        Path,
        Edited(
            R"("GlobalZIndex": {"value": 1},
      "ChildOf": {"parent": "d0000000-0000-4000-8000-000000000011"})",
            R"("GlobalZIndex": {"value": 1},
      "ChildOf": {"parent": "d0000000-0000-4000-8000-000000000010"})"
        )
    ));
    CHECK(Test.Ui.LoadScreen(Path, Parse(LanguageMenu)));
}

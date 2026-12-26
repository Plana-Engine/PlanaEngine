// The rows of a virtual UiList whose items have keys: what the person types or drags in a row stays with its item.

#include <catch2/catch_test_macros.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestUiFiles.h"
#include "TestValueOf.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

struct ValueItem {
    std::string Key;
    std::string Value;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<ValueItem>("Test value")
                                                           .Field("Key", &ValueItem::Key)
                                                           .Field("Value", &ValueItem::Value)
                                                           .Build();
        return Descriptor;
    }
};

struct ValuesResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;
    std::vector<ValueItem> Rows;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<ValuesResource>("Test values").Field("Rows", &ValuesResource::Rows).Build();
        return Descriptor;
    }
};

constexpr std::string_view ValuesScreen = R"({
  "schema_version": 5,
  "screen": "values",
  "input_mode": "menu",
  "entities": [
    {"name": "values", "components": {
      "Node": {"position_type": "Absolute", "left": "0px", "top": "0px", "width": "400px", "height": "200px",
               "overflow_y": "Scroll"},
      "ScrollPosition": {},
      "UiList": {"from": "Values.rows", "template": "game://ui/value_row.ui.json", "virtual": true}}}
  ]
})";

constexpr std::string_view RowTemplate = R"({
  "schema_version": 5,
  "screen": "value_row",
  "entities": [
    {"name": "field", "components": {
      "Node": {"height": "40px", "overflow_x": "Scroll"},
      "Panel": {},
      "Button": {"style": "text_input"},
      "TextInput": {"style": "text_input", "max_characters": 20},
      "ScrollPosition": {},
      "UiAction": {"name": "values.text"},
      "UiBind": {"bindings": [{"to": "TextInput.text", "from": "item.value"}]}}},
    {"name": "text", "components": {
      "Node": {"flex_shrink_factor": 0},
      "Text": {"key": "profile.name_placeholder", "style": "body"},
      "TextLayout": {"line_break": "NoWrap"},
      "ChildOf": {"parent": "field"}}}
  ]
})";

struct ValuesWorld {
    world::World Game;
    ui::UiWorld Ui{ui::UiWorldConfig{
        .ReadFile = [](std::string_view Path) -> core::Result<std::vector<u8>> {
            if (Path == "game://ui/value_row.ui.json") {
                return std::vector<u8>(RowTemplate.begin(), RowTemplate.end());
            }
            return test::MakeContentFileReader()(Path);
        },
    }};
    std::vector<ui::UiRequestedAction> Actions;

    ValuesWorld() {
        Game.RegisterGameResource<ValuesResource>();
        for (u32 Index = 0; Index < 30; ++Index) {
            Rows().push_back({.Key = "row " + std::to_string(Index), .Value = std::to_string(Index)});
        }
        REQUIRE(ui::RegisterUi(Ui));
        REQUIRE(Ui.LoadStyles());
        Ui.SetGameWorld(&Game);
        Ui.SetActionNames({"values.text"_id});
        core::Result<core::Json> Screen = core::Json::Parse(ValuesScreen);
        REQUIRE(Screen.has_value());
        const core::Result<void> Loaded = Ui.LoadScreen("game://ui/values.ui.json", *std::move(Screen));
        INFO(test::WhyFailed(Loaded));
        REQUIRE(Loaded.has_value());
        Update();
        Update();
    }

    std::vector<ValueItem>& Rows() {
        return Game.TryGetResource<ValuesResource>()->Rows;
    }
    void Update() {
        REQUIRE(Ui.Update(
            ui::UiFrameOptions{.DeltaSec = 1.0 / 60.0, .DisplayWidthPixels = 1920, .DisplayHeightPixels = 1080}
        ));
    }
    void Input(const ui::UiInput& Frame) {
        const ui::UiInputResult Used = Ui.HandleInput(Frame);
        Actions.insert(Actions.end(), Used.Actions.begin(), Used.Actions.end());
        Update();
    }
    void ClickRow(u32 Row) {
        const core::Vec2 At{100.0f, (40.0f * static_cast<f32>(Row)) + 20.0f};
        Input(ui::UiInput{.PointerPresent = true, .PointerPixels = At, .PointerPressed = true, .PointerDown = true});
        Input(ui::UiInput{.PointerPresent = true, .PointerPixels = At, .PointerReleased = true});
    }
};

}  // namespace

TEST_CASE("Typed text stays with its item when rows come before it", "[ui][list][text_input]") {
    ValuesWorld Test;
    Test.ClickRow(1);
    Test.Input(ui::UiInput{.Edits = {ui::UiEdit{.Text = "x"}}});
    REQUIRE(Test.Actions.back().Item == 1u);

    Test.Rows().insert(Test.Rows().begin(), {.Key = "reset", .Value = "Reset"});
    Test.Update();
    Test.Input(ui::UiInput{.Edits = {ui::UiEdit{.Key = ui::UiEditKey::Submit}}});
    CHECK(Test.Actions.back().Value.TextEdit == core::UiTextEdit::Submitted);
    CHECK(Test.Actions.back().Item == 2u);
    CHECK(Test.Actions.back().Text.contains('x'));
}

TEST_CASE("Typed text outlives its row being scrolled out of view", "[ui][list][text_input]") {
    ValuesWorld Test;
    Test.ClickRow(1);
    Test.Input(ui::UiInput{.Edits = {ui::UiEdit{.Text = "x"}}});
    Test.Ui.GetWorld().Get<ui::ScrollPositionComponent>(Test.Ui.GetWorld().FindEntityByName("values")).OffsetPixels.y =
        800.0f;
    Test.Update();
    Test.Update();
    Test.Input(ui::UiInput{.Edits = {ui::UiEdit{.Key = ui::UiEditKey::Submit}}});
    REQUIRE(Test.Actions.back().Value.TextEdit == core::UiTextEdit::Submitted);
    CHECK(Test.Actions.back().Item == 1u);
    CHECK(Test.Actions.back().Text.contains('x'));
}
